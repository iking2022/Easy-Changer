#pragma once

#include <cstdint>
#include <string>
#include <vector>

// Runtime Source 2 schema resolver backed by Dezlock-dump's schema runtime.
namespace Schema {

// Lazily resolves CSchemaSystem on first call. Safe to call repeatedly.
bool Init();

bool Ready();

// Offset of `field` within `className` (recursing base classes), or -1 if unavailable.
int FieldOffset(const char* module, const char* className, const char* field);

// Size (m_nSizeOf) of the class, or -1 if not found.
int ClassSize(const char* module, const char* className);

// Number of own (non-inherited) fields, or -1 if class not found.
int FieldCount(const char* module, const char* className);

// Writes field name and offset of own field #i into out params.
bool FieldAt(const char* module, const char* className, int i,
             std::string& outName, int& outOffset);

struct FieldInfo {
    std::string name;
    int offset;
    std::string type;
};

// Enumerates all fields of the class and its base classes with accumulated offsets.
bool AllFields(const char* module, const char* className, std::vector<FieldInfo>& out);

} // namespace Schema
