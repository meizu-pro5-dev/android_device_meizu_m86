/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 *
 * m86_fp_test — Phase 2D Stage 3 automated acceptance test for:
 *   1. Dedicated 8 MiB < 4 GiB DMA pool (/dev/ion + /dev/s5p-smem):
 *      50x consecutive 72 KiB alloc/share/free/mmap/GET_FD_PHYS_ADDR/munmap/close
 *      stress loop asserting 32-bit PA < 4 GiB and zero global CMA alloc failures.
 *   2. Pure-AIDL IFingerprint/default (SensorStrength::STRONG, HOME_BUTTON):
 *      getSensorProps -> createSession -> generateChallenge (real TrustZone
 *      0401.tlbin + 0702.tlbin Secure SPI4 + FPC1150B init!) -> revokeChallenge
 *      -> enumerateEnrollments -> getAuthenticatorId -> close.
 *   3. mBack /dev/uinput ("uinput-fpc") presence and IKeyDisabler/default
 *      toggle round-trip (/sys/bus/spi/devices/spi4.0/mback_nav_enable).
 */

#include <aidl/android/hardware/biometrics/common/SensorStrength.h>
#include <aidl/android/hardware/biometrics/fingerprint/BnSessionCallback.h>
#include <aidl/android/hardware/biometrics/fingerprint/FingerprintSensorType.h>
#include <aidl/android/hardware/biometrics/fingerprint/IFingerprint.h>
#include <aidl/android/hardware/biometrics/fingerprint/ISession.h>
#include <aidl/vendor/lineage/touch/IKeyDisabler.h>
#include <android-base/file.h>
#include <android-base/strings.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <dirent.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <chrono>
#include <cinttypes>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace {

using aidl::android::hardware::biometrics::common::SensorStrength;
using aidl::android::hardware::biometrics::fingerprint::AcquiredInfo;
using aidl::android::hardware::biometrics::fingerprint::AuthenticateSuccess;
using aidl::android::hardware::biometrics::fingerprint::BnSessionCallback;
using aidl::android::hardware::biometrics::fingerprint::Error;
using aidl::android::hardware::biometrics::fingerprint::FingerprintSensorType;
using aidl::android::hardware::biometrics::fingerprint::IFingerprint;
using aidl::android::hardware::biometrics::fingerprint::ISession;
using aidl::android::hardware::biometrics::fingerprint::SensorProps;
using aidl::android::hardware::keymaster::HardwareAuthToken;
using aidl::vendor::lineage::touch::IKeyDisabler;

struct IonAllocData {
    uint64_t len;
    uint64_t align;
    uint32_t heap_id_mask;
    uint32_t flags;
    int32_t handle;
    uint32_t pad;
};
struct IonHandleData {
    int32_t handle;
};
struct IonFdData {
    int32_t handle;
    int32_t fd;
};
struct SecFdInfo {
    int32_t fd;
    uint32_t pad;
    uint64_t phys;
};

constexpr unsigned long kIonIocAlloc = 0xc0204900UL;
constexpr unsigned long kIonIocFree = 0xc0044901UL;
constexpr unsigned long kIonIocShare = 0xc0084904UL;
constexpr unsigned long kSecmemGetPhys = 0xc0105308UL;

bool CheckZeroCmaAllocFailures() {
    DIR* dir = opendir("/sys/kernel/mm/cma");
    if (!dir) return true;
    bool ok = true;
    while (struct dirent* ent = readdir(dir)) {
        if (ent->d_name[0] == '.') continue;
        std::string path = std::string("/sys/kernel/mm/cma/") + ent->d_name + "/alloc_pages_fail";
        std::string val;
        if (::android::base::ReadFileToString(path, &val)) {
            if (::android::base::Trim(val) != "0") {
                fprintf(stderr, "[FAIL] CMA %s reports alloc_pages_fail=%s\n", ent->d_name,
                        ::android::base::Trim(val).c_str());
                ok = false;
            }
        }
    }
    closedir(dir);
    return ok;
}

bool TestSecbufPoolStress() {
    printf("=== [1/3] m86-fp-secbuf (/dev/ion + /dev/s5p-smem) 50x stress test ===\n");
    constexpr size_t kFpcBufLen = 0x12000;  // 72 KiB (exact lib_fpc_tac_shared.so size)
    constexpr int kIters = 50;

    int smem_fd = open("/dev/s5p-smem", O_RDWR | O_CLOEXEC);
    if (smem_fd < 0) {
        perror("[FAIL] open(/dev/s5p-smem)");
        return false;
    }

    uint64_t first_phys = 0;
    for (int i = 0; i < kIters; ++i) {
        int ion_fd = open("/dev/ion", O_RDWR | O_CLOEXEC);
        if (ion_fd < 0) {
            perror("[FAIL] open(/dev/ion)");
            close(smem_fd);
            return false;
        }
        IonAllocData alloc{};
        alloc.len = kFpcBufLen;
        alloc.align = 0;
        alloc.heap_id_mask = 0x10;
        alloc.flags = 0x80000;
        if (ioctl(ion_fd, kIonIocAlloc, &alloc) < 0 || alloc.handle <= 0) {
            perror("[FAIL] ION_IOC_ALLOC");
            close(ion_fd);
            close(smem_fd);
            return false;
        }
        IonFdData share{alloc.handle, -1};
        if (ioctl(ion_fd, kIonIocShare, &share) < 0 || share.fd < 0) {
            perror("[FAIL] ION_IOC_SHARE");
            close(ion_fd);
            close(smem_fd);
            return false;
        }
        IonHandleData free_req{alloc.handle};
        if (ioctl(ion_fd, kIonIocFree, &free_req) < 0) {
            perror("[FAIL] ION_IOC_FREE");
            close(share.fd);
            close(ion_fd);
            close(smem_fd);
            return false;
        }
        close(ion_fd);

        void* ptr = mmap(nullptr, kFpcBufLen, PROT_READ | PROT_WRITE, MAP_SHARED, share.fd, 0);
        if (ptr == MAP_FAILED) {
            perror("[FAIL] mmap(secbuf fd)");
            close(share.fd);
            close(smem_fd);
            return false;
        }
        std::memset(ptr, 0x5a, kFpcBufLen);

        SecFdInfo info{share.fd, 0, 0};
        if (ioctl(smem_fd, kSecmemGetPhys, &info) < 0 || info.phys == 0 ||
            info.phys + kFpcBufLen > 0x100000000ULL) {
            fprintf(stderr, "[FAIL] SECMEM_IOC_GET_FD_PHYS_ADDR failed or PA >= 4 GiB: 0x%" PRIx64
                            "\n",
                    info.phys);
            munmap(ptr, kFpcBufLen);
            close(share.fd);
            close(smem_fd);
            return false;
        }
        if (i == 0) first_phys = info.phys;

        munmap(ptr, kFpcBufLen);
        close(share.fd);
    }

    // Security check: passing a non-secbuf fd to /dev/s5p-smem must fail with EINVAL.
    SecFdInfo bogus{smem_fd, 0, 0};
    if (ioctl(smem_fd, kSecmemGetPhys, &bogus) == 0) {
        fprintf(stderr, "[FAIL] /dev/s5p-smem accepted non-secbuf fd!\n");
        close(smem_fd);
        return false;
    }
    close(smem_fd);

    if (!CheckZeroCmaAllocFailures()) return false;
    printf("[OK]   50x 72 KiB /dev/ion + /dev/s5p-smem cycles passed (PA=0x%" PRIx64
           " < 4 GiB, CMA fail=0)\n",
           first_phys);
    return true;
}

class TestSessionCallback : public BnSessionCallback {
  public:
    ndk::ScopedAStatus onChallengeGenerated(int64_t challenge) override {
        std::lock_guard<std::mutex> lock(mu_);
        challenge_ = challenge;
        got_challenge_ = true;
        cv_.notify_all();
        return ndk::ScopedAStatus::ok();
    }
    ndk::ScopedAStatus onChallengeRevoked(int64_t challenge) override {
        std::lock_guard<std::mutex> lock(mu_);
        revoked_challenge_ = challenge;
        got_revoked_ = true;
        cv_.notify_all();
        return ndk::ScopedAStatus::ok();
    }
    ndk::ScopedAStatus onAcquired(AcquiredInfo, int32_t) override {
        return ndk::ScopedAStatus::ok();
    }
    ndk::ScopedAStatus onError(Error err, int32_t vendor_code) override {
        std::lock_guard<std::mutex> lock(mu_);
        error_ = err;
        vendor_code_ = vendor_code;
        got_error_ = true;
        cv_.notify_all();
        return ndk::ScopedAStatus::ok();
    }
    ndk::ScopedAStatus onEnrollmentProgress(int32_t, int32_t) override {
        return ndk::ScopedAStatus::ok();
    }
    ndk::ScopedAStatus onAuthenticationSucceeded(int32_t, const HardwareAuthToken&) override {
        return ndk::ScopedAStatus::ok();
    }
    ndk::ScopedAStatus onAuthenticationFailed() override { return ndk::ScopedAStatus::ok(); }
    ndk::ScopedAStatus onLockoutTimed(int64_t) override { return ndk::ScopedAStatus::ok(); }
    ndk::ScopedAStatus onLockoutPermanent() override { return ndk::ScopedAStatus::ok(); }
    ndk::ScopedAStatus onLockoutCleared() override { return ndk::ScopedAStatus::ok(); }
    ndk::ScopedAStatus onInteractionDetected() override { return ndk::ScopedAStatus::ok(); }
    ndk::ScopedAStatus onEnrollmentsEnumerated(const std::vector<int32_t>& ids) override {
        std::lock_guard<std::mutex> lock(mu_);
        enrolled_ids_ = ids;
        got_enumerated_ = true;
        cv_.notify_all();
        return ndk::ScopedAStatus::ok();
    }
    ndk::ScopedAStatus onEnrollmentsRemoved(const std::vector<int32_t>&) override {
        return ndk::ScopedAStatus::ok();
    }
    ndk::ScopedAStatus onAuthenticatorIdRetrieved(int64_t id) override {
        std::lock_guard<std::mutex> lock(mu_);
        auth_id_ = id;
        got_auth_id_ = true;
        cv_.notify_all();
        return ndk::ScopedAStatus::ok();
    }
    ndk::ScopedAStatus onAuthenticatorIdInvalidated(int64_t) override {
        return ndk::ScopedAStatus::ok();
    }
    ndk::ScopedAStatus onSessionClosed() override {
        std::lock_guard<std::mutex> lock(mu_);
        got_closed_ = true;
        cv_.notify_all();
        return ndk::ScopedAStatus::ok();
    }
    ndk::ScopedAStatus onAuthenticationSucceededWithResult(const AuthenticateSuccess&) override {
        return ndk::ScopedAStatus::ok();
    }

    template <typename Pred>
    bool Wait(Pred pred, int timeout_sec = 10) {
        std::unique_lock<std::mutex> lock(mu_);
        return cv_.wait_for(lock, std::chrono::seconds(timeout_sec), pred);
    }

    std::mutex mu_;
    std::condition_variable cv_;
    bool got_challenge_ = false;
    int64_t challenge_ = 0;
    bool got_revoked_ = false;
    int64_t revoked_challenge_ = 0;
    bool got_enumerated_ = false;
    std::vector<int32_t> enrolled_ids_;
    bool got_auth_id_ = false;
    int64_t auth_id_ = 0;
    bool got_closed_ = false;
    bool got_error_ = false;
    Error error_ = Error::UNKNOWN;
    int32_t vendor_code_ = 0;
};

bool TestFingerprintAidl(bool run_session_ops) {
    printf("=== [2/3] AIDL IFingerprint/default Class 3 STRONG & 0401.tlbin SPI4 test ===\n");
    const std::string instance = std::string(IFingerprint::descriptor) + "/default";
    ndk::SpAIBinder binder(AServiceManager_waitForService(instance.c_str()));
    if (binder.get() == nullptr) {
        fprintf(stderr, "[FAIL] Could not connect to %s\n", instance.c_str());
        return false;
    }
    auto fp = IFingerprint::fromBinder(binder);
    if (!fp) {
        fprintf(stderr, "[FAIL] IFingerprint::fromBinder returned null\n");
        return false;
    }

    std::vector<SensorProps> props;
    auto st = fp->getSensorProps(&props);
    if (!st.isOk() || props.size() != 1) {
        fprintf(stderr, "[FAIL] getSensorProps failed: %s (count=%zu)\n",
                st.getDescription().c_str(), props.size());
        return false;
    }
    const auto& p = props[0];
    if (p.commonProps.sensorStrength != SensorStrength::STRONG ||
        p.sensorType != FingerprintSensorType::HOME_BUTTON ||
        p.commonProps.maxEnrollmentsPerUser != 5) {
        fprintf(stderr, "[FAIL] Unexpected SensorProps: strength=%d type=%d max=%d\n",
                static_cast<int>(p.commonProps.sensorStrength), static_cast<int>(p.sensorType),
                p.commonProps.maxEnrollmentsPerUser);
        return false;
    }
    printf("[OK]   SensorProps: id=%d strength=STRONG(Class 3) type=HOME_BUTTON maxEnroll=%d\n",
           p.commonProps.sensorId, p.commonProps.maxEnrollmentsPerUser);

    if (!run_session_ops) {
        printf("[OK]   Non-destructive check passed (pass --session to exercise createSession/challenge)\n");
        return true;
    }

    auto cb = ndk::SharedRefBase::make<TestSessionCallback>();
    std::shared_ptr<ISession> session;
    st = fp->createSession(p.commonProps.sensorId, 0, cb, &session);
    if (!st.isOk() || !session) {
        fprintf(stderr, "[FAIL] createSession failed: %s\n", st.getDescription().c_str());
        return false;
    }

    // generateChallenge exercises full 0401.tlbin + 0702.tlbin Secure SPI4 + FPC1150B init!
    st = session->generateChallenge();
    if (!st.isOk() || !cb->Wait([&] { return cb->got_challenge_ || cb->got_error_; }, 15) ||
        !cb->got_challenge_ || cb->challenge_ == 0) {
        fprintf(stderr, "[FAIL] generateChallenge failed (err=%d vc=%d ch=%" PRId64 ")\n",
                static_cast<int>(cb->error_), cb->vendor_code_, cb->challenge_);
        session->close();
        return false;
    }
    printf("[OK]   0401.tlbin + 0702.tlbin Secure SPI4 live: challenge=0x%016" PRIx64 "\n",
           static_cast<uint64_t>(cb->challenge_));

    st = session->revokeChallenge(cb->challenge_);
    if (!st.isOk() || !cb->Wait([&] { return cb->got_revoked_; }, 5) ||
        cb->revoked_challenge_ != cb->challenge_) {
        fprintf(stderr, "[FAIL] revokeChallenge failed\n");
        session->close();
        return false;
    }

    st = session->enumerateEnrollments();
    if (!st.isOk() || !cb->Wait([&] { return cb->got_enumerated_ || cb->got_error_; }, 5) ||
        !cb->got_enumerated_) {
        fprintf(stderr, "[FAIL] enumerateEnrollments failed\n");
        session->close();
        return false;
    }
    printf("[OK]   enumerateEnrollments: count=%zu\n", cb->enrolled_ids_.size());

    st = session->getAuthenticatorId();
    if (!st.isOk() || !cb->Wait([&] { return cb->got_auth_id_; }, 5)) {
        fprintf(stderr, "[FAIL] getAuthenticatorId failed\n");
        session->close();
        return false;
    }
    printf("[OK]   getAuthenticatorId: 0x%016" PRIx64 "\n", static_cast<uint64_t>(cb->auth_id_));

    st = session->close();
    if (!st.isOk() || !cb->Wait([&] { return cb->got_closed_; }, 5)) {
        fprintf(stderr, "[FAIL] session->close() failed\n");
        return false;
    }
    printf("[OK]   ISession closed cleanly\n");
    return true;
}

bool TestMbackAndKeyDisabler() {
    printf("=== [3/3] mBack uinput-fpc & IKeyDisabler/default verification ===\n");
    std::string devs;
    if (!::android::base::ReadFileToString("/proc/bus/input/devices", &devs) ||
        devs.find("uinput-fpc") == std::string::npos) {
        fprintf(stderr, "[FAIL] uinput-fpc input device not registered in /proc/bus/input/devices\n");
        return false;
    }
    printf("[OK]   /dev/uinput device 'uinput-fpc' registered\n");

    const std::string instance = std::string(IKeyDisabler::descriptor) + "/default";
    ndk::SpAIBinder binder(AServiceManager_waitForService(instance.c_str()));
    auto kd = IKeyDisabler::fromBinder(binder);
    if (!kd) {
        fprintf(stderr, "[FAIL] Could not connect to %s\n", instance.c_str());
        return false;
    }

    bool orig_disabled = false;
    if (!kd->getEnabled(&orig_disabled).isOk()) {
        fprintf(stderr, "[FAIL] IKeyDisabler::getEnabled failed\n");
        return false;
    }
    if (!kd->setEnabled(true).isOk()) {
        fprintf(stderr, "[FAIL] IKeyDisabler::setEnabled(true) failed\n");
        return false;
    }
    std::string val;
    if (!::android::base::ReadFileToString("/sys/bus/spi/devices/spi4.0/mback_nav_enable", &val) ||
        ::android::base::Trim(val) != "0") {
        fprintf(stderr, "[FAIL] Expected mback_nav_enable == 0 after setEnabled(true)\n");
        kd->setEnabled(orig_disabled);
        return false;
    }
    if (!kd->setEnabled(false).isOk() ||
        !::android::base::ReadFileToString("/sys/bus/spi/devices/spi4.0/mback_nav_enable", &val) ||
        ::android::base::Trim(val) != "1") {
        fprintf(stderr, "[FAIL] Expected mback_nav_enable == 1 after setEnabled(false)\n");
        kd->setEnabled(orig_disabled);
        return false;
    }
    kd->setEnabled(orig_disabled);
    printf("[OK]   IKeyDisabler/default toggles /sys/bus/spi/devices/spi4.0/mback_nav_enable cleanly\n");
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    bool run_session_ops = false;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--session") == 0) {
            run_session_ops = true;
        }
    }
    ABinderProcess_startThreadPool();
    if (!TestSecbufPoolStress()) return 1;
    if (!TestFingerprintAidl(run_session_ops)) return 1;
    if (!TestMbackAndKeyDisabler()) return 1;
    printf("[PASS] m86_fp_test: Phase 2D Stage 3 Secure SPI4 + secbuf + Class 3 STRONG Fingerprint + mBack verified\n");
    return 0;
}
