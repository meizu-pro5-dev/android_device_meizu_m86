/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 *
 * In-process bridge for seeding the virtual carriers table inside
 * libsitril_compat_shim.so from RadioData::setInitialAttachApn().
 */

#pragma once

#include <cstdint>

extern "C" {

void sitril_shim_set_initial_attach_apn(int32_t slotId,
                                        const char* numeric,
                                        const char* apn,
                                        const char* type,
                                        const char* protocol,
                                        const char* user,
                                        const char* password,
                                        int32_t authType);

void sitril_shim_clear_initial_attach_apn(int32_t slotId);

}  // extern "C"
