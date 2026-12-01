#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace d3d12_rehook {

enum class Policy {
    SkipWhenIntact,
    Legacy,
};

inline Policy parse_policy(const char* value) {
    if (value != nullptr && (std::strcmp(value, "legacy") == 0 || std::strcmp(value, "0") == 0)) {
        return Policy::Legacy;
    }

    return Policy::SkipWhenIntact;
}

inline const char* policy_name(Policy policy) {
    return policy == Policy::Legacy ? "legacy" : "skip-when-intact";
}

inline bool hooks_intact(bool hooked, bool slots_known, const void* present_slot_value, const void* present1_slot_value,
                         const void* present_detour, const void* present1_detour) {
    return hooked && slots_known && present_detour != nullptr && present1_detour != nullptr &&
           present_slot_value == present_detour && present1_slot_value == present1_detour;
}

inline bool should_rehook(Policy policy, bool intact) {
    return policy == Policy::Legacy || !intact;
}

inline bool should_log_skip(uint64_t skip_index) {
    return skip_index <= 1 || skip_index % 10 == 0;
}

struct CompleteObjectLocator64 {
    uint32_t signature;
    uint32_t offset;
    uint32_t cd_offset;
    uint32_t type_descriptor;
    uint32_t class_descriptor;
    uint32_t self;
};

template <typename Reader, typename ModuleBase>
uintptr_t checked_type_descriptor(uintptr_t obj, Reader&& read, ModuleBase&& module_base) {
    uintptr_t vtable{};

    if (obj == 0 || !read(obj, &vtable, sizeof(vtable)) || vtable < sizeof(uintptr_t)) {
        return 0;
    }

    uintptr_t locator{};

    if (!read(vtable - sizeof(uintptr_t), &locator, sizeof(locator)) || locator == 0) {
        return 0;
    }

    CompleteObjectLocator64 col{};

    if (!read(locator, &col, sizeof(col)) || col.signature != 1) {
        return 0;
    }

    const uintptr_t base = module_base(locator);

    if (base == 0 || base + (uintptr_t)col.self != locator) {
        return 0;
    }

    const uintptr_t type_descriptor = base + (uintptr_t)col.type_descriptor;

    char prefix[4]{};

    if (!read(type_descriptor + 2 * sizeof(uintptr_t), prefix, 3)) {
        return 0;
    }

    if (prefix[0] != '.' || prefix[1] != '?' || prefix[2] != 'A') {
        return 0;
    }

    return type_descriptor;
}

}
