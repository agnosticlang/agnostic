// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#if defined(AGN_TARGET_FREEBSD)
#include "platform/freebsd/platform.hpp"
#elif defined(AGN_TARGET_WINDOWS)
#include "platform/windows/platform.hpp"
#elif defined(AGN_TARGET_HURD)
#include "platform/hurd/platform.hpp"
#else
#include "platform/linux/platform.hpp"
#endif

namespace {

[[noreturn]] void fail(const char* message, uint64_t length) {
    agn::platform::writeFd(2, message, length);
    agn::platform::exitProcess(2);
}

} // namespace

extern "C" void agn_rt_check_box(const void* box) {
    if (box != nullptr) return;
    constexpr char message[] = "fatal error: access to an empty box\n";
    fail(message, sizeof(message) - 1);
}

extern "C" int64_t agn_rt_check_index(int64_t index, int64_t length) {
    if (index >= 0 && index < length) return index;
    constexpr char message[] = "fatal error: slice index out of range\n";
    fail(message, sizeof(message) - 1);
}

extern "C" void agn_rt_check_slice(int64_t low, int64_t high, int64_t limit) {
    if (low >= 0 && low <= high && high <= limit) return;
    constexpr char message[] = "fatal error: slice bounds out of range\n";
    fail(message, sizeof(message) - 1);
}
