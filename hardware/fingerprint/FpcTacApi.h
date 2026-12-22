/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 *
 * DWARF-verified C ABI for Flyme 8.0.5.0A lib_fpc_tac_shared.so
 * (TrustZone 0401.tlbin fpc_android_sw23.0.0 + 0702.tlbin Secure SPI4).
 */

#pragma once

#include <dlfcn.h>
#include <hardware/hw_auth_token.h>
#include <log/log.h>

#include <cstdint>

namespace m86::fp {

struct fpc_tac_t;
struct fpc_tac_shared_mem_t {
    void* addr;
};
struct fpc_tee_t {
    fpc_tac_t* tac;
    fpc_tac_shared_mem_t* shared_buffer;
};
struct fpc_tee_sensor_t;
struct fpc_tee_bio_t;

struct fpc_ta_cmd_header_t {
    uint32_t target;
    uint32_t command;
    int32_t response;
};

inline constexpr uint32_t kFpcTaSensorTarget = 10;
inline constexpr uint32_t kFpcTaSensorCheckFingerLostCmd = 0;
inline constexpr uint32_t kFpcTaSensorWakeupSetupNavCmd = 12;

enum FpcError : int {
    FPC_ERROR_INPUT = 1,
    FPC_ERROR_TIMEDOUT = 2,
    FPC_ERROR_ALLOC = 3,
    FPC_ERROR_COMM = 4,
    FPC_ERROR_NOSPACE = 5,
    FPC_ERROR_IO = 6,
    FPC_ERROR_CANCELLED = 7,
    FPC_ERROR_NOENTITY = 8,
    FPC_ERROR_HARDWARE = 9,
    FPC_ERROR_CONFIG = 10,
    FPC_ERROR_NOT_INITIALIZED = 11,
    FPC_ERROR_RESET_HARDWARE = 12,
    FPC_ERROR_PN = 13,
};

enum FpcCaptureResult : int {
    FPC_CAPTURE_OK = 0,
    FPC_CAPTURE_FINGER_LOST = 1,
    FPC_CAPTURE_BAD_QUALITY = 2,
    FPC_QUALIFY_REPEAT = 3,
    FPC_QUALIFY_CAPTURE_ABORT = 4,
};

enum FpcEnrolResult : int {
    FPC_ENROL_COMPLETED = 0,
    FPC_ENROL_PROGRESS = 1,
    FPC_ENROL_FAILED_COULD_NOT_COMPLETE = 2,
    FPC_ENROL_FAILED_ALREADY_ENROLED = 3,
    FPC_ENROL_IMAGE_LOW_COVERAGE = 4,
    FPC_ENROL_IMAGE_TOO_SIMILAR = 5,
    FPC_ENROL_IMAGE_LOW_QUALITY = 6,
};

struct FpcTacApi {
    void* handle = nullptr;

    fpc_tee_t* (*tee_init)() = nullptr;
    void (*tee_release)(fpc_tee_t*) = nullptr;
    int (*tee_print_build_info)(fpc_tee_t*) = nullptr;
    const char* (*error_str)(int) = nullptr;

    fpc_tee_sensor_t* (*sensor_init)(fpc_tee_t*) = nullptr;
    void (*sensor_release)(fpc_tee_sensor_t*) = nullptr;
    int (*sensor_set_cancel)(fpc_tee_sensor_t*) = nullptr;
    int (*sensor_clear_cancel)(fpc_tee_sensor_t*) = nullptr;
    int (*sensor_cancelled)(fpc_tee_sensor_t*) = nullptr;
    int (*capture_image)(fpc_tee_sensor_t*, void (*)(int), void (*)(int)) = nullptr;
    int (*wait_finger_down)(fpc_tee_sensor_t*, void (*)(int)) = nullptr;
    int (*wait_finger_lost)(fpc_tee_sensor_t*, void (*)(int)) = nullptr;
    int (*wait_irq)(fpc_tee_sensor_t*, int) = nullptr;
    int (*deep_sleep)(fpc_tee_sensor_t*) = nullptr;
    int (*tac_transfer)(fpc_tac_t*, fpc_tac_shared_mem_t*) = nullptr;
    int (*get_error)(fpc_tee_t*) = nullptr;

    fpc_tee_bio_t* (*bio_init)(fpc_tee_t*) = nullptr;
    void (*bio_release)(fpc_tee_bio_t*) = nullptr;
    int (*set_gid)(fpc_tee_bio_t*, int32_t) = nullptr;
    int (*load_empty_db)(fpc_tee_bio_t*) = nullptr;
    int (*load_template_db)(fpc_tee_bio_t*, const char*) = nullptr;
    int (*store_template_db)(fpc_tee_bio_t*, const char*) = nullptr;
    int (*get_template_db_id)(fpc_tee_bio_t*, uint64_t*) = nullptr;
    int (*get_finger_ids)(fpc_tee_bio_t*, uint32_t*, uint32_t*) = nullptr;
    int (*delete_template)(fpc_tee_bio_t*, uint32_t) = nullptr;
    int (*begin_enrol)(fpc_tee_bio_t*) = nullptr;
    int (*enrol)(fpc_tee_bio_t*, uint32_t*) = nullptr;
    int (*end_enrol)(fpc_tee_bio_t*, uint32_t*) = nullptr;
    int (*identify)(fpc_tee_bio_t*, uint32_t*) = nullptr;
    int (*update_template)(fpc_tee_bio_t*, uint32_t*) = nullptr;

    int (*init_hw_auth)(fpc_tee_t*) = nullptr;
    int (*get_enrol_challenge)(fpc_tee_t*, uint64_t*) = nullptr;
    int (*authorize_enrol)(fpc_tee_t*, const hw_auth_token_t*) = nullptr;
    int (*set_auth_challenge)(fpc_tee_t*, uint64_t) = nullptr;
    int (*get_auth_result)(fpc_tee_t*, hw_auth_token_t*) = nullptr;

    ~FpcTacApi() {
        if (handle != nullptr) {
            dlclose(handle);
        }
    }

    template <typename T>
    static bool LoadSym(void* h, const char* name, T* out) {
        void* sym = dlsym(h, name);
        if (sym == nullptr) {
            ALOGE("dlsym(%s) failed: %s", name, dlerror());
            return false;
        }
        *out = reinterpret_cast<T>(sym);
        return true;
    }

    bool Load() {
        if (handle != nullptr) return true;
        handle = dlopen("lib_fpc_tac_shared.so", RTLD_NOW);
        if (handle == nullptr) {
            ALOGE("dlopen(lib_fpc_tac_shared.so) failed: %s", dlerror());
            return false;
        }
        const bool ok =
                LoadSym(handle, "fpc_tee_init", &tee_init) &&
                LoadSym(handle, "fpc_tee_release", &tee_release) &&
                LoadSym(handle, "fpc_tee_print_build_info", &tee_print_build_info) &&
                LoadSym(handle, "fpc_error_str", &error_str) &&
                LoadSym(handle, "fpc_tee_sensor_init", &sensor_init) &&
                LoadSym(handle, "fpc_tee_sensor_release", &sensor_release) &&
                LoadSym(handle, "fpc_tee_set_cancel", &sensor_set_cancel) &&
                LoadSym(handle, "fpc_tee_clear_cancel", &sensor_clear_cancel) &&
                LoadSym(handle, "fpc_tee_sensor_cancelled", &sensor_cancelled) &&
                LoadSym(handle, "fpc_tee_capture_image", &capture_image) &&
                LoadSym(handle, "fpc_tee_wait_finger_down", &wait_finger_down) &&
                LoadSym(handle, "fpc_tee_wait_finger_lost", &wait_finger_lost) &&
                LoadSym(handle, "fpc_tee_wait_irq", &wait_irq) &&
                LoadSym(handle, "fpc_tee_deep_sleep", &deep_sleep) &&
                LoadSym(handle, "fpc_tac_transfer", &tac_transfer) &&
                LoadSym(handle, "fpc_tee_get_error", &get_error) &&
                LoadSym(handle, "fpc_tee_bio_init", &bio_init) &&
                LoadSym(handle, "fpc_tee_bio_release", &bio_release) &&
                LoadSym(handle, "fpc_tee_set_gid", &set_gid) &&
                LoadSym(handle, "fpc_tee_load_empty_db", &load_empty_db) &&
                LoadSym(handle, "fpc_tee_load_template_db", &load_template_db) &&
                LoadSym(handle, "fpc_tee_store_template_db", &store_template_db) &&
                LoadSym(handle, "fpc_tee_get_template_db_id", &get_template_db_id) &&
                LoadSym(handle, "fpc_tee_get_finger_ids", &get_finger_ids) &&
                LoadSym(handle, "fpc_tee_delete_template", &delete_template) &&
                LoadSym(handle, "fpc_tee_begin_enrol", &begin_enrol) &&
                LoadSym(handle, "fpc_tee_enrol", &enrol) &&
                LoadSym(handle, "fpc_tee_end_enrol", &end_enrol) &&
                LoadSym(handle, "fpc_tee_identify", &identify) &&
                LoadSym(handle, "fpc_tee_update_template", &update_template) &&
                LoadSym(handle, "fpc_tee_init_hw_auth", &init_hw_auth) &&
                LoadSym(handle, "fpc_tee_get_enrol_challenge", &get_enrol_challenge) &&
                LoadSym(handle, "fpc_tee_authorize_enrol", &authorize_enrol) &&
                LoadSym(handle, "fpc_tee_set_auth_challenge", &set_auth_challenge) &&
                LoadSym(handle, "fpc_tee_get_auth_result", &get_auth_result);
        if (!ok) {
            dlclose(handle);
            handle = nullptr;
            return false;
        }
        return true;
    }
};

}  // namespace m86::fp
