// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#pragma once

#include <stddef.h>
#include <stdint.h>

#define AGN_JOIN_TOKENS(a, b) a##b
#define AGN_JOIN(a, b) AGN_JOIN_TOKENS(a, b)
#define AGN_FUNC(name) AGN_JOIN(AGN_MODULE_PREFIX, name)
#define AGN_EXPORT extern "C"

/** A zero-terminated Agnostic string. An empty string may be a null pointer. */
typedef const char* agn_string;

/** Allocates memory that agn_free releases. Stops the program if there is none. */
extern "C" void* agn_rt_alloc(uint64_t size);
extern "C" void agn_rt_free(void* pointer);

inline void* agn_alloc(size_t size) { return agn_rt_alloc(size); }

inline void agn_free(void* pointer) { agn_rt_free(pointer); }

inline size_t agn_string_length(agn_string text) {
    size_t length = 0;
    if (text) {
        while (text[length] != '\0') length++;
    }
    return length;
}

/** Returns a string of the given length to fill in. A function that returns a string must create it here. */
inline char* agn_string_new(size_t length) {
    char* text = static_cast<char*>(agn_alloc(length + 1));
    text[length] = '\0';
    return text;
}

inline char* agn_string_copy(const char* data, size_t length) {
    char* text = agn_string_new(length);
    for (size_t i = 0; i < length; i++) text[i] = data[i];
    return text;
}
