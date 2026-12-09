/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "AHAL_M86Platform"

#include "M86AudioDeviceRouting.h"

#include <android-base/logging.h>
#include <android-base/properties.h>

extern "C" {
#include <tinyalsa/mixer.h>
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

}  // namespace

bool isWiredHeadphoneDevice(const AudioDeviceDescription& desc) {
    const bool isAnalog =
            (desc.connection.empty() || desc.connection == AudioDeviceDescription::CONNECTION_ANALOG);
    return isAnalog &&
           (desc.type == AudioDeviceType::OUT_HEADPHONE || desc.type == AudioDeviceType::OUT_HEADSET);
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

std::unique_ptr<MixerBackend> createDefaultMixerBackend() {
    return std::make_unique<TinyAlsaMixerBackend>();
}

std::unique_ptr<PropertyStore> createDefaultPropertyStore() {
    return std::make_unique<AndroidPropertyStore>();
}

M86AudioRouter::M86AudioRouter()
    : M86AudioRouter(createDefaultMixerBackend(), createDefaultPropertyStore()) {}

}  // namespace aidl::android::hardware::audio::core::m86
