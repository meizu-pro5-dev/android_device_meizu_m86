/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "MemtrackParser.h"

#include <charconv>
#include <limits>
#include <string>

#include <android-base/strings.h>

namespace aidl::android::hardware::memtrack::m86 {
namespace {

bool parseInt64(std::string_view token, int64_t* value) {
    if (token.empty()) return false;
    int64_t parsed = 0;
    auto [ptr, ec] = std::from_chars(token.data(), token.data() + token.size(), parsed);
    if (ec != std::errc{} || ptr != token.data() + token.size() || parsed < 0) {
        return false;
    }
    *value = parsed;
    return true;
}

int64_t saturatingAdd(int64_t a, int64_t b) {
    if (a > std::numeric_limits<int64_t>::max() - b) {
        return std::numeric_limits<int64_t>::max();
    }
    return a + b;
}

}  // namespace

bool parsePanfrostMeminfo(std::string_view content, int targetPid, PanfrostMemTotals* out) {
    if (out == nullptr || targetPid < 0) {
        return false;
    }
    *out = {};

    size_t pos = 0;
    while (pos < content.size()) {
        size_t nl = content.find('\n', pos);
        if (nl == std::string_view::npos) {
            nl = content.size();
        }
        std::string line(content.substr(pos, nl - pos));
        pos = nl + 1;

        line = ::android::base::Trim(line);
        if (line.empty()) continue;

        auto fields = ::android::base::Tokenize(line, " \t\r");
        if (fields.size() != 4) continue;

        int64_t pid = 0;
        int64_t priv = 0;
        int64_t shared = 0;
        int64_t resident = 0;
        if (!parseInt64(fields[0], &pid) || !parseInt64(fields[1], &priv) ||
            !parseInt64(fields[2], &shared) || !parseInt64(fields[3], &resident)) {
            continue;
        }
        if (targetPid != 0 && pid != static_cast<int64_t>(targetPid)) {
            continue;
        }
        out->privateBytes = saturatingAdd(out->privateBytes, priv);
        out->sharedBytes = saturatingAdd(out->sharedBytes, shared);
        out->residentBytes = saturatingAdd(out->residentBytes, resident);
    }

    return true;
}

}  // namespace aidl::android::hardware::memtrack::m86
