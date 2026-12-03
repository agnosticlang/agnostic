// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include "parser/layout.hpp"

#include <algorithm>

namespace agn::parser {

namespace {

constexpr unsigned long kTagSize = 8;

unsigned long alignUp(unsigned long value, unsigned long align) { return (value + align - 1) / align * align; }

} // namespace

bool Layout::isEnum(const std::string& structName) const { return checker_.dataEnums().count(structName) != 0; }

size_t Layout::variantCount(const std::string& structName) const {
    return checker_.dataEnums().at(structName).variants.size();
}

size_t Layout::fieldVariant(const std::string& structName, size_t field) const {
    auto& sizes = checker_.dataEnums().at(structName).payloadSizes;
    size_t first = 1;
    for (size_t variant = 0; variant < sizes.size(); variant++) {
        if (field < first + sizes[variant]) return variant;
        first += sizes[variant];
    }
    return sizes.size();
}

unsigned long Layout::fieldOffset(const std::string& structName, size_t field) const {
    auto& fields = checker_.structs().at(structName);
    unsigned long offset = 0;
    if (!isEnum(structName)) {
        for (size_t i = 0; i < field; i++) {
            offset = alignUp(offset, align(fields[i].second)) + size(fields[i].second);
        }
        return alignUp(offset, align(fields[field].second));
    }
    if (field == 0) return 0;
    size_t variant = fieldVariant(structName, field);
    offset = kTagSize;
    for (size_t i = 1; i < field; i++) {
        if (fieldVariant(structName, i) != variant) continue;
        offset = alignUp(offset, align(fields[i].second)) + size(fields[i].second);
    }
    return alignUp(offset, align(fields[field].second));
}

unsigned long Layout::variantSize(const std::string& structName, size_t variant) const {
    auto& fields = checker_.structs().at(structName);
    unsigned long end = kTagSize;
    for (size_t i = 1; i < fields.size(); i++) {
        if (fieldVariant(structName, i) != variant) continue;
        end = fieldOffset(structName, i) + size(fields[i].second);
    }
    return end;
}

unsigned long Layout::align(const Type& type) const {
    if (type.kind == TypeKind::Array) return align(*type.elementType);
    if (type.kind != TypeKind::Struct) return size(type);
    auto found = checker_.structs().find(type.structName);
    if (found == checker_.structs().end()) return 1;
    if (isEnum(type.structName)) return kTagSize;
    unsigned long result = 1;
    for (auto& field : found->second) result = std::max(result, align(field.second));
    return result;
}

unsigned long Layout::size(const Type& type) const {
    switch (type.kind) {
        case TypeKind::I32: case TypeKind::U32: return 4;
        case TypeKind::I8: case TypeKind::U8: case TypeKind::Bool: return 1;
        case TypeKind::Array: return size(*type.elementType) * type.arraySize;
        case TypeKind::Struct: break;
        default: return 8;
    }
    auto found = checker_.structs().find(type.structName);
    if (found == checker_.structs().end()) return 0;
    unsigned long end = 0;
    if (isEnum(type.structName)) {
        end = 2 * kTagSize;
        for (size_t variant = 0; variant < variantCount(type.structName); variant++) {
            end = std::max(end, variantSize(type.structName, variant));
        }
    } else if (!found->second.empty()) {
        size_t last = found->second.size() - 1;
        end = fieldOffset(type.structName, last) + size(found->second[last].second);
    }
    return alignUp(end, align(type));
}

} // namespace agn::parser
