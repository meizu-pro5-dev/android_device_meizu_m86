/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "AHAL_M86Platform"

#include "M86AudioDeviceRouting.h"
#include "SitrilAudioBridge.h"

#include <dlfcn.h>

#include <android-base/logging.h>
#include <android-base/properties.h>

extern "C" {
#include <tinyalsa/mixer.h>
#include <tinyalsa/pcm.h>
}

using aidl::android::media::audio::common::AudioDevice;
using aidl::android::media::audio::common::AudioDeviceDescription;
using aidl::android::media::audio::common::AudioDeviceType;

namespace aidl::android::hardware::audio::core::m86 {

namespace {

AudioDeviceKind classifyDevice(const AudioDevice& device) {
    const auto type = device.type.type;
    const auto& conn = device.type.connection;
    const bool isAnalog = (conn.empty() || conn == AudioDeviceDescription::CONNECTION_ANALOG);
    const bool isBtSco = (conn == AudioDeviceDescription::CONNECTION_BT_SCO);

    if (isBtSco) {
        if (type == AudioDeviceType::IN_HEADSET || type == AudioDeviceType::IN_DEVICE) {
            return AudioDeviceKind::BT_SCO_MIC;
        }
        if (type == AudioDeviceType::OUT_DEVICE || type == AudioDeviceType::OUT_HEADSET ||
            type == AudioDeviceType::OUT_CARKIT || type == AudioDeviceType::OUT_HEADPHONE) {
            return AudioDeviceKind::BT_SCO_OUT;
        }
    }
    if (type == AudioDeviceType::OUT_TELEPHONY_TX) {
        return AudioDeviceKind::TELEPHONY_TX;
    }
    if (type == AudioDeviceType::IN_TELEPHONY_RX) {
        return AudioDeviceKind::TELEPHONY_RX;
    }
    if (type == AudioDeviceType::OUT_HEADPHONE && isAnalog) {
        return AudioDeviceKind::WIRED_HEADPHONE;
    }
    if (type == AudioDeviceType::OUT_HEADSET && isAnalog) {
        return AudioDeviceKind::WIRED_HEADSET;
    }
    if (type == AudioDeviceType::OUT_SPEAKER_EARPIECE) {
        return AudioDeviceKind::EARPIECE;
    }
    if (type == AudioDeviceType::OUT_SPEAKER) {
        return AudioDeviceKind::SPEAKER;
    }
    if (type == AudioDeviceType::IN_HEADSET && isAnalog) {
        return AudioDeviceKind::HEADSET_MIC;
    }
    if (type == AudioDeviceType::IN_MICROPHONE_BACK) {
        return AudioDeviceKind::BACK_MIC;
    }
    if (type == AudioDeviceType::IN_MICROPHONE) {
        return AudioDeviceKind::BUILTIN_MIC;
    }
    return AudioDeviceKind::OTHER;
}

class TinyAlsaMixerBackend final : public MixerBackend {
  public:
    ~TinyAlsaMixerBackend() override { close(); }

    bool isOpen() const override { return mMixer != nullptr; }

    bool open(int card) override {
        if (mMixer != nullptr) return true;
        mMixer = mixer_open(card);
        return mMixer != nullptr;
    }

    void close() override {
        if (mMixer != nullptr) {
            mixer_close(mMixer);
            mMixer = nullptr;
        }
    }

    bool setInt(const char* name, int value) override {
        if (mMixer == nullptr) return false;
        struct mixer_ctl* ctl = mixer_get_ctl_by_name(mMixer, name);
        if (ctl == nullptr) {
            LOG(WARNING) << "Mixer control not found: " << name;
            return false;
        }
        return mixer_ctl_set_value(ctl, 0, value) == 0;
    }

    bool setInt2(const char* name, int val0, int val1) override {
        if (mMixer == nullptr) return false;
        struct mixer_ctl* ctl = mixer_get_ctl_by_name(mMixer, name);
        if (ctl == nullptr) {
            LOG(WARNING) << "Mixer control not found: " << name;
            return false;
        }
        bool ok = (mixer_ctl_set_value(ctl, 0, val0) == 0);
        if (mixer_ctl_get_num_values(ctl) > 1) {
            ok &= (mixer_ctl_set_value(ctl, 1, val1) == 0);
        }
        return ok;
    }

    bool setEnum(const char* name, const char* value) override {
        if (mMixer == nullptr) return false;
        struct mixer_ctl* ctl = mixer_get_ctl_by_name(mMixer, name);
        if (ctl == nullptr) {
            LOG(WARNING) << "Mixer enum control not found: " << name;
            return false;
        }
        return mixer_ctl_set_enum_by_string(ctl, value) == 0;
    }

    bool setBytes(const char* name, const uint8_t* data, size_t size) override {
        if (mMixer == nullptr || data == nullptr || size == 0) return false;
        struct mixer_ctl* ctl = mixer_get_ctl_by_name(mMixer, name);
        if (ctl == nullptr) {
            LOG(WARNING) << "Mixer bytes control not found: " << name;
            return false;
        }
        return mixer_ctl_set_array(ctl, data, size) == 0;
    }

    bool getInt(const char* name, int* outValue) override {
        if (mMixer == nullptr || outValue == nullptr) return false;
        struct mixer_ctl* ctl = mixer_get_ctl_by_name(mMixer, name);
        if (ctl == nullptr) {
            return false;
        }
        const int val = mixer_ctl_get_value(ctl, 0);
        if (val < 0) {
            return false;
        }
        *outValue = val;
        return true;
    }

  private:
    struct mixer* mMixer = nullptr;
};

class AndroidPropertyStore final : public PropertyStore {
  public:
    std::string get(const char* key, const std::string& defaultValue) const override {
        return ::android::base::GetProperty(key, defaultValue);
    }

    bool getBool(const char* key, bool defaultValue) const override {
        return ::android::base::GetBoolProperty(key, defaultValue);
    }

    bool set(const char* key, const std::string& value) override {
        return ::android::base::SetProperty(key, value);
    }
};

class TinyAlsaPcmSessionBackend final : public PcmSessionBackend {
  public:
    Handle openAndPrepare(int card, int device, bool isCapture,
                          const PcmSessionConfig& cfg) override {
        struct pcm_config pcmCfg{};
        pcmCfg.channels = cfg.channels;
        pcmCfg.rate = cfg.rate;
        pcmCfg.period_size = cfg.periodSize;
        pcmCfg.period_count = cfg.periodCount;
        pcmCfg.format = PCM_FORMAT_S16_LE;
        pcmCfg.start_threshold = 0;
        pcmCfg.stop_threshold = 0;
        pcmCfg.silence_threshold = 0;

        const unsigned int flags = isCapture ? PCM_IN : PCM_OUT;
        struct pcm* pcm = pcm_open(card, device, flags, &pcmCfg);
        if (pcm == nullptr || !pcm_is_ready(pcm)) {
            LOG(ERROR) << "pcm_open(hw:" << card << "," << device << ", "
                       << (isCapture ? "IN" : "OUT") << ", rate=" << cfg.rate
                       << ", ch=" << cfg.channels << ") failed: "
                       << (pcm != nullptr ? pcm_get_error(pcm) : "nullptr");
            if (pcm != nullptr) {
                pcm_close(pcm);
            }
            return kInvalidHandle;
        }
        if (pcm_prepare(pcm) != 0) {
            LOG(ERROR) << "pcm_prepare(hw:" << card << "," << device << ", "
                       << (isCapture ? "IN" : "OUT") << ") failed: " << pcm_get_error(pcm);
            pcm_close(pcm);
            return kInvalidHandle;
        }
        return reinterpret_cast<Handle>(pcm);
    }

    void stopAndClose(Handle handle) override {
        if (handle == kInvalidHandle) {
            return;
        }
        auto* pcm = reinterpret_cast<struct pcm*>(handle);
        (void)pcm_stop(pcm);
        pcm_close(pcm);
    }
};

class DlopenSitrilAudioBackend final : public SitrilAudioBackend {
  public:
    ~DlopenSitrilAudioBackend() override { unload(); }

    bool load() override {
        if (mHandle != nullptr) {
            return true;
        }
        mHandle = dlopen("libsitril-audio.so", RTLD_NOW | RTLD_LOCAL);
        if (mHandle == nullptr) {
            const char* err1 = dlerror();
            mHandle = dlopen("/vendor/lib64/libsitril-audio.so", RTLD_NOW | RTLD_LOCAL);
            if (mHandle == nullptr) {
                const char* err2 = dlerror();
                LOG(WARNING) << "dlopen(libsitril-audio.so) failed: "
                             << (err1 != nullptr ? err1 : "unknown") << "; fallback failed: "
                             << (err2 != nullptr ? err2 : "unknown");
                return false;
            }
        }

        mOpen = resolveFirst<FnOpen>("RilAudioOpen", "Open");
        mClose = resolveFirst<FnClose>("RilAudioClose", "Close");
        mRegisterEventCallback =
                resolve<FnRegisterEventCallback>("RegisterEventCallback");
        mSetAudioClock = resolve<FnSetInt>("SetAudioClock");
        mSetAudioVolume = resolve<FnSetInt>("SetAudioVolume");
        mSetAudioPath = resolve<FnSetInt>("SetAudioPath");
        mSetMute = resolve<FnSetInt>("SetMute");
        mSetMultiMic = resolve<FnSetInt>("SetMultiMic");
        mSetAudioLoopback = resolve<FnSetInt2>("SetAudioLoopback");

        if (mOpen == nullptr || mClose == nullptr || mSetAudioClock == nullptr ||
            mSetAudioVolume == nullptr) {
            LOG(ERROR) << "libsitril-audio.so missing required C ABI symbols "
                          "(Open/Close/SetAudioClock/SetAudioVolume); unloading";
            unload();
            return false;
        }

        if (mRegisterEventCallback == nullptr) {
            LOG(WARNING) << "libsitril-audio.so missing optional RegisterEventCallback";
        }
        if (mSetAudioPath == nullptr || mSetMute == nullptr || mSetMultiMic == nullptr) {
            LOG(WARNING) << "libsitril-audio.so missing optional path/mute/multimic symbols";
        }

        LOG(INFO) << "Loaded Flyme 8 libsitril-audio.so C ABI cleanly";
        return true;
    }

    void unload() override {
        mOpen = nullptr;
        mClose = nullptr;
        mRegisterEventCallback = nullptr;
        mSetAudioClock = nullptr;
        mSetAudioVolume = nullptr;
        mSetAudioPath = nullptr;
        mSetMute = nullptr;
        mSetMultiMic = nullptr;
        mSetAudioLoopback = nullptr;
        if (mHandle != nullptr) {
            dlclose(mHandle);
            mHandle = nullptr;
        }
    }

    bool isLoaded() const override { return mHandle != nullptr; }

    int open() override {
        return (mOpen != nullptr) ? mOpen() : kSitrilAudioErrNotInitialized;
    }

    int close() override {
        return (mClose != nullptr) ? mClose() : kSitrilAudioErrNotInitialized;
    }

    int registerEventCallback(void* handle, EventCallback cb) override {
        if (mHandle == nullptr) return kSitrilAudioErrNotInitialized;
        return (mRegisterEventCallback != nullptr) ? mRegisterEventCallback(handle, cb)
                                                   : kSitrilAudioOk;
    }

    int setAudioClock(int onOff) override {
        return (mSetAudioClock != nullptr) ? mSetAudioClock(onOff)
                                           : kSitrilAudioErrNotInitialized;
    }

    int setAudioVolume(int level) override {
        return (mSetAudioVolume != nullptr) ? mSetAudioVolume(level)
                                            : kSitrilAudioErrNotInitialized;
    }

    int setAudioPath(int audioPath) override {
        if (mHandle == nullptr) return kSitrilAudioErrNotInitialized;
        return (mSetAudioPath != nullptr) ? mSetAudioPath(audioPath) : kSitrilAudioOk;
    }

    int setMute(int mute) override {
        if (mHandle == nullptr) return kSitrilAudioErrNotInitialized;
        return (mSetMute != nullptr) ? mSetMute(mute) : kSitrilAudioOk;
    }

    int setMultiMic(int mode) override {
        if (mHandle == nullptr) return kSitrilAudioErrNotInitialized;
        return (mSetMultiMic != nullptr) ? mSetMultiMic(mode) : kSitrilAudioOk;
    }

    int setAudioLoopback(int onOff, int path) override {
        if (mHandle == nullptr) return kSitrilAudioErrNotInitialized;
        return (mSetAudioLoopback != nullptr) ? mSetAudioLoopback(onOff, path) : kSitrilAudioOk;
    }

  private:
    using FnOpen = int (*)();
    using FnClose = int (*)();
    using FnRegisterEventCallback = int (*)(void*, EventCallback);
    using FnSetInt = int (*)(int);
    using FnSetInt2 = int (*)(int, int);

    template <typename Fn>
    Fn resolve(const char* sym) const {
        return reinterpret_cast<Fn>(dlsym(mHandle, sym));
    }

    template <typename Fn>
    Fn resolveFirst(const char* primary, const char* fallback) const {
        Fn fn = resolve<Fn>(primary);
        return (fn != nullptr) ? fn : resolve<Fn>(fallback);
    }

    void* mHandle = nullptr;
    FnOpen mOpen = nullptr;
    FnClose mClose = nullptr;
    FnRegisterEventCallback mRegisterEventCallback = nullptr;
    FnSetInt mSetAudioClock = nullptr;
    FnSetInt mSetAudioVolume = nullptr;
    FnSetInt mSetAudioPath = nullptr;
    FnSetInt mSetMute = nullptr;
    FnSetInt mSetMultiMic = nullptr;
    FnSetInt2 mSetAudioLoopback = nullptr;
};

}  // namespace

bool isWiredHeadphoneDevice(const AudioDeviceDescription& desc) {
    const bool isAnalog =
            (desc.connection.empty() || desc.connection == AudioDeviceDescription::CONNECTION_ANALOG);
    return isAnalog &&
           (desc.type == AudioDeviceType::OUT_HEADPHONE || desc.type == AudioDeviceType::OUT_HEADSET);
}

bool isBtScoDevice(const AudioDeviceDescription& desc) {
    return desc.connection == AudioDeviceDescription::CONNECTION_BT_SCO;
}

bool isTelephonyTxDevice(const AudioDeviceDescription& desc) {
    return desc.type == AudioDeviceType::OUT_TELEPHONY_TX;
}

bool isTelephonyRxDevice(const AudioDeviceDescription& desc) {
    return desc.type == AudioDeviceType::IN_TELEPHONY_RX;
}

bool isHeadphoneOutput(const std::vector<AudioDevice>& devices) {
    for (const auto& device : devices) {
        if (isWiredHeadphoneDevice(device.type)) {
            return true;
        }
    }
    return false;
}

OutputRoute resolveOutputRoute(const std::vector<AudioDevice>& devices, bool hifiEnabled) {
    std::vector<AudioDeviceKind> kinds;
    kinds.reserve(devices.size());
    for (const auto& d : devices) {
        kinds.push_back(classifyDevice(d));
    }
    return resolveOutputRouteFromKinds(kinds, hifiEnabled);
}

InputRoute resolveInputRoute(const std::vector<AudioDevice>& devices) {
    std::vector<AudioDeviceKind> kinds;
    kinds.reserve(devices.size());
    for (const auto& d : devices) {
        kinds.push_back(classifyDevice(d));
    }
    return resolveInputRouteFromKinds(kinds);
}

VoiceCallRoute resolveVoiceCallRoute(const std::vector<AudioDevice>& rxSinks,
                                     const std::vector<AudioDevice>& txSources) {
    std::vector<AudioDeviceKind> rxKinds;
    rxKinds.reserve(rxSinks.size());
    for (const auto& d : rxSinks) {
        rxKinds.push_back(classifyDevice(d));
    }
    std::vector<AudioDeviceKind> txKinds;
    txKinds.reserve(txSources.size());
    for (const auto& d : txSources) {
        txKinds.push_back(classifyDevice(d));
    }
    return resolveVoiceCallRouteFromKinds(rxKinds, txKinds);
}

std::unique_ptr<MixerBackend> createDefaultMixerBackend() {
    return std::make_unique<TinyAlsaMixerBackend>();
}

std::unique_ptr<PropertyStore> createDefaultPropertyStore() {
    return std::make_unique<AndroidPropertyStore>();
}

std::unique_ptr<PcmSessionBackend> createDefaultPcmSessionBackend() {
    return std::make_unique<TinyAlsaPcmSessionBackend>();
}

std::unique_ptr<SitrilAudioBackend> createDefaultSitrilAudioBackend() {
    return std::make_unique<DlopenSitrilAudioBackend>();
}

M86AudioRouter::M86AudioRouter()
    : M86AudioRouter(createDefaultMixerBackend(), createDefaultPropertyStore(),
                     createDefaultPcmSessionBackend(), std::make_shared<SitrilAudioBridge>()) {}

SitrilAudioBridge::SitrilAudioBridge()
    : SitrilAudioBridge(createDefaultSitrilAudioBackend()) {}

}  // namespace aidl::android::hardware::audio::core::m86
