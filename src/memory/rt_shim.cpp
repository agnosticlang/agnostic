// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include "memory/allocator.hpp"

extern "C" void* agn_rt_alloc(uint64_t size) { return agn::memory::alloc(size); }

extern "C" void agn_rt_free(void* ptr) { agn::memory::free(ptr); }

extern "C" void agn_rt_drop_closure(void* closure) {
    if (closure == nullptr) return;
    auto drop = reinterpret_cast<void (**)(void*)>(closure)[1];
    if (drop != nullptr) drop(closure);
    agn::memory::free(closure);
}
