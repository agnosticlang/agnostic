// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>

#include "agnostic.h"
#include "deep/state.h"

AGN_EXPORT uint64_t AGN_FUNC(hash_raw)(agn_string data) {
    uint64_t h = 14695981039346656037ull;
    for (size_t i = 0; i < agn_string_length(data); i++) h = (h ^ static_cast<unsigned char>(data[i])) * 1099511628211ull;
    return h;
}

AGN_EXPORT char* AGN_FUNC(repeat_raw)(agn_string data, int64_t count) {
    size_t length = agn_string_length(data);
    char* out = agn_string_new(length * count);
    for (size_t i = 0; i < length * count; i++) out[i] = data[i % length];
    return out;
}

AGN_EXPORT int64_t AGN_FUNC(flags)(int8_t a, uint8_t b, bool c) { return a * 1000 + b + (c ? kBonus : 0); }
AGN_EXPORT int8_t AGN_FUNC(small)(int64_t a) { return static_cast<int8_t>(a); }
AGN_EXPORT void AGN_FUNC(fill)(int64_t* p, int64_t n) { *p = n; }
AGN_EXPORT double AGN_FUNC(avg)(double a, int64_t b, double c, int32_t d, uint32_t e, int64_t f, int64_t g, double h) {
    return a + b + c + d + e + f + g + h;
}
AGN_EXPORT bool AGN_FUNC(yes)(int64_t a) { return a == 1; }
