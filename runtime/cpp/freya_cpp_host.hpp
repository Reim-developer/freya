// freya_cpp_host.hpp - declared host functions, in generated
// form.
//
// Runtime template header for C++20 code generated from a
// program that declares host functions in source (freya
// build --target cpp) or registers native functions through
// the embedding API (freya_embed_generate_cpp). Emitted only
// when a host function is reachable from main; a program
// that reaches none never mentions this surface.
//
// The host program links one extra translation unit beside
// the generated one and registers each reachable host
// function by its declared name before main runs, for
// example from a static initializer:
//
//   static int host_add(void* userdata,
//                       const FreyaCppHostValue* args,
//                       std::size_t argc,
//                       FreyaCppHostValue* result,
//                       char* error,
//                       std::size_t error_capacity) { ... }
//   static int registered = freya_cpp_register_host(
//       "host_add", host_add, nullptr);
//
// Values cross as trees with the same layout and kind
// numbering as FreyaEmbedValue in Freya.h: void, int, float,
// bool, string, array, map, struct, tuple, enum (including
// Option and Result), set, range, and ptr. Arguments are
// borrowed for the call; the callback transfers ownership of
// its result tree to the generated program, which frees it
// with the same rules as freya_embed_value_free. Returning
// nonzero with a message in error makes the Freya call a
// runtime error at its call site, exactly as in the VM.
//
// Copyright 2026 Scheherazade. Licensed under Apache-2.0; see
// the NOTICE file shipped with Freya.

#pragma once

#include "freya_cpp_collections.hpp"

extern "C" {

enum FreyaCppHostKind {
    FREYA_CPP_HOST_VOID = 0,
    FREYA_CPP_HOST_INT,
    FREYA_CPP_HOST_FLOAT,
    FREYA_CPP_HOST_BOOL,
    FREYA_CPP_HOST_STRING,
    FREYA_CPP_HOST_ARRAY,
    FREYA_CPP_HOST_MAP,
    FREYA_CPP_HOST_STRUCT,
    FREYA_CPP_HOST_TUPLE,
    FREYA_CPP_HOST_ENUM,
    FREYA_CPP_HOST_SET,
    FREYA_CPP_HOST_RANGE,
    FREYA_CPP_HOST_PTR
};

struct FreyaCppHostValue {
    FreyaCppHostKind kind;
    std::int64_t int_value;
    double float_value;
    int bool_value;
    const char* string_value;
    FreyaCppHostValue* items;
    FreyaCppHostValue* keys;
    const char** field_names;
    const char* type_name;
    std::size_t count;
};

typedef int (*FreyaCppHostCallback)(void* userdata,
                                    const FreyaCppHostValue* args,
                                    std::size_t argc,
                                    FreyaCppHostValue* result,
                                    char* error,
                                    std::size_t error_capacity);

// Registers one reachable host function by name. Returns 0
// on success, 1 when no reachable host function has that
// name, 2 when the name is already registered, and 3 when
// the callback is null. Registration is explicit: a call to
// a host function nobody registered is the same runtime
// error the VM reports, never a silent default.
int freya_cpp_register_host(const char* name,
                            FreyaCppHostCallback callback,
                            void* userdata);

} // extern "C"

namespace frt {

// One slot per reachable host function, in declaration
// order. The generated translation unit defines the table
// as plain zero-initialized storage, so a host static
// initializer in another translation unit can register
// before main regardless of initialization order.
struct HostSlot {
    const char* name;
    FreyaCppHostCallback callback;
    void* userdata;
};

HostSlot* host_slots();
std::size_t host_slot_count();

inline void* host_alloc(std::size_t bytes) {
    void* memory = std::malloc(bytes == 0 ? 1 : bytes);
    if (memory == nullptr) {
        std::fputs("freya: out of memory\n", stderr);
        std::abort();
    }
    return memory;
}

inline char* host_duplicate(const char* text) {
    std::size_t length = std::strlen(text) + 1;
    char* copy = static_cast<char*>(host_alloc(length));
    std::memcpy(copy, text, length);
    return copy;
}

inline FreyaCppHostValue host_value(FreyaCppHostKind kind) {
    FreyaCppHostValue value{};
    value.kind = kind;
    return value;
}

inline FreyaCppHostValue host_int(std::int64_t number) {
    FreyaCppHostValue value = host_value(FREYA_CPP_HOST_INT);
    value.int_value = number;
    return value;
}

inline FreyaCppHostValue host_float(double number) {
    FreyaCppHostValue value = host_value(FREYA_CPP_HOST_FLOAT);
    value.float_value = number;
    return value;
}

inline FreyaCppHostValue host_bool(bool boolean) {
    FreyaCppHostValue value = host_value(FREYA_CPP_HOST_BOOL);
    value.bool_value = boolean ? 1 : 0;
    return value;
}

// The embedding tree is NUL-terminated text, so a Freya
// string crosses up to its first NUL byte, exactly as the
// VM conversion does.
inline FreyaCppHostValue host_string(const std::string& text) {
    FreyaCppHostValue value = host_value(FREYA_CPP_HOST_STRING);
    value.string_value = host_duplicate(text.c_str());
    return value;
}

inline FreyaCppHostValue host_items(FreyaCppHostKind kind,
                                    std::size_t count) {
    FreyaCppHostValue value = host_value(kind);
    value.count = count;
    if (count > 0) {
        value.items = static_cast<FreyaCppHostValue*>(
            host_alloc(count * sizeof(FreyaCppHostValue)));
        for (std::size_t i = 0; i < count; i++) {
            value.items[i] = host_value(FREYA_CPP_HOST_VOID);
        }
    }
    return value;
}

inline FreyaCppHostValue host_map(std::size_t count) {
    FreyaCppHostValue value =
        host_items(FREYA_CPP_HOST_MAP, count);
    if (count > 0) {
        value.keys = static_cast<FreyaCppHostValue*>(
            host_alloc(count * sizeof(FreyaCppHostValue)));
        for (std::size_t i = 0; i < count; i++) {
            value.keys[i] = host_value(FREYA_CPP_HOST_VOID);
        }
    }
    return value;
}

inline FreyaCppHostValue host_struct(const char* type_name,
                                     std::size_t count) {
    FreyaCppHostValue value =
        host_items(FREYA_CPP_HOST_STRUCT, count);
    value.type_name = host_duplicate(type_name);
    if (count > 0) {
        value.field_names = static_cast<const char**>(
            host_alloc(count * sizeof(const char*)));
        for (std::size_t i = 0; i < count; i++) {
            value.field_names[i] = nullptr;
        }
    }
    return value;
}

inline FreyaCppHostValue host_enum(const char* type_name,
                                   const char* variant_name) {
    FreyaCppHostValue value = host_value(FREYA_CPP_HOST_ENUM);
    value.type_name = host_duplicate(type_name);
    value.string_value = host_duplicate(variant_name);
    return value;
}

// Takes ownership of the payload tree.
inline FreyaCppHostValue host_enum_payload(
    const char* type_name, const char* variant_name,
    FreyaCppHostValue payload) {
    FreyaCppHostValue value = host_enum(type_name, variant_name);
    value.count = 1;
    value.items = static_cast<FreyaCppHostValue*>(
        host_alloc(sizeof(FreyaCppHostValue)));
    value.items[0] = payload;
    return value;
}

inline FreyaCppHostValue host_range(std::int64_t start,
                                    std::int64_t end,
                                    bool inclusive) {
    FreyaCppHostValue value = host_value(FREYA_CPP_HOST_RANGE);
    value.int_value = start;
    value.bool_value = inclusive ? 1 : 0;
    value.count = 1;
    value.items = static_cast<FreyaCppHostValue*>(
        host_alloc(sizeof(FreyaCppHostValue)));
    value.items[0] = host_int(end);
    return value;
}

inline FreyaCppHostValue host_ptr(const void* pointer) {
    FreyaCppHostValue value = host_value(FREYA_CPP_HOST_PTR);
    value.int_value = static_cast<std::int64_t>(
        reinterpret_cast<std::uintptr_t>(pointer));
    return value;
}

// Releases an owned tree, mirroring freya_embed_value_free.
inline void host_value_free(FreyaCppHostValue* value) {
    if (value == nullptr) return;
    std::free(const_cast<char*>(value->string_value));
    std::free(const_cast<char*>(value->type_name));
    for (std::size_t i = 0; i < value->count; i++) {
        if (value->items != nullptr) {
            host_value_free(&value->items[i]);
        }
        if (value->keys != nullptr) {
            host_value_free(&value->keys[i]);
        }
        if (value->field_names != nullptr) {
            std::free(const_cast<char*>(value->field_names[i]));
        }
    }
    std::free(value->items);
    std::free(value->keys);
    std::free(const_cast<const char**>(value->field_names));
    *value = host_value(FREYA_CPP_HOST_VOID);
}

// Owns one tree across the callback and every exit path.
struct HostTreeGuard {
    FreyaCppHostValue* tree;
    explicit HostTreeGuard(FreyaCppHostValue* owned)
        : tree(owned) {}
    ~HostTreeGuard() { host_value_free(tree); }
    HostTreeGuard(const HostTreeGuard&) = delete;
    HostTreeGuard& operator=(const HostTreeGuard&) = delete;
};

[[noreturn]] inline void host_kind_mismatch(Span span) {
    fail(span, "E1007", "embed value kind does not match the "
               "declared type");
}

// The two directions keep the VM messages: building a tree
// from a Freya value reports the result wording, converting
// a host tree back reports the embed wording.
inline void host_check_depth(int depth, Span span, bool to_tree) {
    if (depth > 64) {
        fail(span, "E1007", to_tree ? "result value is nested too deeply"
                           : "embed value tree is nested too "
                             "deeply");
    }
}

} // namespace frt
