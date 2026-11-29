// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include <stddef.h>

extern "C" void* memcpy(void* destination, const void* source, size_t count) {
    auto* to = static_cast<unsigned char*>(destination);
    auto* from = static_cast<const unsigned char*>(source);
    for (size_t i = 0; i < count; i++) to[i] = from[i];
    return destination;
}

extern "C" void* memmove(void* destination, const void* source, size_t count) {
    auto* to = static_cast<unsigned char*>(destination);
    auto* from = static_cast<const unsigned char*>(source);
    if (to <= from) return memcpy(destination, source, count);
    for (size_t i = count; i > 0; i--) to[i - 1] = from[i - 1];
    return destination;
}

extern "C" void* memset(void* destination, int value, size_t count) {
    auto* to = static_cast<unsigned char*>(destination);
    for (size_t i = 0; i < count; i++) to[i] = static_cast<unsigned char>(value);
    return destination;
}
