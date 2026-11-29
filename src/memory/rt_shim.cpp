// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include "memory/allocator.hpp"

extern "C" void* agn_rt_alloc(uint64_t size) { return agn::memory::alloc(size); }
