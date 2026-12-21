#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

#include "sdk/schema.h"
#include "core/log.h"
#include "core/memory.h"
#include "schema_runtime.hpp"

#include <atomic>
#include <limits>

// Schema metadata layout (Deadlock / Windows):
//   +0x20 int32  m_nSizeOf
//   +0x24 uint16 m_nFieldSize
//   +0x29 uint8  m_nBaseClassSize
//   +0x30 ptr    m_pFields      -> SchemaClassFieldData_t[] (stride 0x20)
//   +0x38 ptr    m_pBaseClasses -> SchemaBaseClassInfoData_t[] (stride 0x10)
namespace {

constexpr int CLS_SIZEOF = 0x20;
constexpr int CLS_FIELD_COUNT = 0x24;
constexpr int CLS_BASE_COUNT = 0x29;
constexpr int CLS_FIELDS = 0x30;
constexpr int CLS_BASES = 0x38;

constexpr int FIELD_STRIDE = 0x20;
constexpr int FIELD_NAME = 0x00;
constexpr int FIELD_TYPE = 0x08;
constexpr int FIELD_OFFSET = 0x10;
constexpr int TYPE_NAME = 0x08;

constexpr int BASE_STRIDE = 0x10;
constexpr int BASE_CLASS_PTR = 0x08;

struct SchemaReadGuard {
    SchemaReadGuard() { ++Mem::g_guardDepth; }
    ~SchemaReadGuard() { --Mem::g_guardDepth; }
    SchemaReadGuard(const SchemaReadGuard&) = delete;
    SchemaReadGuard& operator=(const SchemaReadGuard&) = delete;
};

void* FindClass(const char* module, const char* className) {
    if (!module || !*module || !className || !*className) {
        return nullptr;
    }
    SchemaReadGuard guard;
    void* system = sdk::schema::get_schema_system();
    if (!system) {
        return nullptr;
    }
    void* scope = sdk::schema::find_type_scope(system, module);
    if (!scope) {
        return nullptr;
    }
    return sdk::schema::find_declared_class(scope, className);
}

int FieldOffsetRec(uintptr_t cls, const char* field, int depth) {
    if (!cls || depth > 16) {
        return -1;
    }

    const int16_t nFields = Mem::Read<int16_t>(cls + CLS_FIELD_COUNT);
    const uintptr_t pFields = Mem::Read<uintptr_t>(cls + CLS_FIELDS);
    if (pFields && nFields > 0 && nFields < 4096) {
        for (int i = 0; i < nFields; ++i) {
            const uintptr_t f = pFields + static_cast<uintptr_t>(i) * FIELD_STRIDE;
            const uintptr_t namePtr = Mem::Read<uintptr_t>(f + FIELD_NAME);
            if (!namePtr) {
                continue;
            }
            if (Mem::ReadString(namePtr, 128) == field) {
                return Mem::Read<int32_t>(f + FIELD_OFFSET);
            }
        }
    }

    const int8_t nBases = Mem::Read<int8_t>(cls + CLS_BASE_COUNT);
    const uintptr_t pBases = Mem::Read<uintptr_t>(cls + CLS_BASES);
    if (pBases && nBases > 0 && nBases < 64) {
        for (int i = 0; i < nBases; ++i) {
            const uintptr_t baseEntry = pBases + static_cast<uintptr_t>(i) * BASE_STRIDE;
            const uintptr_t baseCls = Mem::Read<uintptr_t>(baseEntry + BASE_CLASS_PTR);
            const int r = FieldOffsetRec(baseCls, field, depth + 1);
            if (r >= 0) {
                const uint32_t baseOffset = Mem::Read<uint32_t>(baseEntry);
                const uint64_t offset = static_cast<uint64_t>(baseOffset) + static_cast<uint64_t>(r);
                if (offset <= static_cast<uint64_t>((std::numeric_limits<int>::max)())) {
                    return static_cast<int>(offset);
                }
            }
        }
    }
    return -1;
}

void AllFieldsRec(uintptr_t cls, int baseOff, int depth, std::vector<Schema::FieldInfo>& out) {
    if (!cls || depth > 16 || out.size() > 8192) {
        return;
    }

    const int8_t nBases = Mem::Read<int8_t>(cls + CLS_BASE_COUNT);
    const uintptr_t pBases = Mem::Read<uintptr_t>(cls + CLS_BASES);
    if (pBases && nBases > 0 && nBases < 64) {
        for (int i = 0; i < nBases; ++i) {
            const uintptr_t baseEntry = pBases + static_cast<uintptr_t>(i) * BASE_STRIDE;
            const uint32_t unOff = Mem::Read<uint32_t>(baseEntry);
            const uintptr_t baseCls = Mem::Read<uintptr_t>(baseEntry + BASE_CLASS_PTR);
            AllFieldsRec(baseCls, baseOff + static_cast<int>(unOff), depth + 1, out);
        }
    }

    const int16_t nFields = Mem::Read<int16_t>(cls + CLS_FIELD_COUNT);
    const uintptr_t pFields = Mem::Read<uintptr_t>(cls + CLS_FIELDS);
    if (pFields && nFields > 0 && nFields < 4096) {
        for (int i = 0; i < nFields; ++i) {
            const uintptr_t f = pFields + static_cast<uintptr_t>(i) * FIELD_STRIDE;
            const uintptr_t namePtr = Mem::Read<uintptr_t>(f + FIELD_NAME);
            if (!namePtr) {
                continue;
            }
            Schema::FieldInfo fi;
            fi.name = Mem::ReadString(namePtr, 128);
            fi.offset = baseOff + Mem::Read<int32_t>(f + FIELD_OFFSET);
            const uintptr_t typePtr = Mem::Read<uintptr_t>(f + FIELD_TYPE);
            const uintptr_t typeName = typePtr ? Mem::Read<uintptr_t>(typePtr + TYPE_NAME) : 0;
            if (typeName) {
                fi.type = Mem::ReadString(typeName, 128);
            }
            out.push_back(std::move(fi));
        }
    }
}

std::atomic<bool> g_loggedInit{false};

} // namespace

namespace Schema {

bool Init() {
    SchemaReadGuard guard;
    void* system = sdk::schema::get_schema_system();
    if (!system) {
        return false;
    }
    if (!g_loggedInit.exchange(true, std::memory_order_relaxed)) {
        Log::Print("[schema] Dezlock-dump CSchemaSystem at 0x%llX\n",
                   static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(system)));
    }
    return true;
}

bool Ready() {
    return Init();
}

int FieldOffset(const char* module, const char* className, const char* field) {
    if (!module || !*module || !className || !*className || !field || !*field) {
        return -1;
    }
    if (!Init()) {
        return -1;
    }
    SchemaReadGuard guard;
    const int offset = sdk::schema::resolve_offset(module, className, field);
    if (offset >= 0) {
        return offset;
    }
    void* cls = FindClass(module, className);
    if (!cls) {
        return -1;
    }
    return FieldOffsetRec(reinterpret_cast<uintptr_t>(cls), field, 0);
}

int ClassSize(const char* module, const char* className) {
    if (!Init()) {
        return -1;
    }
    void* cls = FindClass(module, className);
    if (!cls) {
        return -1;
    }
    return Mem::Read<int32_t>(reinterpret_cast<uintptr_t>(cls) + CLS_SIZEOF);
}

int FieldCount(const char* module, const char* className) {
    if (!Init()) {
        return -1;
    }
    void* cls = FindClass(module, className);
    if (!cls) {
        return -1;
    }
    return Mem::Read<int16_t>(reinterpret_cast<uintptr_t>(cls) + CLS_FIELD_COUNT);
}

bool FieldAt(const char* module, const char* className, int i,
             std::string& outName, int& outOffset) {
    if (!Init()) {
        return false;
    }
    void* cls = FindClass(module, className);
    if (!cls) {
        return false;
    }
    const uintptr_t c = reinterpret_cast<uintptr_t>(cls);
    const int16_t nFields = Mem::Read<int16_t>(c + CLS_FIELD_COUNT);
    if (i < 0 || i >= nFields) {
        return false;
    }
    const uintptr_t pFields = Mem::Read<uintptr_t>(c + CLS_FIELDS);
    if (!pFields) {
        return false;
    }
    const uintptr_t f = pFields + static_cast<uintptr_t>(i) * FIELD_STRIDE;
    const uintptr_t namePtr = Mem::Read<uintptr_t>(f + FIELD_NAME);
    outName = namePtr ? Mem::ReadString(namePtr, 128) : std::string{};
    outOffset = Mem::Read<int32_t>(f + FIELD_OFFSET);
    return true;
}

bool AllFields(const char* module, const char* className, std::vector<FieldInfo>& out) {
    if (!Init()) {
        return false;
    }
    void* cls = FindClass(module, className);
    if (!cls) {
        return false;
    }
    AllFieldsRec(reinterpret_cast<uintptr_t>(cls), 0, 0, out);
    return true;
}

} // namespace Schema
