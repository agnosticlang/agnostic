// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>

#include "agnostic.h"
#ifndef FACTOR
#error no factor
#endif
AGN_EXPORT int64_t AGN_FUNC(scaled)(int64_t a) { return a * FACTOR; }
