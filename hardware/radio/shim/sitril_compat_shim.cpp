/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 *
 * Compatibility shim for Flyme 8.0.5.0A Samsung System LSI libsitril.so on
 * Android 17 (AArch64, pure vendor namespace, SELinux Enforcing).
 *
 * Satisfies the exact 15 non-Bionic/non-libc++ symbols missing from Android 17
 * vendor runtime after patchelf collapses libsqlite.so / libsitril-jniif.so /
 * librilutils_sitril.so onto libsitril_compat_shim.so:
 *   1. ril_nano_time (1 symbol from librilutils_sitril.so)
 *   2. JniIfOpen, JniIfClose, SendBroadcast, StartActivity (4 symbols from
 *      libsitril-jniif.so, called only by CMiscService CP crash notifications)
 *   3. sqlite3_* (10 symbols from libsqlite.so, used only by OperatorNameTable
 *      and TelephonyProvider fallback queries against /data/user_de/0/
 *      com.android.providers.telephony/databases/telephony.db — returning
 *      SQLITE_CANTOPEN cleanly avoids both linking system libsqlite and any
 *      SELinux Enforcing denial on /data/user_de app data).
 */

#define LOG_TAG "sitril_compat_shim"

#include <log/log.h>

#include <cstdint>
#include <cstdlib>
#include <ctime>

namespace {

constexpr int kSqliteOk = 0;
constexpr int kSqliteCantOpen = 14;
constexpr int kSqliteMisuse = 21;
constexpr int kSqliteDone = 101;

}  // namespace

struct sqlite3;
struct sqlite3_stmt;

extern "C" {

// ---- 1. librilutils_sitril.so (1 symbol) ----

int64_t ril_nano_time(void) {
    struct timespec now {};
    clock_gettime(CLOCK_MONOTONIC, &now);
    return static_cast<int64_t>(now.tv_sec) * 1000000000LL + static_cast<int64_t>(now.tv_nsec);
}

// ---- 2. libsitril-jniif.so (4 symbols) ----
// Verified call sites in libsitril.so:
//   CMiscService::DoOEMNotifyCPCrash     -> JniIfOpen(1), StartActivity(1, str, len, 0),
//                                           SendBroadcast(1, str, len, 0), JniIfClose(1)
//   CMiscService::DoOEMNotifySilentReset -> JniIfOpen(1), SendBroadcast(1, str, len, 0),
//                                           JniIfClose(1)

int JniIfOpen(int mode) {
    ALOGI("JniIfOpen(mode=%d) stubbed", mode);
    return 0;
}

int JniIfClose(int mode) {
    ALOGI("JniIfClose(mode=%d) stubbed", mode);
    return 0;
}

int SendBroadcast(int mode, const char* data, int len, void* extra) {
    (void)extra;
    ALOGW("SendBroadcast(mode=%d, len=%d, msg=%.*s) ignored in vendor HAL",
          mode, len, (data && len > 0) ? len : 0, data ? data : "");
    return 0;
}

int StartActivity(int mode, const char* data, int len, void* extra) {
    (void)extra;
    ALOGW("StartActivity(mode=%d, len=%d, msg=%.*s) ignored in vendor HAL",
          mode, len, (data && len > 0) ? len : 0, data ? data : "");
    return 0;
}

// ---- 3. libsqlite.so (10 symbols) ----
// Verified callers in libsitril.so: OperatorNameTableDatabaseHelper &
// TelephonyProvider::FindApnSetting*. Returning SQLITE_CANTOPEN causes all
// callers to return false / nullptr cleanly without touching /data/user_de/.

int sqlite3_open(const char* filename, sqlite3** ppDb) {
    if (ppDb != nullptr) *ppDb = nullptr;
    ALOGD("sqlite3_open(%s) -> SQLITE_CANTOPEN (vendor shim)", filename ? filename : "(null)");
    return kSqliteCantOpen;
}

int sqlite3_open_v2(const char* filename, sqlite3** ppDb, int flags, const char* zVfs) {
    (void)flags;
    (void)zVfs;
    if (ppDb != nullptr) *ppDb = nullptr;
    ALOGD("sqlite3_open_v2(%s) -> SQLITE_CANTOPEN (vendor shim)", filename ? filename : "(null)");
    return kSqliteCantOpen;
}

int sqlite3_close(sqlite3* db) {
    (void)db;
    return kSqliteOk;
}

int sqlite3_prepare(sqlite3* db, const char* zSql, int nByte,
                    sqlite3_stmt** ppStmt, const char** pzTail) {
    (void)db;
    (void)zSql;
    (void)nByte;
    if (ppStmt != nullptr) *ppStmt = nullptr;
    if (pzTail != nullptr) *pzTail = nullptr;
    return kSqliteMisuse;
}

int sqlite3_step(sqlite3_stmt* pStmt) {
    (void)pStmt;
    return kSqliteDone;
}

int sqlite3_column_int(sqlite3_stmt* pStmt, int iCol) {
    (void)pStmt;
    (void)iCol;
    return 0;
}

const unsigned char* sqlite3_column_text(sqlite3_stmt* pStmt, int iCol) {
    (void)pStmt;
    (void)iCol;
    return nullptr;
}

int sqlite3_exec(sqlite3* db, const char* sql,
                 int (*callback)(void*, int, char**, char**),
                 void* arg, char** errmsg) {
    (void)db;
    (void)sql;
    (void)callback;
    (void)arg;
    if (errmsg != nullptr) *errmsg = nullptr;
    return kSqliteCantOpen;
}

int sqlite3_finalize(sqlite3_stmt* pStmt) {
    (void)pStmt;
    return kSqliteOk;
}

void sqlite3_free(void* p) {
    std::free(p);
}

}  // extern "C"
