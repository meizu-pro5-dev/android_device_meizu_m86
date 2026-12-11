/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "android.hardware.gatekeeper-service.m86"

#include "TeeGateKeeper.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <log/log.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstring>
#include <utility>

namespace m86::gatekeeper {

namespace {

bool WriteAll(int fd, const uint8_t* data, size_t len) {
    size_t offset = 0;
    while (offset < len) {
        const ssize_t n = write(fd, data + offset, len - offset);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) {
            return false;
        }
        offset += static_cast<size_t>(n);
    }
    return true;
}

bool HasPrefix(const char* str, const char* prefix) {
    return std::strncmp(str, prefix, std::strlen(prefix)) == 0;
}

bool HasSuffix(const char* str, const char* suffix) {
    const size_t slen = std::strlen(str);
    const size_t suflen = std::strlen(suffix);
    return slen >= suflen && std::strcmp(str + (slen - suflen), suffix) == 0;
}

}  // namespace

TeeGateKeeper::TeeGateKeeper(std::shared_ptr<m86::tee::GatekeeperTaClient> ta_client,
                             std::string storage_dir)
    : ta_(std::move(ta_client)), storage_dir_(std::move(storage_dir)) {}

std::string TeeGateKeeper::RecordPath(uint32_t uid) const {
    return storage_dir_ + "/uid_" + std::to_string(uid) + ".bin";
}

void TeeGateKeeper::SyncStorageDir() const {
    const int dir_fd = open(storage_dir_.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dir_fd >= 0) {
        if (fsync(dir_fd) != 0) {
            ALOGW("fsync(%s) failed: %s", storage_dir_.c_str(), std::strerror(errno));
        }
        close(dir_fd);
    }
}

bool TeeGateKeeper::AtomicWriteRecord(const std::string& final_path, const uint8_t* data,
                                      size_t len) const {
    if (mkdir(storage_dir_.c_str(), 0700) != 0 && errno != EEXIST) {
        ALOGE("mkdir(%s) failed: %s", storage_dir_.c_str(), std::strerror(errno));
        return false;
    }

    const std::string tmp_path = final_path + ".tmp";
    const int fd = open(tmp_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) {
        ALOGE("open(%s) failed: %s", tmp_path.c_str(), std::strerror(errno));
        return false;
    }

    const bool write_ok = WriteAll(fd, data, len);
    const bool sync_ok = write_ok && (fsync(fd) == 0);
    if (!write_ok) {
        ALOGE("write(%s) failed: %s", tmp_path.c_str(), std::strerror(errno));
    } else if (!sync_ok) {
        ALOGE("fsync(%s) failed: %s", tmp_path.c_str(), std::strerror(errno));
    }
    close(fd);

    if (!sync_ok) {
        unlink(tmp_path.c_str());
        return false;
    }

    if (rename(tmp_path.c_str(), final_path.c_str()) != 0) {
        ALOGE("rename(%s -> %s) failed: %s", tmp_path.c_str(), final_path.c_str(),
              std::strerror(errno));
        unlink(tmp_path.c_str());
        return false;
    }

    SyncStorageDir();
    return true;
}

bool TeeGateKeeper::PersistFailureRecord(uint32_t uid, const m86::tee::TeeFailureRecord& tee_rec) {
    uint8_t wrapped_so[m86::tee::kFailureRecordSoLen] = {};
    if (!ta_->EncodeFailureRecord(tee_rec, wrapped_so)) {
        ALOGE("EncodeFailureRecord(uid=%u) failed in TrustZone", uid);
        last_tee_error_ = true;
        return false;
    }
    return AtomicWriteRecord(RecordPath(uid), wrapped_so, sizeof(wrapped_so));
}

bool TeeGateKeeper::GetAuthTokenKey(const uint8_t** auth_token_key, uint32_t* length) const {
    if (auth_token_key == nullptr || length == nullptr) return false;
    if (!ta_->GetAuthTokenKey(&auth_token_key_buf_)) {
        ALOGE("GetAuthTokenKey failed in TrustZone");
        last_tee_error_ = true;
        *auth_token_key = nullptr;
        *length = 0;
        return false;
    }
    *auth_token_key = auth_token_key_buf_.data();
    *length = static_cast<uint32_t>(auth_token_key_buf_.size());
    return true;
}

void TeeGateKeeper::GetPasswordKey(const uint8_t** password_key, uint32_t* length) {
    if (password_key == nullptr || length == nullptr) return;
    if (!ta_->GetPasswordKey(&password_key_buf_)) {
        ALOGE("GetPasswordKey failed in TrustZone");
        last_tee_error_ = true;
        *password_key = nullptr;
        *length = 0;
        return;
    }
    *password_key = password_key_buf_.data();
    *length = static_cast<uint32_t>(password_key_buf_.size());
}

void TeeGateKeeper::ComputePasswordSignature(uint8_t* signature, uint32_t signature_length,
                                             const uint8_t* key, uint32_t key_length,
                                             const uint8_t* password, uint32_t password_length,
                                             ::gatekeeper::salt_t salt) const {
    if (signature == nullptr || signature_length != m86::tee::kHmacSha256Len) {
        last_tee_error_ = true;
        return;
    }
    if (!ta_->ComputePasswordSignature(signature, key, key_length, password, password_length,
                                       salt)) {
        ALOGE("ComputePasswordSignature failed in TrustZone");
        std::memset(signature, 0, signature_length);
        last_tee_error_ = true;
    }
}

void TeeGateKeeper::ComputeSignature(uint8_t* signature, uint32_t signature_length,
                                     const uint8_t* key, uint32_t key_length,
                                     const uint8_t* message, uint32_t length) const {
    if (signature == nullptr || signature_length != m86::tee::kHmacSha256Len) {
        last_tee_error_ = true;
        return;
    }
    // 07061000.tlbin cmd 4 with salt == 0 computes direct HMAC-SHA256(key, msg).
    if (!ta_->ComputePasswordSignature(signature, key, key_length, message, length, /*salt=*/0)) {
        ALOGE("ComputeSignature (salt=0) failed in TrustZone");
        std::memset(signature, 0, signature_length);
        last_tee_error_ = true;
    }
}

void TeeGateKeeper::GetRandom(void* random, uint32_t requested_size) const {
    if (random == nullptr || requested_size == 0) return;
    if (!ta_->GetRandom(random, requested_size)) {
        ALOGE("GetRandom(%u B) failed in TrustZone", requested_size);
        std::memset(random, 0, requested_size);
        last_tee_error_ = true;
    }
}

uint64_t TeeGateKeeper::GetMillisecondsSinceBoot() const {
    uint64_t ms = 0;
    if (!ta_->GetMillisecondsSinceBoot(&ms)) {
        ALOGE("GetMillisecondsSinceBoot failed in TrustZone");
        last_tee_error_ = true;
        return 0;
    }
    return ms;
}

bool TeeGateKeeper::GetFailureRecord(uint32_t uid, ::gatekeeper::secure_id_t user_id,
                                     ::gatekeeper::failure_record_t* record, bool /*secure*/) {
    if (record == nullptr) return false;

    const std::string path = RecordPath(uid);
    const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        if (errno == ENOENT) {
            // No prior record yet (fresh user or factory-reset protection verify).
            record->secure_user_id = user_id;
            record->last_checked_timestamp = 0;
            record->failure_counter = 0;
            return true;
        }
        ALOGE("open(%s) failed: %s", path.c_str(), std::strerror(errno));
        return false;
    }

    uint8_t buf[m86::tee::kFailureRecordSoLen + 1] = {};
    size_t total = 0;
    while (total < sizeof(buf)) {
        const ssize_t n = read(fd, buf + total, sizeof(buf) - total);
        if (n < 0) {
            if (errno == EINTR) continue;
            ALOGE("read(%s) failed: %s", path.c_str(), std::strerror(errno));
            close(fd);
            return false;
        }
        if (n == 0) break;
        total += static_cast<size_t>(n);
    }
    close(fd);

    if (total != m86::tee::kFailureRecordSoLen) {
        ALOGE("Tampered/corrupt failure record %s: size=%zu (expected %u)", path.c_str(), total,
              m86::tee::kFailureRecordSoLen);
        return false;
    }

    m86::tee::TeeFailureRecord tee_rec{};
    if (!ta_->DecodeFailureRecord(user_id, buf, &tee_rec)) {
        ALOGE("TrustZone rejected failure record %s for uid=%u", path.c_str(), uid);
        return false;
    }

    record->secure_user_id = tee_rec.secure_user_id;
    record->last_checked_timestamp = tee_rec.last_checked_timestamp;
    record->failure_counter = tee_rec.failure_counter;
    return true;
}

bool TeeGateKeeper::ClearFailureRecord(uint32_t uid, ::gatekeeper::secure_id_t user_id,
                                       bool /*secure*/) {
    m86::tee::TeeFailureRecord tee_rec{};
    tee_rec.version = m86::tee::kFailureRecordVersion;
    tee_rec.secure_user_id = user_id;
    tee_rec.last_checked_timestamp = 0;
    tee_rec.failure_counter = 0;
    return PersistFailureRecord(uid, tee_rec);
}

bool TeeGateKeeper::WriteFailureRecord(uint32_t uid, ::gatekeeper::failure_record_t* record,
                                       bool /*secure*/) {
    if (record == nullptr) return false;
    m86::tee::TeeFailureRecord tee_rec{};
    tee_rec.version = m86::tee::kFailureRecordVersion;
    tee_rec.secure_user_id = record->secure_user_id;
    tee_rec.last_checked_timestamp = record->last_checked_timestamp;
    tee_rec.failure_counter = record->failure_counter;
    return PersistFailureRecord(uid, tee_rec);
}

::gatekeeper::gatekeeper_error_t TeeGateKeeper::RemoveUser(uint32_t uid) {
    const std::string path = RecordPath(uid);
    if (unlink(path.c_str()) != 0 && errno != ENOENT) {
        ALOGE("unlink(%s) failed: %s", path.c_str(), std::strerror(errno));
        return ::gatekeeper::ERROR_UNKNOWN;
    }
    const std::string tmp_path = path + ".tmp";
    unlink(tmp_path.c_str());
    SyncStorageDir();
    return ::gatekeeper::ERROR_NONE;
}

::gatekeeper::gatekeeper_error_t TeeGateKeeper::RemoveAllUsers() {
    DIR* dir = opendir(storage_dir_.c_str());
    if (dir == nullptr) {
        if (errno == ENOENT) {
            return ::gatekeeper::ERROR_NONE;
        }
        ALOGE("opendir(%s) failed: %s", storage_dir_.c_str(), std::strerror(errno));
        return ::gatekeeper::ERROR_UNKNOWN;
    }

    bool all_ok = true;
    while (struct dirent* ent = readdir(dir)) {
        if (!HasPrefix(ent->d_name, "uid_")) continue;
        if (!HasSuffix(ent->d_name, ".bin") && !HasSuffix(ent->d_name, ".bin.tmp")) continue;
        const std::string path = storage_dir_ + "/" + ent->d_name;
        if (unlink(path.c_str()) != 0 && errno != ENOENT) {
            ALOGE("unlink(%s) failed: %s", path.c_str(), std::strerror(errno));
            all_ok = false;
        }
    }
    closedir(dir);
    SyncStorageDir();
    return all_ok ? ::gatekeeper::ERROR_NONE : ::gatekeeper::ERROR_UNKNOWN;
}

}  // namespace m86::gatekeeper
