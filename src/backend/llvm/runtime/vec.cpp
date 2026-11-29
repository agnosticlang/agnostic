// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include <stddef.h>
#if defined(AGN_TARGET_FREEBSD)
#include "platform/freebsd/platform.hpp"
#elif defined(AGN_TARGET_WINDOWS)
#include "platform/windows/platform.hpp"
#elif defined(AGN_TARGET_HURD)
#include "platform/hurd/platform.hpp"
#else
#include "platform/linux/platform.hpp"
#endif

extern "C" void* agn_rt_alloc(uint64_t size);
extern "C" void agn_rt_free(void* ptr);
extern "C" void* memcpy(void* destination, const void* source, size_t count);
extern "C" void* memmove(void* destination, const void* source, size_t count);

namespace {

struct Header {
    int64_t length;
    int64_t capacity;
};

constexpr int64_t kInitialCapacity = 4;

template <uint64_t Size>
[[noreturn]] void fail(const char (&message)[Size]) {
    agn::platform::writeFd(2, message, Size - 1);
    agn::platform::exitProcess(2);
}

char* elements(Header* header) { return reinterpret_cast<char*>(header + 1); }

Header* allocate(int64_t capacity, int64_t size) {
    if (size > 0 && capacity > (INT64_MAX - static_cast<int64_t>(sizeof(Header))) / size) {
        fail("fatal error: out of memory\n");
    }
    auto* header = static_cast<Header*>(agn_rt_alloc(sizeof(Header) + static_cast<uint64_t>(capacity * size)));
    header->length = 0;
    header->capacity = capacity;
    return header;
}

void checkPosition(const Header* header, int64_t index) {
    if (header != nullptr && index >= 0 && index < header->length) return;
    fail("fatal error: index out of range\n");
}

} // namespace

extern "C" int64_t agn_rt_vec_length(const Header* header) { return header == nullptr ? 0 : header->length; }

extern "C" void* agn_rt_vec_data(Header* header) { return header == nullptr ? nullptr : elements(header); }

extern "C" void* agn_rt_vec_at(Header* header, int64_t index, int64_t size) {
    checkPosition(header, index);
    return elements(header) + index * size;
}

extern "C" void* agn_rt_vec_push(Header** place, int64_t size) {
    Header* header = *place;
    if (header == nullptr || header->length == header->capacity) {
        Header* grown = allocate(header == nullptr ? kInitialCapacity : header->capacity * 2, size);
        if (header != nullptr) {
            memcpy(elements(grown), elements(header), static_cast<size_t>(header->length * size));
            grown->length = header->length;
            agn_rt_free(header);
        }
        *place = header = grown;
    }
    return elements(header) + size * header->length++;
}

extern "C" void* agn_rt_vec_pop(Header* header, int64_t size) {
    if (header == nullptr || header->length == 0) fail("fatal error: pop from an empty Vec\n");
    return elements(header) + size * --header->length;
}

extern "C" void agn_rt_vec_remove(Header* header, int64_t index, void* removed, int64_t size) {
    checkPosition(header, index);
    char* gap = elements(header) + index * size;
    memcpy(removed, gap, static_cast<size_t>(size));
    memmove(gap, gap + size, static_cast<size_t>((header->length - index - 1) * size));
    header->length--;
}

extern "C" Header* agn_rt_vec_clone(Header* header, int64_t size) {
    if (header == nullptr || header->length == 0) return nullptr;
    Header* copy = allocate(header->length, size);
    memcpy(elements(copy), elements(header), static_cast<size_t>(header->length * size));
    copy->length = header->length;
    return copy;
}
