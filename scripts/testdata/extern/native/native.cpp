// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>

#include "agnostic.h"

AGN_EXPORT char* AGN_FUNC(join_raw)(agn_string a, agn_string b) {
    size_t first = agn_string_length(a);
    size_t second = agn_string_length(b);
    char* out = agn_string_new(first + second);
    for (size_t i = 0; i < first; i++) out[i] = a[i];
    for (size_t i = 0; i < second; i++) out[first + i] = b[i];
    return out;
}

AGN_EXPORT int32_t AGN_FUNC(sum_raw)(int8_t a, uint8_t b, int32_t c) { return a + b + c; }
