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
 *   3. sqlite3_* (10 symbols from libsqlite.so):
 *      - OperatorNameTableDatabaseHelper (.operatortable.db) returns
 *        SQLITE_CANTOPEN cleanly (falls back to built-in operator table).
 *      - TelephonyProvider::FindAttachApnSetting* queries against
 *        /data/user_de/0/com.android.providers.telephony/databases/telephony.db
 *        are served from an in-memory virtual `carriers` table populated by
 *        RadioData::setInitialAttachApn(). This lets PsService send RCM 0x603
 *        (SIT_SET_INITIAL_ATTACH_APN) with IPV4V6 to Shannon 333 on boot and
 *        airplane-mode recovery without touching /data/user_de/ or linking
 *        system libsqlite.so (100% SELinux Enforcing compliant).
 */

#define LOG_TAG "sitril_compat_shim"

#include "sitril_compat_shim.h"

#include <log/log.h>

#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <mutex>
#include <string>
#include <string.h>
#include <vector>

namespace {

constexpr int kSqliteOk = 0;
constexpr int kSqliteCantOpen = 14;
constexpr int kSqliteMisuse = 21;
constexpr int kSqliteRow = 100;
constexpr int kSqliteDone = 101;
constexpr int kSqliteOpenReadOnly = 1;

constexpr uint32_t kDbMagic = 0x53495444u;    // 'SITD'
constexpr uint32_t kStmtMagic = 0x53495453u;  // 'SITS'

struct AttachApnRow {
    int32_t id = 1;
    std::string numeric;
    std::string apn;
    std::string type;
    std::string protocol;
    std::string user;
    std::string password;
    std::string authTypeStr;
    bool valid = false;
};

std::mutex gAttachMu;
std::array<AttachApnRow, 2> gAttachRows{};

bool EndsWith(const char* str, const char* suffix) {
    if (!str || !suffix) return false;
    const size_t slen = std::strlen(str);
    const size_t suflen = std::strlen(suffix);
    return slen >= suflen && std::strcmp(str + slen - suflen, suffix) == 0;
}

// Extract value of `key='value'` from a simple SQL WHERE clause, if present.
bool ExtractSqlQuotedField(const std::string& sql, const char* keyPrefix, std::string* out) {
    const size_t pos = sql.find(keyPrefix);
    if (pos == std::string::npos) return false;
    const size_t start = pos + std::strlen(keyPrefix);
    const size_t end = sql.find('\'', start);
    if (end == std::string::npos) return false;
    *out = sql.substr(start, end - start);
    return true;
}

}  // namespace

struct sqlite3 {
    uint32_t magic = kDbMagic;
};

struct sqlite3_stmt {
    uint32_t magic = kStmtMagic;
    std::vector<AttachApnRow> rows;
    size_t nextIdx = 0;
    bool hasRow = false;
};

extern "C" {

void sitril_shim_set_initial_attach_apn(int32_t slotId,
                                        const char* numeric,
                                        const char* apn,
                                        const char* type,
                                        const char* protocol,
                                        const char* user,
                                        const char* password,
                                        int32_t authType) {
    if (slotId < 0 || slotId >= 2) return;
    const size_t idx = static_cast<size_t>(slotId);
    std::lock_guard<std::mutex> lk(gAttachMu);
    AttachApnRow& row = gAttachRows[idx];
    row.id = static_cast<int32_t>(idx + 1);
    row.numeric = numeric ? numeric : "";
    row.apn = apn ? apn : "";
    row.type = (type && type[0] != '\0') ? type : "default,ia";
    row.protocol = (protocol && protocol[0] != '\0') ? protocol : "IP";
    row.user = user ? user : "";
    row.password = password ? password : "";
    row.authTypeStr = std::to_string(authType < 0 ? 0 : authType);
    row.valid = !row.apn.empty() || !row.protocol.empty();
    ALOGI("slot%zu cached virtual initial attach APN: numeric=%s apn=%s type=%s proto=%s auth=%s",
          idx + 1, row.numeric.empty() ? "*" : row.numeric.c_str(), row.apn.c_str(),
          row.type.c_str(), row.protocol.c_str(), row.authTypeStr.c_str());
}

void sitril_shim_clear_initial_attach_apn(int32_t slotId) {
    if (slotId < 0 || slotId >= 2) return;
    const size_t idx = static_cast<size_t>(slotId);
    std::lock_guard<std::mutex> lk(gAttachMu);
    if (!gAttachRows[idx].valid) return;
    gAttachRows[idx] = AttachApnRow{};
    ALOGI("slot%zu cleared virtual initial attach APN", idx + 1);
}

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
// Serves read-only carriers queries against telephony.db from the in-memory
// Initial Attach APN cache; returns SQLITE_CANTOPEN for all other DB paths.

int sqlite3_open(const char* filename, sqlite3** ppDb) {
    if (ppDb != nullptr) *ppDb = nullptr;
    ALOGD("sqlite3_open(%s) -> SQLITE_CANTOPEN (vendor shim)", filename ? filename : "(null)");
    return kSqliteCantOpen;
}

int sqlite3_open_v2(const char* filename, sqlite3** ppDb, int flags, const char* zVfs) {
    (void)zVfs;
    if (ppDb != nullptr) *ppDb = nullptr;
    if (ppDb != nullptr && (flags & kSqliteOpenReadOnly) != 0 &&
        EndsWith(filename, "/telephony.db")) {
        *ppDb = new sqlite3{};
        return kSqliteOk;
    }
    ALOGD("sqlite3_open_v2(%s, flags=0x%x) -> SQLITE_CANTOPEN (vendor shim)",
          filename ? filename : "(null)", flags);
    return kSqliteCantOpen;
}

int sqlite3_close(sqlite3* db) {
    if (db != nullptr && db->magic == kDbMagic) {
        db->magic = 0;
        delete db;
    }
    return kSqliteOk;
}

int sqlite3_prepare(sqlite3* db, const char* zSql, int nByte,
                    sqlite3_stmt** ppStmt, const char** pzTail) {
    if (pzTail != nullptr) *pzTail = nullptr;
    if (ppStmt != nullptr) *ppStmt = nullptr;
    if (db == nullptr || db->magic != kDbMagic || zSql == nullptr || ppStmt == nullptr) {
        return kSqliteMisuse;
    }

    const std::string sql =
            (nByte >= 0) ? std::string(zSql, strnlen(zSql, static_cast<size_t>(nByte)))
                         : std::string(zSql);
    if (sql.find("FROM carriers") == std::string::npos) {
        ALOGD("sqlite3_prepare(non-carriers query) -> empty virtual stmt");
        *ppStmt = new sqlite3_stmt{};
        return kSqliteOk;
    }

    std::string reqNumeric;
    std::string reqApn;
    std::string reqProto;
    const bool hasNumericFilter = ExtractSqlQuotedField(sql, "numeric='", &reqNumeric);
    const bool hasApnFilter = ExtractSqlQuotedField(sql, "apn='", &reqApn);
    const bool hasProtoFilter = ExtractSqlQuotedField(sql, "protocol='", &reqProto);

    auto* stmt = new sqlite3_stmt{};
    {
        std::lock_guard<std::mutex> lk(gAttachMu);
        auto matchApnAndProto = [&](const AttachApnRow& row) {
            if (hasApnFilter && row.apn != reqApn) return false;
            if (hasProtoFilter && row.protocol != reqProto) return false;
            return true;
        };
        if (hasNumericFilter) {
            for (const auto& row : gAttachRows) {
                if (!row.valid) continue;
                if (row.numeric.empty() || row.numeric != reqNumeric) continue;
                if (!matchApnAndProto(row)) continue;
                stmt->rows.push_back(row);
            }
            // Fallback only to rows cached without a known SIM numeric (e.g., if
            // setInitialAttachApn ran before gsm.sim.operator.numeric populated),
            // never cross-matching a row belonging to a different carrier.
            if (stmt->rows.empty()) {
                for (const auto& row : gAttachRows) {
                    if (!row.valid || !row.numeric.empty()) continue;
                    if (!matchApnAndProto(row)) continue;
                    stmt->rows.push_back(row);
                }
            }
        } else {
            for (const auto& row : gAttachRows) {
                if (!row.valid) continue;
                if (!matchApnAndProto(row)) continue;
                stmt->rows.push_back(row);
            }
        }
    }
    ALOGI("virtual telephony.db query matched %zu row(s) (numericFilter=%s apnFilter=%s protoFilter=%s)",
          stmt->rows.size(), hasNumericFilter ? reqNumeric.c_str() : "*",
          hasApnFilter ? reqApn.c_str() : "*", hasProtoFilter ? reqProto.c_str() : "*");
    *ppStmt = stmt;
    return kSqliteOk;
}

int sqlite3_step(sqlite3_stmt* pStmt) {
    if (pStmt == nullptr || pStmt->magic != kStmtMagic) {
        return kSqliteDone;
    }
    if (pStmt->nextIdx < pStmt->rows.size()) {
        pStmt->nextIdx++;
        pStmt->hasRow = true;
        return kSqliteRow;
    }
    pStmt->hasRow = false;
    return kSqliteDone;
}

int sqlite3_column_int(sqlite3_stmt* pStmt, int iCol) {
    if (pStmt == nullptr || pStmt->magic != kStmtMagic || !pStmt->hasRow || pStmt->nextIdx == 0) {
        return 0;
    }
    const AttachApnRow& row = pStmt->rows[pStmt->nextIdx - 1];
    switch (iCol) {
        case 0: return row.id;
        case 6: return std::atoi(row.authTypeStr.c_str());
        default: return 0;
    }
}

const unsigned char* sqlite3_column_text(sqlite3_stmt* pStmt, int iCol) {
    if (pStmt == nullptr || pStmt->magic != kStmtMagic || !pStmt->hasRow || pStmt->nextIdx == 0) {
        return nullptr;
    }
    const AttachApnRow& row = pStmt->rows[pStmt->nextIdx - 1];
    // Column layout verified in libsitril.so TelephonyProvider (0x76920..0x76a04):
    // SELECT _id,apn,type,protocol,user,password,authtype FROM carriers
    const std::string* field = nullptr;
    switch (iCol) {
        case 1: field = &row.apn; break;
        case 2: field = &row.type; break;
        case 3: field = &row.protocol; break;
        case 4: field = &row.user; break;
        case 5: field = &row.password; break;
        case 6: field = &row.authTypeStr; break;
        default: return nullptr;
    }
    return reinterpret_cast<const unsigned char*>(field->c_str());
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
    if (pStmt != nullptr && pStmt->magic == kStmtMagic) {
        pStmt->magic = 0;
        delete pStmt;
    }
    return kSqliteOk;
}

void sqlite3_free(void* p) {
    std::free(p);
}

}  // extern "C"
