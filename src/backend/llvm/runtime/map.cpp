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
extern "C" uint64_t agn_rt_strlen(const char* text);
extern "C" void* memcpy(void* destination, const void* source, size_t count);
extern "C" void* memset(void* destination, int value, size_t count);

struct VecHeader;
extern "C" void* agn_rt_vec_push(VecHeader** place, int64_t size);

namespace {

constexpr int64_t kStringKey = 0;
constexpr int64_t kInitialCapacity = 4;

struct Header {
    int64_t length;
    int64_t used;
    int64_t capacity;
    int64_t valueSize;
};

struct Entry {
    uint64_t hash;
    uint64_t alive;
    uint64_t key;
};

template <uint64_t Size>
[[noreturn]] void fail(const char (&message)[Size]) {
    agn::platform::writeFd(2, message, Size - 1);
    agn::platform::exitProcess(2);
}

int64_t tableSize(const Header* map) { return map->capacity * 2; }

int64_t* table(Header* map) { return reinterpret_cast<int64_t*>(map + 1); }

int64_t stride(int64_t valueSize) { return static_cast<int64_t>(sizeof(Entry)) + ((valueSize + 7) & ~int64_t(7)); }

Entry* entry(Header* map, int64_t index) {
    char* first = reinterpret_cast<char*>(table(map) + tableSize(map));
    return reinterpret_cast<Entry*>(first + index * stride(map->valueSize));
}

void* valueOf(Entry* found) { return found + 1; }

uint64_t readKey(const void* key, int64_t kind) {
    uint64_t bits = 0;
    memcpy(&bits, key, static_cast<size_t>(kind == kStringKey ? 8 : kind));
    return bits;
}

const char* text(uint64_t bits) { return reinterpret_cast<const char*>(bits); }

uint64_t hashKey(uint64_t bits, int64_t kind) {
    if (kind == kStringKey) {
        uint64_t hash = 14695981039346656037ULL;
        for (const char* c = text(bits); *c != '\0'; c++) {
            hash = (hash ^ static_cast<unsigned char>(*c)) * 1099511628211ULL;
        }
        return hash;
    }
    bits = (bits ^ (bits >> 30)) * 0xbf58476d1ce4e5b9ULL;
    bits = (bits ^ (bits >> 27)) * 0x94d049bb133111ebULL;
    return bits ^ (bits >> 31);
}

bool sameKey(uint64_t a, uint64_t b, int64_t kind) {
    if (kind != kStringKey) return a == b;
    const char* left = text(a);
    const char* right = text(b);
    while (*left != '\0' && *left == *right) {
        left++;
        right++;
    }
    return *left == *right;
}

uint64_t copyString(uint64_t bits) {
    uint64_t size = agn_rt_strlen(text(bits)) + 1;
    void* copy = agn_rt_alloc(size);
    memcpy(copy, text(bits), static_cast<size_t>(size));
    return reinterpret_cast<uint64_t>(copy);
}

Entry* find(Header* map, uint64_t bits, int64_t kind) {
    if (map == nullptr) return nullptr;
    uint64_t hash = hashKey(bits, kind);
    uint64_t mask = static_cast<uint64_t>(tableSize(map)) - 1;
    for (uint64_t slot = hash & mask; table(map)[slot] != 0; slot = (slot + 1) & mask) {
        Entry* candidate = entry(map, table(map)[slot] - 1);
        if (candidate->alive != 0 && candidate->hash == hash && sameKey(candidate->key, bits, kind)) return candidate;
    }
    return nullptr;
}

Entry* require(Header* map, const void* key, int64_t kind) {
    Entry* found = find(map, readKey(key, kind), kind);
    if (found == nullptr) fail("fatal error: key not found in a Map\n");
    return found;
}

Header* allocate(int64_t capacity, int64_t valueSize) {
    int64_t perEntry = stride(valueSize) + 2 * static_cast<int64_t>(sizeof(int64_t));
    if (capacity > (INT64_MAX - static_cast<int64_t>(sizeof(Header))) / perEntry) {
        fail("fatal error: out of memory\n");
    }
    uint64_t size = sizeof(Header) + static_cast<uint64_t>(capacity * perEntry);
    auto* map = static_cast<Header*>(agn_rt_alloc(size));
    memset(map, 0, static_cast<size_t>(size));
    map->capacity = capacity;
    map->valueSize = valueSize;
    return map;
}

void link(Header* map, uint64_t hash, int64_t index) {
    uint64_t mask = static_cast<uint64_t>(tableSize(map)) - 1;
    uint64_t slot = hash & mask;
    while (table(map)[slot] != 0) slot = (slot + 1) & mask;
    table(map)[slot] = index + 1;
}

Header* rebuild(Header* map, int64_t capacity) {
    Header* result = allocate(capacity, map->valueSize);
    for (int64_t i = 0; i < map->used; i++) {
        Entry* source = entry(map, i);
        if (source->alive == 0) continue;
        memcpy(entry(result, result->used), source, static_cast<size_t>(stride(map->valueSize)));
        link(result, source->hash, result->used++);
    }
    result->length = result->used;
    agn_rt_free(map);
    return result;
}

} // namespace

extern "C" int64_t agn_rt_map_length(const Header* map) { return map == nullptr ? 0 : map->length; }

extern "C" int64_t agn_rt_map_has(Header* map, const void* key, int64_t kind) {
    return find(map, readKey(key, kind), kind) != nullptr ? 1 : 0;
}

extern "C" void* agn_rt_map_at(Header* map, const void* key, int64_t kind) {
    return valueOf(require(map, key, kind));
}

extern "C" void* agn_rt_map_insert(Header** place, const void* key, int64_t kind, int64_t valueSize) {
    uint64_t bits = readKey(key, kind);
    Header* map = *place;
    if (Entry* found = find(map, bits, kind)) {
        if (kind == kStringKey) agn_rt_free(reinterpret_cast<void*>(bits));
        return valueOf(found);
    }
    if (map == nullptr) {
        *place = map = allocate(kInitialCapacity, valueSize);
    } else if (map->used == map->capacity) {
        bool crowded = map->length >= map->capacity / 2;
        *place = map = rebuild(map, crowded ? map->capacity * 2 : map->capacity);
    }
    Entry* created = entry(map, map->used);
    created->hash = hashKey(bits, kind);
    created->alive = 1;
    created->key = bits;
    link(map, created->hash, map->used++);
    map->length++;
    return valueOf(created);
}

extern "C" void agn_rt_map_remove(Header* map, const void* key, int64_t kind, void* removed) {
    Entry* found = require(map, key, kind);
    memcpy(removed, valueOf(found), static_cast<size_t>(map->valueSize));
    if (kind == kStringKey) agn_rt_free(reinterpret_cast<void*>(found->key));
    found->alive = 0;
    map->length--;
}

extern "C" int64_t agn_rt_map_used(const Header* map) { return map == nullptr ? 0 : map->used; }

extern "C" void* agn_rt_map_slot(Header* map, int64_t index) {
    Entry* found = entry(map, index);
    return found->alive != 0 ? valueOf(found) : nullptr;
}

extern "C" void agn_rt_map_free(Header* map, int64_t kind) {
    if (map == nullptr) return;
    if (kind == kStringKey) {
        for (int64_t i = 0; i < map->used; i++) {
            Entry* found = entry(map, i);
            if (found->alive != 0) agn_rt_free(reinterpret_cast<void*>(found->key));
        }
    }
    agn_rt_free(map);
}

extern "C" Header* agn_rt_map_clone(Header* map, int64_t kind) {
    if (map == nullptr || map->length == 0) return nullptr;
    uint64_t size = sizeof(Header) +
                    static_cast<uint64_t>(tableSize(map)) * sizeof(int64_t) +
                    static_cast<uint64_t>(map->capacity * stride(map->valueSize));
    auto* copy = static_cast<Header*>(agn_rt_alloc(size));
    memcpy(copy, map, static_cast<size_t>(size));
    if (kind == kStringKey) {
        for (int64_t i = 0; i < copy->used; i++) {
            Entry* found = entry(copy, i);
            if (found->alive != 0) found->key = copyString(found->key);
        }
    }
    return copy;
}

extern "C" VecHeader* agn_rt_map_keys(Header* map, int64_t kind) {
    VecHeader* keys = nullptr;
    if (map == nullptr) return keys;
    int64_t size = kind == kStringKey ? 8 : kind;
    for (int64_t i = 0; i < map->used; i++) {
        Entry* found = entry(map, i);
        if (found->alive == 0) continue;
        uint64_t bits = kind == kStringKey ? copyString(found->key) : found->key;
        memcpy(agn_rt_vec_push(&keys, size), &bits, static_cast<size_t>(size));
    }
    return keys;
}
