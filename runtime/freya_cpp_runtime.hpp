// freya_cpp_runtime.hpp - runtime support for C++20 code generated
// by `freya build --target cpp`.
//
// Generated programs are a single self-contained C++20 translation
// unit: the compiler inlines this header into the output, so no
// separate runtime library is needed at build or run time. This
// file is also shipped with the distribution for reference.
//
// Memory model: values are RAII. Scalars, strings, structs, enums
// and tuples are plain C++ values copied by value. Arrays, maps,
// sets, trait objects, closure environments, iterators, futures,
// tasks, channels and captured mutable variables are shared
// references held by std::shared_ptr, matching Freya sharing
// semantics. Reference cycles through shared values are not
// collected in generated code and leak until process exit; the
// Freya VM collects them. Acyclic values are released
// deterministically, exactly as in the VM.
//
// Copyright 2026 Scheherazade. Licensed under Apache-2.0; see the
// NOTICE file shipped with Freya.

#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cerrno>
#include <condition_variable>
#include <coroutine>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <queue>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <direct.h>
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#else
#include <dlfcn.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#endif

namespace frt {

// Source location attached to runtime errors so generated programs
// report errors in the same form as the VM.
struct Span {
    const char* file = "";
    int line = 0;
    int column = 0;
};

// A Freya runtime error. Carries the source span of the failing
// operation; the generated main wrapper prints it and exits 1.
struct Error : std::exception {
    std::string message;
    Span span;
    bool has_span = false;
    Error(std::string text, Span at)
        : message(std::move(text)), span(at), has_span(true) {}
    explicit Error(std::string text) : message(std::move(text)) {}
    const char* what() const noexcept override {
        return message.c_str();
    }
};

// std.exit unwinds through deferred cleanups to the main wrapper.
struct Exit {
    int code;
};

[[noreturn]] inline void fail(Span span, const std::string& message) {
    throw Error(message, span);
}

[[noreturn]] inline void fail(Span span, const char* message) {
    throw Error(std::string(message), span);
}

// The VM bounds nested calls at 256; generated functions carry the
// same guard so unbounded recursion fails with the same error
// instead of overflowing the native stack.
inline int& call_depth() {
    thread_local int depth = 0;
    return depth;
}

template <typename T>
struct Array;

inline void check_call_depth(Span span) {
    if (call_depth() >= 256) {
        fail(span, "recursion limit exceeded (256 nested calls)");
    }
}

struct DepthGuard {
    explicit DepthGuard(Span span) {
        if (++call_depth() > 256) {
            --call_depth();
            fail(span, "recursion limit exceeded (256 nested calls)");
        }
    }
    ~DepthGuard() { --call_depth(); }
    DepthGuard(const DepthGuard&) = delete;
    DepthGuard& operator=(const DepthGuard&) = delete;
};

// Deferred cleanup: runs the closure when the enclosing block
// exits, on every path (return, break, continue, runtime error,
// std.exit). Declaration order gives last-registered-first order.
template <typename F>
struct Defer {
    F cleanup;
    explicit Defer(F fn) : cleanup(std::move(fn)) {}
    ~Defer() noexcept(false) { cleanup(); }
    Defer(const Defer&) = delete;
    Defer& operator=(const Defer&) = delete;
};
template <typename F>
Defer(F) -> Defer<F>;

// Program arguments after the program name, for std.args.
// Freya print writes one LF and read_line accepts LF, CRLF, or
// CR; the standard streams must not translate newlines.
inline void init_streams() {
#if defined(_WIN32)
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stderr), _O_BINARY);
#endif
}

inline std::vector<std::string>& program_args() {
    static std::vector<std::string> args;
    return args;
}

// ----------------------------------------------------------------
// UTF-8. Freya strings are always valid UTF-8 and may contain NUL
// bytes; len and indexing count Unicode scalar values.
// ----------------------------------------------------------------

inline bool is_scalar(char32_t cp) {
    return cp <= 0x10FFFF && !(cp >= 0xD800 && cp <= 0xDFFF);
}

// Decodes one scalar at byte offset `at`. Returns the byte length,
// or 0 when the bytes are not one valid scalar.
inline size_t utf8_decode(const std::string& text, size_t at,
                          char32_t& cp) {
    if (at >= text.size()) return 0;
    const auto* bytes =
        reinterpret_cast<const unsigned char*>(text.data());
    unsigned char first = bytes[at];
    if (first < 0x80) {
        cp = first;
        return 1;
    }
    size_t length;
    char32_t value;
    char32_t minimum;
    if ((first & 0xE0) == 0xC0) {
        length = 2;
        value = first & 0x1F;
        minimum = 0x80;
    } else if ((first & 0xF0) == 0xE0) {
        length = 3;
        value = first & 0x0F;
        minimum = 0x800;
    } else if ((first & 0xF8) == 0xF0) {
        length = 4;
        value = first & 0x07;
        minimum = 0x10000;
    } else {
        return 0;
    }
    if (at + length > text.size()) return 0;
    for (size_t i = 1; i < length; i++) {
        unsigned char next = bytes[at + i];
        if ((next & 0xC0) != 0x80) return 0;
        value = static_cast<char32_t>((value << 6) | (next & 0x3F));
    }
    if (value < minimum || !is_scalar(value)) return 0;
    cp = value;
    return length;
}

inline bool utf8_valid(const std::string& text) {
    size_t at = 0;
    while (at < text.size()) {
        char32_t cp = 0;
        size_t step = utf8_decode(text, at, cp);
        if (step == 0) return false;
        at += step;
    }
    return true;
}

inline void utf8_encode(std::string& out, char32_t cp) {
    uint32_t value = static_cast<uint32_t>(cp);
    if (value < 0x80) {
        out.push_back(static_cast<char>(value));
    } else if (value < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (value >> 6)));
        out.push_back(static_cast<char>(0x80 | (value & 0x3F)));
    } else if (value < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (value >> 12)));
        out.push_back(static_cast<char>(0x80 | ((value >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (value & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (value >> 18)));
        out.push_back(static_cast<char>(0x80 | ((value >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((value >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (value & 0x3F)));
    }
}

inline std::string char_string(char32_t cp) {
    std::string out;
    utf8_encode(out, cp);
    return out;
}

inline int64_t string_len(const std::string& text) {
    int64_t count = 0;
    for (unsigned char byte : text) {
        if ((byte & 0xC0) != 0x80) count++;
    }
    return count;
}

// Byte offset of the codepoint at `index`, or text.size() when
// index equals the codepoint count. Callers bounds-check first.
inline size_t string_offset(const std::string& text, int64_t index) {
    size_t at = 0;
    int64_t seen = 0;
    while (at < text.size() && seen < index) {
        char32_t cp = 0;
        size_t step = utf8_decode(text, at, cp);
        at += step == 0 ? 1 : step;
        seen++;
    }
    return at;
}

inline char32_t string_index(const std::string& text, int64_t index,
                             Span span) {
    int64_t length = string_len(text);
    if (index < 0 || index >= length) {
        fail(span, "string index " + std::to_string(index) +
                       " is out of bounds for length " +
                       std::to_string(length));
    }
    char32_t cp = 0;
    utf8_decode(text, string_offset(text, index), cp);
    return cp;
}

inline std::string string_slice(const std::string& text, int64_t lo,
                                int64_t hi, Span span) {
    int64_t length = string_len(text);
    if (lo < 0 || hi < lo || hi > length) {
        fail(span, "slice bounds " + std::to_string(lo) + ".." +
                       std::to_string(hi) +
                       " are out of range for length " +
                       std::to_string(length));
    }
    size_t begin = string_offset(text, lo);
    size_t end = string_offset(text, hi);
    return text.substr(begin, end - begin);
}

inline bool is_space(char32_t cp) {
    if (cp == ' ' || cp == '\t' || cp == '\n' || cp == '\r' ||
        cp == '\v' || cp == '\f') {
        return true;
    }
    return cp == 0x00A0 || cp == 0x1680 ||
           (cp >= 0x2000 && cp <= 0x200A) || cp == 0x2028 ||
           cp == 0x2029 || cp == 0x202F || cp == 0x205F ||
           cp == 0x3000;
}

// Simple one-to-one case mapping, matching the VM exactly: ASCII,
// Latin-1, Greek and Cyrillic ranges.
inline char32_t to_upper(char32_t cp) {
    if (cp >= 'a' && cp <= 'z') return cp - 32;
    if (cp >= 0x00E0 && cp <= 0x00FE && cp != 0x00F7) return cp - 32;
    if (cp == 0x00FF) return 0x0178;
    if (cp >= 0x03B1 && cp <= 0x03C1) return cp - 32;
    if (cp >= 0x03C3 && cp <= 0x03CB) return cp - 32;
    if (cp == 0x03C2) return 0x03A3;
    if (cp >= 0x0430 && cp <= 0x044F) return cp - 32;
    if (cp >= 0x0450 && cp <= 0x045F) return cp - 80;
    return cp;
}

inline char32_t to_lower(char32_t cp) {
    if (cp >= 'A' && cp <= 'Z') return cp + 32;
    if (cp >= 0x00C0 && cp <= 0x00DE && cp != 0x00D7) return cp + 32;
    if (cp == 0x0178) return 0x00FF;
    if (cp >= 0x0391 && cp <= 0x03A1) return cp + 32;
    if (cp >= 0x03A3 && cp <= 0x03AB) return cp + 32;
    if (cp >= 0x0410 && cp <= 0x042F) return cp + 32;
    if (cp >= 0x0400 && cp <= 0x040F) return cp + 80;
    return cp;
}

inline std::string string_map_case(const std::string& text,
                                   bool upper) {
    std::string out;
    out.reserve(text.size());
    size_t at = 0;
    while (at < text.size()) {
        char32_t cp = 0;
        size_t step = utf8_decode(text, at, cp);
        if (step == 0) {
            out.push_back(text[at]);
            at++;
            continue;
        }
        utf8_encode(out, upper ? to_upper(cp) : to_lower(cp));
        at += step;
    }
    return out;
}

inline std::string string_upper(const std::string& text) {
    return string_map_case(text, true);
}

inline std::string string_lower(const std::string& text) {
    return string_map_case(text, false);
}

inline std::string string_trim(const std::string& text) {
    size_t begin = 0;
    size_t end = text.size();
    while (begin < end) {
        char32_t cp = 0;
        size_t step = utf8_decode(text, begin, cp);
        if (step == 0 || !is_space(cp)) break;
        begin += step;
    }
    while (end > begin) {
        size_t at = end - 1;
        while (at > begin &&
               (static_cast<unsigned char>(text[at]) & 0xC0) == 0x80) {
            at--;
        }
        char32_t cp = 0;
        size_t step = utf8_decode(text, at, cp);
        if (step == 0 || at + step != end || !is_space(cp)) break;
        end = at;
    }
    return text.substr(begin, end - begin);
}


inline std::string string_replace(const std::string& text,
                                  const std::string& from,
                                  const std::string& to) {
    if (from.empty()) return text;
    std::string out;
    size_t at = 0;
    for (;;) {
        size_t found = text.find(from, at);
        if (found == std::string::npos) {
            out.append(text, at, std::string::npos);
            return out;
        }
        out.append(text, at, found - at);
        out.append(to);
        at = found + from.size();
    }
}

inline std::string string_reverse(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    size_t end = text.size();
    while (end > 0) {
        size_t at = end - 1;
        while (at > 0 &&
               (static_cast<unsigned char>(text[at]) & 0xC0) == 0x80) {
            at--;
        }
        out.append(text, at, end - at);
        end = at;
    }
    return out;
}

inline int64_t string_count(const std::string& text,
                            const std::string& needle) {
    if (needle.empty()) return 0;
    int64_t count = 0;
    size_t at = 0;
    for (;;) {
        size_t found = text.find(needle, at);
        if (found == std::string::npos) return count;
        count++;
        at = found + needle.size();
    }
}

inline std::string string_repeat(const std::string& text,
                                 int64_t count, Span span) {
    if (count < 0) fail(span, "string repeat count is negative");
    if (!text.empty() &&
        static_cast<uint64_t>(count) >
            (64ull * 1024 * 1024) / text.size()) {
        fail(span, "string repeat result is too large");
    }
    std::string out;
    out.reserve(text.size() * static_cast<size_t>(count));
    for (int64_t i = 0; i < count; i++) out.append(text);
    return out;
}

inline std::string concat(const std::string& a, const std::string& b) {
    return a + b;
}
inline std::string concat(const std::string& a, char32_t b) {
    std::string out = a;
    utf8_encode(out, b);
    return out;
}
inline std::string concat(char32_t a, const std::string& b) {
    std::string out;
    utf8_encode(out, a);
    out.append(b);
    return out;
}

// ----------------------------------------------------------------
// Scalar formatting and printing. Floats print with %.15g (float)
// and %.9g (f32), matching the VM byte for byte.
// ----------------------------------------------------------------

inline std::string format_scalar(int64_t value) {
    return std::to_string(value);
}
inline std::string format_scalar(int32_t value) {
    return std::to_string(value);
}
inline std::string format_scalar(uint32_t value) {
    return std::to_string(value);
}
inline std::string format_scalar(uint64_t value) {
    return std::to_string(value);
}
inline std::string format_scalar(bool value) {
    return value ? "true" : "false";
}
inline std::string format_scalar(char32_t value) {
    return char_string(value);
}
inline std::string format_scalar(const std::string& value) {
    return value;
}
inline std::string format_scalar(double value) {
    char buffer[64];
    std::snprintf(buffer, sizeof buffer, "%.15g", value);
    return buffer;
}
inline std::string format_scalar(float value) {
    char buffer[64];
    std::snprintf(buffer, sizeof buffer, "%.9g",
                  static_cast<double>(value));
    return buffer;
}

// Interpolation format spec: {value:width.precision}. Width pads
// left with spaces to a codepoint width; precision is decimal
// places for floats and a codepoint cap for strings and chars.
inline std::string format_padded(std::string text, int64_t width) {
    int64_t length = string_len(text);
    if (width > length) {
        text.insert(0, static_cast<size_t>(width - length), ' ');
    }
    return text;
}

template <typename T>
std::string format_value(T value, int64_t width, int64_t precision) {
    std::string text;
    if constexpr (std::is_same_v<T, double> ||
                  std::is_same_v<T, float>) {
        if (precision >= 0) {
            int needed = std::snprintf(
                nullptr, 0, "%.*f", static_cast<int>(precision),
                static_cast<double>(value));
            text.resize(static_cast<size_t>(needed) + 1);
            std::snprintf(text.data(), text.size(), "%.*f",
                          static_cast<int>(precision),
                          static_cast<double>(value));
            text.resize(static_cast<size_t>(needed));
        } else {
            text = format_scalar(value);
        }
    } else if constexpr (std::is_same_v<T, std::string>) {
        text = value;
        if (precision >= 0 && string_len(text) > precision) {
            text = string_slice(text, 0, precision, Span{});
        }
    } else if constexpr (std::is_same_v<T, char32_t>) {
        text = precision == 0 ? std::string() : char_string(value);
    } else {
        text = format_scalar(value);
    }
    return format_padded(std::move(text), width);
}

inline std::mutex& print_mutex() {
    static std::mutex mutex;
    return mutex;
}

template <typename T>
void print_value(T value) {
    std::string text = format_scalar(value);
    text.push_back('\n');
    std::lock_guard<std::mutex> lock(print_mutex());
    std::fwrite(text.data(), 1, text.size(), stdout);
    std::fflush(stdout);
}

// ----------------------------------------------------------------
// Checked arithmetic. Integer overflow, division by zero and
// out-of-range shifts are runtime errors, never wraparound.
// ----------------------------------------------------------------

template <typename T>
T checked_add(T a, T b, Span span) {
    constexpr T max = std::numeric_limits<T>::max();
    constexpr T min = std::numeric_limits<T>::min();
    if constexpr (std::is_signed_v<T>) {
        if ((b > 0 && a > max - b) || (b < 0 && a < min - b)) {
            fail(span, "integer overflow");
        }
    } else {
        if (a > max - b) fail(span, "integer overflow");
    }
    return static_cast<T>(a + b);
}
template <typename T>
T checked_sub(T a, T b, Span span) {
    constexpr T max = std::numeric_limits<T>::max();
    constexpr T min = std::numeric_limits<T>::min();
    if constexpr (std::is_signed_v<T>) {
        if ((b < 0 && a > max + b) || (b > 0 && a < min + b)) {
            fail(span, "integer overflow");
        }
    } else {
        if (a < b) fail(span, "integer overflow");
    }
    return static_cast<T>(a - b);
}
template <typename T>
T checked_mul(T a, T b, Span span) {
    if (a == 0 || b == 0) return T(0);
    if constexpr (sizeof(T) < 8) {
        int64_t wide = static_cast<int64_t>(a) *
                       static_cast<int64_t>(b);
        if (wide < static_cast<int64_t>(
                       std::numeric_limits<T>::min()) ||
            wide > static_cast<int64_t>(
                       std::numeric_limits<T>::max())) {
            fail(span, "integer overflow");
        }
        return static_cast<T>(wide);
    } else if constexpr (std::is_signed_v<T>) {
        constexpr T max = std::numeric_limits<T>::max();
        constexpr T min = std::numeric_limits<T>::min();
        bool overflow;
        if (a > 0) {
            overflow = b > 0 ? a > max / b : b < min / a;
        } else {
            overflow = b > 0 ? a < min / b : a != 0 && b < max / a;
        }
        if (overflow) fail(span, "integer overflow");
        return static_cast<T>(a * b);
    } else {
        if (a > std::numeric_limits<T>::max() / b) {
            fail(span, "integer overflow");
        }
        return static_cast<T>(a * b);
    }
}

template <typename T>
T checked_div(T a, T b, Span span) {
    if (b == 0) fail(span, "division by zero");
    if constexpr (std::is_signed_v<T>) {
        if (a == std::numeric_limits<T>::min() && b == T(-1)) {
            fail(span, "integer overflow");
        }
    }
    return static_cast<T>(a / b);
}

template <typename T>
T checked_mod(T a, T b, Span span) {
    if (b == 0) fail(span, "modulo by zero");
    if constexpr (std::is_signed_v<T>) {
        if (a == std::numeric_limits<T>::min() && b == T(-1)) {
            return T(0);
        }
    }
    return static_cast<T>(a % b);
}

template <typename T>
T checked_floor_div(T a, T b, Span span) {
    T quotient = checked_div(a, b, span);
    if constexpr (std::is_signed_v<T>) {
        T remainder = static_cast<T>(a % b);
        if (remainder != 0 && ((remainder < 0) != (b < 0))) {
            quotient = static_cast<T>(quotient - 1);
        }
    }
    return quotient;
}

template <typename T>
T checked_pow(T base, T exponent, Span span) {
    if constexpr (std::is_signed_v<T>) {
        if (exponent < 0) {
            fail(span,
                 "negative exponent for integer power; use float "
                 "power for fractional results");
        }
    }
    T result = T(1);
    T factor = base;
    uint64_t power = static_cast<uint64_t>(exponent);
    while (power > 0) {
        if (power & 1) result = checked_mul(result, factor, span);
        power >>= 1;
        if (power > 0) factor = checked_mul(factor, factor, span);
    }
    return result;
}

template <typename T>
T checked_neg(T value, Span span) {
    if constexpr (std::is_signed_v<T>) {
        if (value == std::numeric_limits<T>::min()) {
            fail(span, "integer overflow");
        }
    }
    return static_cast<T>(-value);
}

template <typename T>
T checked_shift_left(T value, T count, Span span) {
    constexpr int width = static_cast<int>(sizeof(T) * 8);
    if (count < 0 || count >= width) {
        fail(span, "shift count out of range");
    }
    using Unsigned = std::make_unsigned_t<T>;
    Unsigned bits = static_cast<Unsigned>(
        static_cast<Unsigned>(value) << count);
    return static_cast<T>(bits);
}

template <typename T>
T checked_shift_right(T value, T count, Span span) {
    constexpr int width = static_cast<int>(sizeof(T) * 8);
    if (count < 0 || count >= width) {
        fail(span, "shift count out of range");
    }
    if constexpr (std::is_signed_v<T>) {
        return static_cast<T>(value >> count);
    } else {
        return static_cast<T>(value >> count);
    }
}

inline double checked_float_div(double a, double b, Span span) {
    if (b == 0.0) fail(span, "division by zero");
    return a / b;
}
inline float checked_float_div(float a, float b, Span span) {
    if (b == 0.0f) fail(span, "division by zero");
    return a / b;
}
inline double checked_float_floor_div(double a, double b, Span span) {
    return std::floor(checked_float_div(a, b, span));
}
inline float checked_float_floor_div(float a, float b, Span span) {
    return std::floor(checked_float_div(a, b, span));
}

// Explicit numeric conversions: out-of-range is a runtime error.
template <typename Target, typename Source>
Target convert_number(Source value, Span span) {
    if constexpr (std::is_same_v<Target, char32_t>) {
        int64_t cp = static_cast<int64_t>(value);
        if (cp < 0 || !is_scalar(static_cast<char32_t>(cp))) {
            fail(span, "char codepoint must be a Unicode scalar value");
        }
        return static_cast<char32_t>(cp);
    } else if constexpr (std::is_same_v<Source, char32_t>) {
        return static_cast<Target>(static_cast<uint32_t>(value));
    } else if constexpr (std::is_floating_point_v<Target>) {
        return static_cast<Target>(value);
    } else if constexpr (std::is_floating_point_v<Source>) {
        // Truncates toward zero; NaN and infinities are out of
        // range. A negative fraction greater than -1 converts to
        // zero for unsigned targets.
        double number = static_cast<double>(value);
        constexpr double lo =
            std::is_same_v<Target, int32_t>    ? -2147483648.0
            : std::is_unsigned_v<Target>       ? 0.0
                                               : -9223372036854775808.0;
        constexpr double hi_exclusive =
            std::is_same_v<Target, int32_t>    ? 2147483648.0
            : std::is_same_v<Target, uint32_t> ? 4294967296.0
            : std::is_same_v<Target, uint64_t>
                ? 18446744073709551616.0
                : 9223372036854775808.0;
        if (std::isnan(number) || std::isinf(number) ||
            number < lo || number >= hi_exclusive) {
            if (std::is_unsigned_v<Target> && number > -1.0 &&
                number < 0.0) {
                return Target(0);
            }
            fail(span, std::string("value is out of ") +
                           (std::is_same_v<Target, int64_t>  ? "int"
                            : std::is_same_v<Target, int32_t> ? "i32"
                            : std::is_same_v<Target, uint32_t>
                                ? "u32"
                                : "u64") +
                           " range");
        }
        return static_cast<Target>(number);
    } else {
        bool out_of_range;
        if constexpr (std::is_signed_v<Source> &&
                      std::is_unsigned_v<Target>) {
            out_of_range =
                value < 0 ||
                static_cast<uint64_t>(value) >
                    static_cast<uint64_t>(
                        std::numeric_limits<Target>::max());
        } else if constexpr (std::is_unsigned_v<Source> &&
                             std::is_signed_v<Target>) {
            out_of_range =
                static_cast<uint64_t>(value) >
                static_cast<uint64_t>(
                    std::numeric_limits<Target>::max());
        } else if constexpr (sizeof(Source) > sizeof(Target)) {
            out_of_range =
                value < static_cast<Source>(
                            std::numeric_limits<Target>::min()) ||
                value > static_cast<Source>(
                            std::numeric_limits<Target>::max());
        } else {
            out_of_range = false;
        }
        if (out_of_range) {
            fail(span, std::string("value is out of ") +
                           (std::is_same_v<Target, int64_t>  ? "int"
                            : std::is_same_v<Target, int32_t> ? "i32"
                            : std::is_same_v<Target, uint32_t>
                                ? "u32"
                                : "u64") +
                           " range");
        }
        return static_cast<Target>(value);
    }
}

template <typename T>
T builtin_abs(T value, Span span) {
    if constexpr (std::is_floating_point_v<T>) {
        return std::fabs(value);
    } else if constexpr (std::is_signed_v<T>) {
        if (value == std::numeric_limits<T>::min()) {
            fail(span, "integer overflow");
        }
        return value < 0 ? static_cast<T>(-value) : value;
    } else {
        return value;
    }
}

template <typename T>
T builtin_min(T a, T b) {
    return b < a ? b : a;
}
template <typename T>
T builtin_max(T a, T b) {
    return a < b ? b : a;
}

inline double builtin_sqrt(double value, Span span) {
    if (value < 0.0) fail(span, "sqrt of a negative float");
    return std::sqrt(value);
}
inline float builtin_sqrt(float value, Span span) {
    if (value < 0.0f) fail(span, "sqrt of a negative float");
    return std::sqrt(value);
}

// ----------------------------------------------------------------
// Ranges
// ----------------------------------------------------------------

struct Range {
    int64_t start = 0;
    int64_t end = 0;
    bool inclusive = false;
    bool operator==(const Range& other) const {
        return start == other.start && end == other.end &&
               inclusive == other.inclusive;
    }
    bool contains(int64_t value) const {
        if (value < start) return false;
        return inclusive ? value <= end : value < end;
    }
    int64_t length() const {
        if (inclusive ? end < start : end <= start) return 0;
        uint64_t span = static_cast<uint64_t>(end) -
                        static_cast<uint64_t>(start) +
                        (inclusive ? 1 : 0);
        if (span > static_cast<uint64_t>(
                       std::numeric_limits<int64_t>::max())) {
            return std::numeric_limits<int64_t>::max();
        }
        return static_cast<int64_t>(span);
    }
};

// ----------------------------------------------------------------
// Arrays: shared references with copy-on-write growth. Element
// assignment writes through the shared array; push, pop, insert,
// remove, sort and reverse write back to the receiver variable,
// cloning first when another alias still observes the old array.
// ----------------------------------------------------------------

template <typename T>
struct Array {
    std::shared_ptr<std::vector<T>> items =
        std::make_shared<std::vector<T>>();
    Array() = default;
    Array(std::initializer_list<T> values)
        : items(std::make_shared<std::vector<T>>(values)) {}
    explicit Array(std::vector<T> values)
        : items(std::make_shared<std::vector<T>>(std::move(values))) {}
    int64_t size() const {
        return static_cast<int64_t>(items->size());
    }
    bool empty() const { return items->empty(); }
    T& operator[](size_t index) const { return (*items)[index]; }
    typename std::vector<T>::iterator begin() const {
        return items->begin();
    }
    typename std::vector<T>::iterator end() const {
        return items->end();
    }
};

template <typename T>
T& array_index(const Array<T>& array, int64_t index, Span span) {
    if (index < 0 || index >= array.size()) {
        fail(span, "array index " + std::to_string(index) +
                       " is out of bounds for length " +
                       std::to_string(array.size()));
    }
    return (*array.items)[static_cast<size_t>(index)];
}

template <typename T>
Array<T> array_slice(const Array<T>& array, int64_t lo, int64_t hi,
                     Span span) {
    int64_t length = array.size();
    if (lo < 0 || hi < lo || hi > length) {
        fail(span, "slice bounds " + std::to_string(lo) + ".." +
                       std::to_string(hi) +
                       " are out of range for length " +
                       std::to_string(length));
    }
    return Array<T>(std::vector<T>(
        array.items->begin() + static_cast<size_t>(lo),
        array.items->begin() + static_cast<size_t>(hi)));
}

template <typename T>
void array_detach(Array<T>& array) {
    if (array.items.use_count() > 1) {
        array.items =
            std::make_shared<std::vector<T>>(*array.items);
    }
}

template <typename T>
void array_push(Array<T>& array, T value) {
    array_detach(array);
    array.items->push_back(std::move(value));
}

template <typename T>
std::optional<T> array_pop(Array<T>& array) {
    if (array.items->empty()) return std::nullopt;
    array_detach(array);
    T value = std::move(array.items->back());
    array.items->pop_back();
    return value;
}

template <typename T>
void array_insert(Array<T>& array, int64_t index, T value,
                  Span span) {
    if (index < 0 || index > array.size()) {
        fail(span, "insert index out of bounds");
    }
    array_detach(array);
    array.items->insert(array.items->begin() +
                            static_cast<size_t>(index),
                        std::move(value));
}

template <typename T>
std::optional<T> array_remove(Array<T>& array, int64_t index) {
    if (index < 0 || index >= array.size()) return std::nullopt;
    array_detach(array);
    auto at = array.items->begin() + static_cast<size_t>(index);
    T value = std::move(*at);
    array.items->erase(at);
    return value;
}

template <typename T>
Array<T> array_sort(Array<T>& array) {
    array_detach(array);
    std::stable_sort(array.items->begin(), array.items->end());
    return array;
}

template <typename T>
Array<T> array_sort_by(
    Array<T>& array,
    const std::function<int64_t(T, T)>& compare, Span) {
    // The comparator may capture and mutate the receiver, so the
    // sorted copy is always detached first, as in the VM.
    array.items = std::make_shared<std::vector<T>>(*array.items);
    std::stable_sort(array.items->begin(), array.items->end(),
                     [&compare](const T& a, const T& b) {
                         return compare(a, b) < 0;
                     });
    return array;
}

template <typename T>
Array<T> array_reverse(Array<T>& array) {
    array_detach(array);
    std::reverse(array.items->begin(), array.items->end());
    return array;
}

inline std::string array_join(const Array<std::string>& array,
                              const std::string& separator) {
    std::string out;
    bool first = true;
    for (const std::string& part : *array.items) {
        if (!first) out.append(separator);
        first = false;
        out.append(part);
    }
    return out;
}

inline Array<std::string> string_split(const std::string& text,
                                             const std::string& sep) {
    Array<std::string> parts;
    if (sep.empty()) {
        size_t at = 0;
        while (at < text.size()) {
            char32_t cp = 0;
            size_t step = utf8_decode(text, at, cp);
            if (step == 0) step = 1;
            parts.items->push_back(text.substr(at, step));
            at += step;
        }
        return parts;
    }
    size_t at = 0;
    for (;;) {
        size_t found = text.find(sep, at);
        if (found == std::string::npos) {
            parts.items->push_back(text.substr(at));
            return parts;
        }
        parts.items->push_back(text.substr(at, found - at));
        at = found + sep.size();
    }
}

// ----------------------------------------------------------------
// Maps and sets: shared mutable insertion-ordered collections.
// Inserting an existing key replaces the value in place; removing
// and reinserting moves the key to the end.
// ----------------------------------------------------------------

inline size_t hash_combine(size_t seed, size_t value) {
    return seed ^ (value + 0x9e3779b97f4a7c15ull + (seed << 6) +
                   (seed >> 2));
}

template <typename T>
size_t hash_scalar(const T& value) {
    return std::hash<T>{}(value);
}
inline size_t hash_scalar(char32_t value) {
    return std::hash<uint32_t>{}(static_cast<uint32_t>(value));
}
inline size_t hash_scalar(const Range& value) {
    size_t seed = hash_scalar(value.start);
    seed = hash_combine(seed, hash_scalar(value.end));
    return hash_combine(seed, value.inclusive ? 1 : 0);
}

struct DefaultHash {
    template <typename T>
    size_t operator()(const T& value) const {
        return hash_scalar(value);
    }
};
struct DefaultEq {
    template <typename T>
    bool operator()(const T& a, const T& b) const {
        return a == b;
    }
};

template <typename K, typename V, typename Hash = DefaultHash,
          typename Eq = DefaultEq>
struct Map {
    struct Impl {
        std::vector<std::pair<K, V>> entries;
        std::unordered_map<K, size_t, Hash, Eq> index;
    };
    std::shared_ptr<Impl> impl = std::make_shared<Impl>();
    Map() = default;
    int64_t size() const {
        return static_cast<int64_t>(impl->entries.size());
    }
    bool empty() const { return impl->entries.empty(); }
    bool contains(const K& key) const {
        return impl->index.find(key) != impl->index.end();
    }
    std::optional<V> get(const K& key) const {
        auto found = impl->index.find(key);
        if (found == impl->index.end()) return std::nullopt;
        return impl->entries[found->second].second;
    }
    V index_or_fail(const K& key, Span span) const {
        auto found = impl->index.find(key);
        if (found == impl->index.end()) {
            fail(span, "map key is not present");
        }
        return impl->entries[found->second].second;
    }
    std::optional<V> insert(K key, V value) {
        auto found = impl->index.find(key);
        if (found != impl->index.end()) {
            V previous = impl->entries[found->second].second;
            impl->entries[found->second].second = std::move(value);
            return previous;
        }
        impl->index.emplace(key, impl->entries.size());
        impl->entries.emplace_back(std::move(key), std::move(value));
        return std::nullopt;
    }
    std::optional<V> remove(const K& key) {
        auto found = impl->index.find(key);
        if (found == impl->index.end()) return std::nullopt;
        size_t at = found->second;
        V previous = impl->entries[at].second;
        impl->entries.erase(impl->entries.begin() +
                            static_cast<std::ptrdiff_t>(at));
        impl->index.erase(found);
        for (size_t i = at; i < impl->entries.size(); i++) {
            impl->index[impl->entries[i].first] = i;
        }
        return previous;
    }
    void clear() {
        impl->entries.clear();
        impl->index.clear();
    }
    Array<K> keys() const {
        Array<K> out;
        out.items->reserve(impl->entries.size());
        for (const auto& entry : impl->entries) {
            out.items->push_back(entry.first);
        }
        return out;
    }
    Array<V> values() const {
        Array<V> out;
        out.items->reserve(impl->entries.size());
        for (const auto& entry : impl->entries) {
            out.items->push_back(entry.second);
        }
        return out;
    }
    Array<std::tuple<K, V>> entries() const {
        Array<std::tuple<K, V>> out;
        out.items->reserve(impl->entries.size());
        for (const auto& entry : impl->entries) {
            out.items->emplace_back(entry.first, entry.second);
        }
        return out;
    }
};

template <typename T, typename Hash = DefaultHash,
          typename Eq = DefaultEq>
struct Set {
    struct Impl {
        std::vector<T> entries;
        std::unordered_map<T, size_t, Hash, Eq> index;
    };
    std::shared_ptr<Impl> impl = std::make_shared<Impl>();
    Set() = default;
    int64_t size() const {
        return static_cast<int64_t>(impl->entries.size());
    }
    bool empty() const { return impl->entries.empty(); }
    bool contains(const T& value) const {
        return impl->index.find(value) != impl->index.end();
    }
    bool add(T value) {
        if (contains(value)) return false;
        impl->index.emplace(value, impl->entries.size());
        impl->entries.push_back(std::move(value));
        return true;
    }
    bool remove(const T& value) {
        auto found = impl->index.find(value);
        if (found == impl->index.end()) return false;
        size_t at = found->second;
        impl->entries.erase(impl->entries.begin() +
                            static_cast<std::ptrdiff_t>(at));
        impl->index.erase(found);
        for (size_t i = at; i < impl->entries.size(); i++) {
            impl->index[impl->entries[i]] = i;
        }
        return true;
    }
    void clear() {
        impl->entries.clear();
        impl->index.clear();
    }
    Array<T> elements() const {
        return Array<T>(impl->entries);
    }
};

// ----------------------------------------------------------------
// Strict whole-string parsing for string parse methods. Surrounding
// spaces, trailing characters and overflow are errors.
// ----------------------------------------------------------------

template <typename T>
struct Parsed {
    bool ok = false;
    T value{};
    const char* error = "";
};

template <typename T>
Parsed<T> parse_int(const std::string& text) {
    Parsed<T> out;
    out.error = "invalid int";
    if (text.empty()) return out;
    size_t at = 0;
    bool negative = false;
    if (text[at] == '+' || text[at] == '-') {
        negative = text[at] == '-';
        at++;
    }
    if (at >= text.size()) return out;
    uint64_t magnitude = 0;
    for (; at < text.size(); at++) {
        char digit = text[at];
        if (digit < '0' || digit > '9') return out;
        uint64_t next = magnitude * 10 +
                        static_cast<uint64_t>(digit - '0');
        if (next < magnitude ||
            (magnitude > 0 && next / 10 != magnitude)) {
            return out;
        }
        magnitude = next;
    }
    if constexpr (std::is_unsigned_v<T>) {
        if (negative && magnitude != 0) return out;
        if (magnitude >
            static_cast<uint64_t>(std::numeric_limits<T>::max())) {
            return out;
        }
        out.value = static_cast<T>(magnitude);
    } else {
        uint64_t limit =
            static_cast<uint64_t>(std::numeric_limits<T>::max()) +
            (negative ? 1 : 0);
        if (magnitude > limit) return out;
        out.value = negative
                        ? (magnitude == limit &&
                                   limit ==
                                       static_cast<uint64_t>(
                                           std::numeric_limits<T>::max()) +
                                           1
                               ? std::numeric_limits<T>::min()
                               : -static_cast<T>(magnitude))
                        : static_cast<T>(magnitude);
    }
    out.ok = true;
    return out;
}

template <typename T>
Parsed<T> parse_float(const std::string& text) {
    Parsed<T> out;
    out.error = "invalid float";
    if (text.empty()) return out;
    // strtod accepts hexadecimal floats and inf/nan spellings the
    // language rejects; validate the decimal grammar first.
    size_t at = 0;
    if (text[at] == '+' || text[at] == '-') at++;
    size_t digits = 0;
    while (at < text.size() && text[at] >= '0' && text[at] <= '9') {
        at++;
        digits++;
    }
    if (at < text.size() && text[at] == '.') {
        at++;
        while (at < text.size() && text[at] >= '0' &&
               text[at] <= '9') {
            at++;
            digits++;
        }
    }
    if (digits == 0) return out;
    if (at < text.size() && (text[at] == 'e' || text[at] == 'E')) {
        at++;
        if (at < text.size() && (text[at] == '+' || text[at] == '-')) {
            at++;
        }
        size_t exponent_digits = 0;
        while (at < text.size() && text[at] >= '0' &&
               text[at] <= '9') {
            at++;
            exponent_digits++;
        }
        if (exponent_digits == 0) return out;
    }
    if (at != text.size()) return out;
    double number = std::strtod(text.c_str(), nullptr);
    if (!std::isfinite(number)) return out;
    T value = static_cast<T>(number);
    if (!std::isfinite(static_cast<double>(value))) return out;
    out.ok = true;
    out.value = value;
    return out;
}

// ----------------------------------------------------------------
// Assertions. Structural equality and display are generated per
// operand type; this buffer mirrors the VM display truncation.
// ----------------------------------------------------------------

struct Display {
    std::string buffer;
    bool truncated = false;
    void append(const std::string& text) {
        constexpr size_t limit = 188;
        if (truncated) return;
        if (buffer.size() + text.size() > limit) {
            buffer.append(text, 0, limit - buffer.size());
            buffer.append("...");
            truncated = true;
            return;
        }
        buffer.append(text);
    }
    void quoted(const std::string& text) {
        append("\"");
        for (unsigned char c : text) {
            if (c == '"' || c == '\\') {
                append(std::string("\\") + static_cast<char>(c));
            } else if (c == '\n') {
                append("\\n");
            } else if (c == '\t') {
                append("\\t");
            } else if (c == '\r') {
                append("\\r");
            } else if (c < 0x20 || c == 0x7F) {
                char escaped[8];
                std::snprintf(escaped, sizeof escaped, "\\x%02x", c);
                append(escaped);
            } else {
                append(std::string(1, static_cast<char>(c)));
            }
            if (truncated) return;
        }
        append("\"");
    }
};

inline std::string assert_message_suffix(
    const std::optional<std::string>& message) {
    if (!message.has_value()) return "";
    std::string text = message->substr(0, 95);
    for (char& c : text) {
        if (c == '\n' || c == '\r' || c == '\0') c = ' ';
    }
    return ": " + text;
}

inline void assert_condition(bool condition, Span span,
                             const char* headline,
                             const std::optional<std::string>&
                                 message) {
    if (!condition) {
        fail(span, std::string(headline) +
                       assert_message_suffix(message));
    }
}

inline void assert_plain(bool condition, Span span,
                         const std::optional<std::string>& message) {
    if (!condition) {
        if (message.has_value()) {
            fail(span, message->substr(0, 511));
        }
        fail(span, "assertion failed");
    }
}

// ----------------------------------------------------------------
// Iterators: shared cursors. Aliasing an Iterator shares the
// position; a consumed iterator stays consumed. Adapters are lazy.
// ----------------------------------------------------------------

template <typename T>
struct GeneratorPromise;

template <typename T>
struct IterBase {
    virtual ~IterBase() = default;
    virtual std::optional<T> next(Span span) = 0;
};

template <typename T>
struct Iter {
    std::shared_ptr<IterBase<T>> impl;
    using promise_type = GeneratorPromise<T>;
    Iter() = default;
    explicit Iter(std::shared_ptr<IterBase<T>> base)
        : impl(std::move(base)) {}
    std::optional<T> next(Span span = Span{}) const {
        return impl->next(span);
    }
};

template <typename T, typename F>
Iter<T> make_iter(F fn) {
    struct Impl : IterBase<T> {
        F fn;
        explicit Impl(F f) : fn(std::move(f)) {}
        std::optional<T> next(Span) override { return fn(); }
    };
    return Iter<T>(std::make_shared<Impl>(std::move(fn)));
}

template <typename T>
Iter<T> array_iter(Array<T> array) {
    struct Impl : IterBase<T> {
        Array<T> array;
        int64_t index = 0;
        int64_t length;
        explicit Impl(Array<T> a)
            : array(std::move(a)), length(array.size()) {}
        std::optional<T> next(Span span) override {
            (void)span;
            if (index >= length) return std::nullopt;
            // Elements are read live by index; the length is the
            // snapshot taken when iteration started.
            if (index >= array.size()) return std::nullopt;
            return (*array.items)[static_cast<size_t>(index++)];
        }
    };
    return Iter<T>(std::make_shared<Impl>(std::move(array)));
}

inline Iter<char32_t> string_iter(std::string text) {
    struct Impl : IterBase<char32_t> {
        std::string text;
        size_t at = 0;
        explicit Impl(std::string t) : text(std::move(t)) {}
        std::optional<char32_t> next(Span span) override {
            (void)span;
            if (at >= text.size()) return std::nullopt;
            char32_t cp = 0;
            size_t step = utf8_decode(text, at, cp);
            at += step == 0 ? 1 : step;
            return cp;
        }
    };
    return Iter<char32_t>(std::make_shared<Impl>(std::move(text)));
}

inline Iter<int64_t> range_iter(Range range) {
    struct Impl : IterBase<int64_t> {
        Range range;
        int64_t current;
        bool done;
        explicit Impl(Range r)
            : range(r), current(r.start),
              done(r.inclusive ? r.start > r.end
                               : r.start >= r.end) {}
        std::optional<int64_t> next(Span span) override {
            (void)span;
            if (done) return std::nullopt;
            int64_t value = current;
            if (range.inclusive) {
                if (current == range.end) {
                    done = true;
                } else {
                    current++;
                }
            } else {
                current++;
                if (current >= range.end) done = true;
            }
            return value;
        }
    };
    return Iter<int64_t>(std::make_shared<Impl>(range));
}

template <typename K, typename V, typename Hash, typename Eq>
Iter<std::tuple<K, V>> map_iter(const Map<K, V, Hash, Eq>& map) {
    // Snapshot at adapter creation.
    return array_iter(map.entries());
}

template <typename T, typename Hash, typename Eq>
Iter<T> set_iter(const Set<T, Hash, Eq>& set) {
    return array_iter(set.elements());
}

template <typename U, typename T, typename F>
Iter<U> iter_map(Iter<T> source, F fn) {
    struct Impl : IterBase<U> {
        Iter<T> source;
        F fn;
        Impl(Iter<T> s, F f) : source(std::move(s)), fn(std::move(f)) {}
        std::optional<U> next(Span span) override {
            std::optional<T> value = source.next(span);
            if (!value.has_value()) return std::nullopt;
            return fn(std::move(*value));
        }
    };
    return Iter<U>(
        std::make_shared<Impl>(std::move(source), std::move(fn)));
}

template <typename T, typename F>
Iter<T> iter_filter(Iter<T> source, F fn) {
    struct Impl : IterBase<T> {
        Iter<T> source;
        F fn;
        Impl(Iter<T> s, F f) : source(std::move(s)), fn(std::move(f)) {}
        std::optional<T> next(Span span) override {
            for (;;) {
                std::optional<T> value = source.next(span);
                if (!value.has_value()) return std::nullopt;
                if (fn(*value)) return value;
            }
        }
    };
    return Iter<T>(
        std::make_shared<Impl>(std::move(source), std::move(fn)));
}

template <typename T>
Iter<T> iter_take(Iter<T> source, int64_t count) {
    struct Impl : IterBase<T> {
        Iter<T> source;
        int64_t remaining;
        Impl(Iter<T> s, int64_t n)
            : source(std::move(s)), remaining(n) {}
        std::optional<T> next(Span span) override {
            if (remaining <= 0) return std::nullopt;
            remaining--;
            return source.next(span);
        }
    };
    return Iter<T>(
        std::make_shared<Impl>(std::move(source), count));
}

template <typename T>
Iter<T> iter_skip(Iter<T> source, int64_t count) {
    struct Impl : IterBase<T> {
        Iter<T> source;
        int64_t remaining;
        Impl(Iter<T> s, int64_t n)
            : source(std::move(s)), remaining(n) {}
        std::optional<T> next(Span span) override {
            while (remaining > 0) {
                remaining--;
                if (!source.next(span).has_value()) {
                    return std::nullopt;
                }
            }
            return source.next(span);
        }
    };
    return Iter<T>(
        std::make_shared<Impl>(std::move(source), count));
}

template <typename Pair, typename T>
Iter<Pair> iter_enumerate(Iter<T> source) {
    struct Impl : IterBase<Pair> {
        Iter<T> source;
        int64_t index = 0;
        explicit Impl(Iter<T> s) : source(std::move(s)) {}
        std::optional<Pair> next(Span span) override {
            std::optional<T> value = source.next(span);
            if (!value.has_value()) return std::nullopt;
            Pair pair;
            pair.f_first = index++;
            pair.f_second = std::move(*value);
            return pair;
        }
    };
    return Iter<Pair>(
        std::make_shared<Impl>(std::move(source)));
}

template <typename Pair, typename A, typename B>
Iter<Pair> iter_zip(Iter<A> left, Iter<B> right) {
    struct Impl : IterBase<Pair> {
        Iter<A> left;
        Iter<B> right;
        Impl(Iter<A> a, Iter<B> b)
            : left(std::move(a)), right(std::move(b)) {}
        std::optional<Pair> next(Span span) override {
            std::optional<A> a = left.next(span);
            if (!a.has_value()) return std::nullopt;
            std::optional<B> b = right.next(span);
            if (!b.has_value()) return std::nullopt;
            Pair pair;
            pair.f_first = std::move(*a);
            pair.f_second = std::move(*b);
            return pair;
        }
    };
    return Iter<Pair>(std::make_shared<Impl>(std::move(left),
                                             std::move(right)));
}

template <typename T>
Array<T> iter_collect(Iter<T> source, Span span) {
    Array<T> out;
    for (;;) {
        std::optional<T> value = source.next(span);
        if (!value.has_value()) return out;
        out.items->push_back(std::move(*value));
    }
}

template <typename T>
int64_t iter_count(Iter<T> source, Span span) {
    int64_t count = 0;
    while (source.next(span).has_value()) count++;
    return count;
}

template <typename T>
T iter_sum(Iter<T> source, Span span) {
    T total = T(0);
    for (;;) {
        std::optional<T> value = source.next(span);
        if (!value.has_value()) return total;
        if constexpr (std::is_floating_point_v<T>) {
            total = static_cast<T>(total + *value);
        } else {
            total = checked_add(total, *value, span);
        }
    }
}

template <typename T, typename F>
bool iter_any(Iter<T> source, F fn, Span span) {
    for (;;) {
        std::optional<T> value = source.next(span);
        if (!value.has_value()) return false;
        if (fn(*value)) return true;
    }
}

template <typename T, typename F>
bool iter_all(Iter<T> source, F fn, Span span) {
    for (;;) {
        std::optional<T> value = source.next(span);
        if (!value.has_value()) return true;
        if (!fn(*value)) return false;
    }
}

template <typename T, typename F>
std::optional<T> iter_find(Iter<T> source, F fn, Span span) {
    for (;;) {
        std::optional<T> value = source.next(span);
        if (!value.has_value()) return std::nullopt;
        if (fn(*value)) return value;
    }
}

template <typename T, typename F>
void iter_for_each(Iter<T> source, F fn, Span span) {
    for (;;) {
        std::optional<T> value = source.next(span);
        if (!value.has_value()) return;
        fn(std::move(*value));
    }
}

template <typename T, typename Acc, typename F>
Acc iter_fold(Iter<T> source, Acc initial, F fn, Span span) {
    Acc acc = std::move(initial);
    for (;;) {
        std::optional<T> value = source.next(span);
        if (!value.has_value()) return acc;
        acc = fn(std::move(acc), std::move(*value));
    }
}

// Deep-copy context for values crossing thread and channel
// boundaries. Shared identity inside the copied graph is preserved
// through the memo; generated copy functions register each shared
// allocation before copying its contents, so cycles copy too.
struct DeepCopy {
    std::unordered_map<const void*, std::shared_ptr<void>> memo;
    template <typename T>
    std::shared_ptr<T> lookup(const std::shared_ptr<T>& source) {
        auto found = memo.find(source.get());
        if (found == memo.end()) return nullptr;
        return std::static_pointer_cast<T>(found->second);
    }
    template <typename T>
    void remember(const std::shared_ptr<T>& source,
                  const std::shared_ptr<T>& copy) {
        memo.emplace(source.get(),
                     std::static_pointer_cast<void>(copy));
    }
};

// ----------------------------------------------------------------
// JSON. Numbers are float, duplicate object keys take the last
// value at the first position, nesting is capped at 128 in both
// directions, and parse failures are Err values in the form
// "invalid JSON at byte N: <message>".
// ----------------------------------------------------------------

struct JsonEntry;

struct Json {
    enum class Kind { Null, Bool, Number, String, Array, Object };
    Kind kind = Kind::Null;
    bool boolean = false;
    double number = 0.0;
    std::string text;
    std::vector<Json> items;
    std::vector<JsonEntry> entries;
    // Defined after JsonEntry: the vector<JsonEntry> member
    // needs a complete element type in the special members.
    Json();
    ~Json();
    Json(const Json& other);
    Json(Json&& other) noexcept;
    Json& operator=(const Json& other);
    Json& operator=(Json&& other) noexcept;
    static Json make_bool(bool value);
    static Json make_number(double value);
    static Json make_string(std::string value);
    static Json make_array(std::vector<Json> values);
    static Json make_object(std::vector<JsonEntry> values);
    const Json* find(const std::string& key) const;
    void put(std::string key, Json value);
};

// A named struct rather than std::pair: pair<string, Json> is
// instantiated while Json is still incomplete, which some
// standard libraries reject.
struct JsonEntry {
    std::string first;
    Json second;
};

inline Json Json::make_bool(bool value) {
    Json json;
    json.kind = Kind::Bool;
    json.boolean = value;
    return json;
}
inline Json Json::make_number(double value) {
    Json json;
    json.kind = Kind::Number;
    json.number = value;
    return json;
}
inline Json Json::make_string(std::string value) {
    Json json;
    json.kind = Kind::String;
    json.text = std::move(value);
    return json;
}
inline Json Json::make_array(std::vector<Json> values) {
    Json json;
    json.kind = Kind::Array;
    json.items = std::move(values);
    return json;
}
inline Json Json::make_object(std::vector<JsonEntry> values) {
    Json json;
    json.kind = Kind::Object;
    json.entries = std::move(values);
    return json;
}

inline Json::Json() = default;
inline Json::~Json() = default;
inline Json::Json(const Json& other) = default;
inline Json::Json(Json&& other) noexcept = default;
inline Json& Json::operator=(const Json& other) = default;
inline Json& Json::operator=(Json&& other) noexcept = default;

inline const Json* Json::find(const std::string& key) const {
    if (kind != Kind::Object) return nullptr;
    for (const auto& entry : entries) {
        if (entry.first == key) return &entry.second;
    }
    return nullptr;
}

inline void Json::put(std::string key, Json value) {
    for (auto& entry : entries) {
        if (entry.first == key) {
            entry.second = std::move(value);
            return;
        }
    }
    entries.push_back(JsonEntry{std::move(key), std::move(value)});
}

struct JsonOutcome {
    bool ok = false;
    Json value;
    std::string error;
};

namespace detail {

struct JsonParser {
    const std::string& text;
    size_t at = 0;
    size_t error_offset = 0;
    std::string error_message;
    explicit JsonParser(const std::string& input) : text(input) {}

    bool fail(size_t offset, const char* message) {
        error_offset = offset;
        error_message = message;
        return false;
    }
    void skip_space() {
        while (at < text.size() &&
               (text[at] == ' ' || text[at] == '\t' ||
                text[at] == '\n' || text[at] == '\r')) {
            at++;
        }
    }
    bool parse_value(Json& out, int depth, bool root) {
        skip_space();
        if (at >= text.size()) {
            return fail(at, "unexpected end of data");
        }
        char c = text[at];
        if (c == '{') return parse_object(out, depth);
        if (c == '[') return parse_array(out, depth);
        if (c == '"') {
            std::string value;
            if (!parse_string(value)) return false;
            out = Json::make_string(std::move(value));
            return true;
        }
        if (c == 't') return parse_literal("true", Json::make_bool(true), out);
        if (c == 'f') {
            return parse_literal("false", Json::make_bool(false), out);
        }
        if (c == 'n') return parse_literal("null", Json{}, out);
        if (c == '-' || (c >= '0' && c <= '9')) {
            return parse_number(out);
        }
        return fail(at, root ? "unexpected character, expected a "
                               "valid root value"
                             : "unexpected character, expected a "
                               "valid JSON value");
    }
    bool parse_literal(const char* word, Json value, Json& out) {
        size_t start = at;
        size_t length = std::strlen(word);
        if (text.compare(at, length, word) != 0) {
            if (at + length > text.size() &&
                text.compare(at, text.size() - at, word,
                             text.size() - at) == 0) {
                return fail(text.size(), "unexpected end of data");
            }
            return fail(start, "unexpected character, expected a "
                               "valid JSON value");
        }
        at += length;
        out = std::move(value);
        return true;
    }
    bool parse_number(Json& out) {
        size_t start = at;
        if (text[at] == '-') at++;
        if (at >= text.size()) {
            return fail(at, "unexpected end of data");
        }
        if (text[at] < '0' || text[at] > '9') {
            return fail(at, "unexpected character in number");
        }
        if (text[at] == '0') {
            at++;
            if (at < text.size() && text[at] >= '0' &&
                text[at] <= '9') {
                return fail(start,
                            "number with leading zero is not allowed");
            }
        } else {
            while (at < text.size() && text[at] >= '0' &&
                   text[at] <= '9') {
                at++;
            }
        }
        if (at < text.size() && text[at] == '.') {
            at++;
            if (at >= text.size()) {
                return fail(at, "unexpected end of data");
            }
            if (text[at] < '0' || text[at] > '9') {
                return fail(at, "unexpected character in number");
            }
            while (at < text.size() && text[at] >= '0' &&
                   text[at] <= '9') {
                at++;
            }
        }
        if (at < text.size() && (text[at] == 'e' || text[at] == 'E')) {
            at++;
            if (at < text.size() &&
                (text[at] == '+' || text[at] == '-')) {
                at++;
            }
            if (at >= text.size()) {
                return fail(at, "unexpected end of data");
            }
            if (text[at] < '0' || text[at] > '9') {
                return fail(at, "unexpected character in number");
            }
            while (at < text.size() && text[at] >= '0' &&
                   text[at] <= '9') {
                at++;
            }
        }
        double number =
            std::strtod(text.substr(start, at - start).c_str(), nullptr);
        if (!std::isfinite(number)) {
            return fail(start, "number is out of float range");
        }
        out = Json::make_number(number);
        return true;
    }
    bool parse_hex4(uint32_t& value) {
        if (at + 4 > text.size()) {
            return fail(text.size(), "unexpected end of data");
        }
        value = 0;
        for (int i = 0; i < 4; i++) {
            char c = text[at++];
            value <<= 4;
            if (c >= '0' && c <= '9') {
                value |= static_cast<uint32_t>(c - '0');
            } else if (c >= 'a' && c <= 'f') {
                value |= static_cast<uint32_t>(c - 'a' + 10);
            } else if (c >= 'A' && c <= 'F') {
                value |= static_cast<uint32_t>(c - 'A' + 10);
            } else {
                return fail(at - 1,
                            "invalid escaped character in string");
            }
        }
        return true;
    }
    bool parse_string(std::string& out) {
        at++; // opening quote
        for (;;) {
            if (at >= text.size()) {
                return fail(at, "unexpected end of data");
            }
            unsigned char c =
                static_cast<unsigned char>(text[at]);
            if (c == '"') {
                at++;
                return true;
            }
            if (c < 0x20) {
                return fail(at, "unexpected control character in "
                                "string");
            }
            if (c != '\\') {
                out.push_back(text[at]);
                at++;
                continue;
            }
            at++;
            if (at >= text.size()) {
                return fail(at, "unexpected end of data");
            }
            char escape = text[at++];
            switch (escape) {
            case '"': out.push_back('"'); break;
            case '\\': out.push_back('\\'); break;
            case '/': out.push_back('/'); break;
            case 'b': out.push_back('\b'); break;
            case 'f': out.push_back('\f'); break;
            case 'n': out.push_back('\n'); break;
            case 'r': out.push_back('\r'); break;
            case 't': out.push_back('\t'); break;
            case 'u': {
                uint32_t cp = 0;
                if (!parse_hex4(cp)) return false;
                if (cp >= 0xD800 && cp <= 0xDBFF) {
                    if (at + 1 >= text.size() || text[at] != '\\' ||
                        text[at + 1] != 'u') {
                        return fail(at,
                                    "no low surrogate in string");
                    }
                    at += 2;
                    uint32_t low = 0;
                    if (!parse_hex4(low)) return false;
                    if (low < 0xDC00 || low > 0xDFFF) {
                        return fail(at,
                                    "no low surrogate in string");
                    }
                    cp = 0x10000 + ((cp - 0xD800) << 10) +
                         (low - 0xDC00);
                } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                    return fail(at, "no high surrogate in string");
                }
                utf8_encode(out, static_cast<char32_t>(cp));
                break;
            }
            default:
                return fail(at - 1,
                            "invalid escaped character in string");
            }
        }
    }
    bool parse_array(Json& out, int depth) {
        if (depth >= 128) {
            return fail(at, "JSON nesting is deeper than 128");
        }
        at++; // [
        std::vector<Json> items;
        skip_space();
        if (at < text.size() && text[at] == ']') {
            at++;
            out = Json::make_array(std::move(items));
            return true;
        }
        for (;;) {
            Json item;
            if (!parse_value(item, depth + 1, false)) return false;
            items.push_back(std::move(item));
            skip_space();
            if (at >= text.size()) {
                return fail(at, "unexpected end of data");
            }
            if (text[at] == ']') {
                at++;
                out = Json::make_array(std::move(items));
                return true;
            }
            if (text[at] != ',') {
                return fail(at, "unexpected character, expected a "
                                "comma or a closing bracket");
            }
            size_t comma = at;
            at++;
            skip_space();
            if (at < text.size() && text[at] == ']') {
                return fail(comma, "trailing comma is not allowed");
            }
        }
    }
    bool parse_object(Json& out, int depth) {
        if (depth >= 128) {
            return fail(at, "JSON nesting is deeper than 128");
        }
        at++; // {
        Json object;
        object.kind = Json::Kind::Object;
        skip_space();
        if (at < text.size() && text[at] == '}') {
            at++;
            out = std::move(object);
            return true;
        }
        for (;;) {
            skip_space();
            if (at >= text.size()) {
                return fail(at, "unexpected end of data");
            }
            if (text[at] != '"') {
                return fail(at, "unexpected character, expected a "
                                "string for object key");
            }
            std::string key;
            if (!parse_string(key)) return false;
            skip_space();
            if (at >= text.size()) {
                return fail(at, "unexpected end of data");
            }
            if (text[at] != ':') {
                return fail(at, "unexpected character, expected a "
                                "colon after object key");
            }
            at++;
            Json value;
            if (!parse_value(value, depth + 1, false)) return false;
            object.put(std::move(key), std::move(value));
            skip_space();
            if (at >= text.size()) {
                return fail(at, "unexpected end of data");
            }
            if (text[at] == '}') {
                at++;
                out = std::move(object);
                return true;
            }
            if (text[at] != ',') {
                return fail(at, "unexpected character, expected a "
                                "comma or a closing brace");
            }
            size_t comma = at;
            at++;
            skip_space();
            if (at < text.size() && text[at] == '}') {
                return fail(comma, "trailing comma is not allowed");
            }
        }
    }
};

inline void json_write_string(std::string& out,
                              const std::string& text) {
    out.push_back('"');
    for (unsigned char c : text) {
        switch (c) {
        case '"': out.append("\\\""); break;
        case '\\': out.append("\\\\"); break;
        case '\b': out.append("\\b"); break;
        case '\f': out.append("\\f"); break;
        case '\n': out.append("\\n"); break;
        case '\r': out.append("\\r"); break;
        case '\t': out.append("\\t"); break;
        default:
            if (c < 0x20) {
                char escaped[8];
                std::snprintf(escaped, sizeof escaped, "\\u%04x", c);
                out.append(escaped);
            } else {
                out.push_back(static_cast<char>(c));
            }
            break;
        }
    }
    out.push_back('"');
}

inline bool json_write(std::string& out, const Json& value,
                       int depth, Span span) {
    switch (value.kind) {
    case Json::Kind::Null:
        out.append("null");
        return true;
    case Json::Kind::Bool:
        out.append(value.boolean ? "true" : "false");
        return true;
    case Json::Kind::Number: {
        if (!std::isfinite(value.number)) {
            fail(span, "cannot stringify a non-finite JSON number");
        }
        char buffer[64];
        if (value.number == std::floor(value.number) &&
            std::fabs(value.number) <= 9007199254740992.0) {
            std::snprintf(buffer, sizeof buffer, "%.0f",
                          value.number);
        } else {
            std::snprintf(buffer, sizeof buffer, "%.15g",
                          value.number);
        }
        out.append(buffer);
        return true;
    }
    case Json::Kind::String:
        json_write_string(out, value.text);
        return true;
    case Json::Kind::Array: {
        if (depth >= 128) {
            fail(span, "JSON value is nested deeper than 128 (or "
                       "cyclic) and cannot be stringified");
        }
        out.push_back('[');
        bool first = true;
        for (const Json& item : value.items) {
            if (!first) out.push_back(',');
            first = false;
            json_write(out, item, depth + 1, span);
        }
        out.push_back(']');
        return true;
    }
    case Json::Kind::Object: {
        if (depth >= 128) {
            fail(span, "JSON value is nested deeper than 128 (or "
                       "cyclic) and cannot be stringified");
        }
        out.push_back('{');
        bool first = true;
        for (const auto& entry : value.entries) {
            if (!first) out.push_back(',');
            first = false;
            json_write_string(out, entry.first);
            out.push_back(':');
            json_write(out, entry.second, depth + 1, span);
        }
        out.push_back('}');
        return true;
    }
    }
    return true;
}

} // namespace detail

inline JsonOutcome json_parse(const std::string& text) {
    JsonOutcome outcome;
    // Invalid UTF-8 names its byte offset. Freya strings are
    // valid UTF-8 by construction; this is defense in depth.
    size_t at = 0;
    while (at < text.size()) {
        char32_t cp = 0;
        size_t step = utf8_decode(text, at, cp);
        if (step == 0) {
            outcome.error =
                "invalid JSON at byte " + std::to_string(at) +
                ": invalid UTF-8 encoding in JSON input";
            return outcome;
        }
        at += step;
    }
    bool empty = true;
    for (char c : text) {
        if (c != ' ' && c != '\t' && c != '\n' && c != '\r') {
            empty = false;
            break;
        }
    }
    if (empty) {
        outcome.error = "invalid JSON at byte " +
                        std::to_string(text.size()) +
                        ": unexpected end of JSON input";
        return outcome;
    }
    detail::JsonParser parser(text);
    Json value;
    if (!parser.parse_value(value, 0, true)) {
        outcome.error = "invalid JSON at byte " +
                        std::to_string(parser.error_offset) + ": " +
                        parser.error_message;
        return outcome;
    }
    parser.skip_space();
    if (parser.at != text.size()) {
        outcome.error = "invalid JSON at byte " +
                        std::to_string(parser.at) +
                        ": trailing characters after the JSON value";
        return outcome;
    }
    outcome.ok = true;
    outcome.value = std::move(value);
    return outcome;
}

inline std::string json_stringify(const Json& value, Span span) {
    std::string out;
    detail::json_write(out, value, 0, span);
    return out;
}

// ----------------------------------------------------------------
// Standard library primitives: files, environment, time, random,
// process. Result-shaped primitives return IoResult; generated
// code converts it to the Freya Result enum.
// ----------------------------------------------------------------

template <typename T>
struct IoResult {
    bool ok = false;
    T value{};
    std::string error;
};

inline std::string os_error(const std::string& path) {
    return path + ": " + std::strerror(errno);
}

inline IoResult<std::string> read_file(const std::string& path,
                                       bool text_mode) {
    IoResult<std::string> out;
    std::FILE* file = std::fopen(path.c_str(), "rb");
    if (file == nullptr) {
        out.error = os_error(path);
        return out;
    }
    std::string data;
    char buffer[65536];
    for (;;) {
        size_t got = std::fread(buffer, 1, sizeof buffer, file);
        if (got > 0) {
            data.append(buffer, got);
            if (data.size() > 64ull * 1024 * 1024) {
                std::fclose(file);
                out.error = path +
                            ": file is larger than the 64 MiB "
                            "read limit";
                return out;
            }
        }
        if (got < sizeof buffer) {
            if (std::ferror(file)) {
                int saved = errno;
                std::fclose(file);
                errno = saved;
                out.error = os_error(path);
                return out;
            }
            break;
        }
    }
    std::fclose(file);
    if (!utf8_valid(data)) {
        out.error = path + ": invalid UTF-8";
        return out;
    }
    if (text_mode) {
        std::string normalized;
        normalized.reserve(data.size());
        for (size_t i = 0; i < data.size(); i++) {
            if (data[i] == '\r') {
                normalized.push_back('\n');
                if (i + 1 < data.size() && data[i + 1] == '\n') i++;
            } else {
                normalized.push_back(data[i]);
            }
        }
        data = std::move(normalized);
    }
    out.ok = true;
    out.value = std::move(data);
    return out;
}

inline IoResult<int64_t> write_file(const std::string& path,
                                    const std::string& data,
                                    bool text_mode) {
    IoResult<int64_t> out;
    std::string bytes = data;
    if (text_mode) {
        // LF becomes CRLF on every platform; an existing CRLF
        // stays one CRLF and a lone CR is data.
        std::string translated;
        translated.reserve(data.size());
        for (size_t i = 0; i < data.size(); i++) {
            if (data[i] == '\n' &&
                (i == 0 || data[i - 1] != '\r')) {
                translated.push_back('\r');
            }
            translated.push_back(data[i]);
        }
        bytes = std::move(translated);
    }
    std::FILE* file = std::fopen(path.c_str(), "wb");
    if (file == nullptr) {
        out.error = os_error(path);
        return out;
    }
    size_t written = std::fwrite(bytes.data(), 1, bytes.size(), file);
    if (written != bytes.size() || std::fclose(file) != 0) {
        out.error = os_error(path);
        return out;
    }
    out.ok = true;
    out.value = static_cast<int64_t>(bytes.size());
    return out;
}

inline bool fs_exists(const std::string& path) {
    std::error_code ec;
    return std::filesystem::exists(
        std::filesystem::path(path), ec);
}

inline IoResult<bool> fs_remove(const std::string& path) {
    IoResult<bool> out;
    if (std::remove(path.c_str()) == 0) {
        out.ok = true;
        out.value = true;
        return out;
    }
#if defined(_WIN32)
    if (_rmdir(path.c_str()) == 0) {
#else
    if (::rmdir(path.c_str()) == 0) {
#endif
        out.ok = true;
        out.value = true;
        return out;
    }
    out.error = "filesystem operation failed";
    return out;
}

inline IoResult<bool> fs_mkdir(const std::string& path) {
    IoResult<bool> out;
#if defined(_WIN32)
    int status = _mkdir(path.c_str());
#else
    int status = ::mkdir(path.c_str(), 0777);
#endif
    if (status == 0) {
        out.ok = true;
        out.value = true;
        return out;
    }
    out.error = "filesystem operation failed";
    return out;
}

inline IoResult<Array<std::string>> fs_read_dir(
    const std::string& path) {
    IoResult<Array<std::string>> out;
    std::error_code ec;
    std::filesystem::directory_iterator it(
        std::filesystem::path(path), ec);
    if (ec) {
        out.error = "cannot read directory";
        return out;
    }
    Array<std::string> names;
    for (const auto& entry : it) {
        std::string name = entry.path().filename().string();
        if (!name.empty() && name[0] == '.') continue;
        names.items->push_back(std::move(name));
    }
    out.ok = true;
    out.value = std::move(names);
    return out;
}

inline std::optional<std::string> read_line(Span span) {
    std::string line;
    int c = std::getchar();
    if (c == EOF) return std::nullopt;
    while (c != EOF && c != '\n' && c != '\r') {
        line.push_back(static_cast<char>(c));
        c = std::getchar();
    }
    if (c == '\r') {
        int next = std::getchar();
        if (next != '\n' && next != EOF) {
            std::ungetc(next, stdin);
        }
    }
    if (!utf8_valid(line)) {
        fail(span, "io.read_line input is not valid UTF-8");
    }
    return line;
}

inline Array<std::string> std_args(Span span) {
    Array<std::string> out;
    for (const std::string& arg : program_args()) {
        if (!utf8_valid(arg)) {
            fail(span, "program argument is not valid UTF-8");
        }
        out.items->push_back(arg);
    }
    return out;
}

inline std::optional<std::string> std_env(const std::string& name,
                                          Span span) {
    const char* value = std::getenv(name.c_str());
    if (value == nullptr) return std::nullopt;
    std::string text(value);
    if (!utf8_valid(text)) {
        fail(span, "environment value is not valid UTF-8");
    }
    return text;
}

inline void std_env_set(const std::string& name,
                        const std::string& value) {
#if defined(_WIN32)
    _putenv_s(name.c_str(), value.c_str());
#else
    setenv(name.c_str(), value.c_str(), 1);
#endif
}

inline double time_now() {
    auto now = std::chrono::system_clock::now().time_since_epoch();
    return std::chrono::duration<double>(now).count();
}

inline void sleep_ms(int64_t ms, Span span) {
    if (ms < 0) fail(span, "time.sleep_ms duration is negative");
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

// xorshift64* with a fixed default seed, one state per thread,
// exactly as the VM.
inline uint64_t& random_state() {
    thread_local uint64_t state = 0x9E3779B97F4A7C15ull;
    return state;
}

inline void random_seed(int64_t seed) {
    random_state() = seed == 0
                         ? 0x9E3779B97F4A7C15ull
                         : static_cast<uint64_t>(seed);
}

inline uint64_t random_next() {
    uint64_t x = random_state();
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    random_state() = x;
    return x * 2685821657736338717ull;
}

inline int64_t random_int(int64_t low, int64_t high, Span span) {
    if (low > high) {
        fail(span, "random.int minimum exceeds maximum");
    }
    uint64_t span_count = static_cast<uint64_t>(high) -
                          static_cast<uint64_t>(low) + 1;
    if (span_count == 0) {
        return static_cast<int64_t>(random_next());
    }
    // Rejection sampling: no modulo bias.
    uint64_t limit = (0ull - span_count) % span_count;
    uint64_t draw;
    do {
        draw = random_next();
    } while (draw < limit);
    return static_cast<int64_t>(static_cast<uint64_t>(low) +
                                draw % span_count);
}

inline std::string random_bytes_hex(int64_t count, Span span) {
    if (count < 0 || count > 1048576) {
        fail(span, "crypto.random_bytes count must be between 0 "
                   "and 1048576");
    }
    std::string out;
    out.reserve(static_cast<size_t>(count) * 2);
    static const char* digits = "0123456789abcdef";
    std::random_device device;
    std::uniform_int_distribution<int> byte(0, 255);
    for (int64_t i = 0; i < count; i++) {
        int value = byte(device);
        out.push_back(digits[value >> 4]);
        out.push_back(digits[value & 15]);
    }
    return out;
}

inline IoResult<int64_t> process_run(const std::string& command) {
    IoResult<int64_t> out;
    out.ok = true;
    out.value = std::system(command.c_str());
    return out;
}

inline IoResult<std::string> string_from_bytes(
    const Array<int64_t>& bytes) {
    IoResult<std::string> out;
    std::string text;
    text.reserve(bytes.items->size());
    for (int64_t byte : *bytes.items) {
        if (byte < 0 || byte > 255) {
            out.error = "invalid UTF-8";
            return out;
        }
        text.push_back(static_cast<char>(byte));
    }
    if (!utf8_valid(text)) {
        out.error = "invalid UTF-8";
        return out;
    }
    out.ok = true;
    out.value = std::move(text);
    return out;
}

// ----------------------------------------------------------------
// FFI helpers. Extern functions load lazily on first call; the
// declared signature is trusted, as the unsafe declaration states.
// ----------------------------------------------------------------

inline void* ffi_symbol(const std::string& library,
                        const std::string& symbol, Span span) {
#if defined(_WIN32)
    HMODULE handle;
    if (library == "c") {
        handle = GetModuleHandleA(nullptr);
        // The C runtime exports live in the CRT module; search the
        // process modules through the main executable first, then
        // the universal CRT.
        void* found = reinterpret_cast<void*>(
            GetProcAddress(handle, symbol.c_str()));
        if (found != nullptr) return found;
        handle = LoadLibraryA("ucrtbase.dll");
        if (handle == nullptr) {
            fail(span, "FFI: cannot load library '" + library + "'");
        }
        found = reinterpret_cast<void*>(
            GetProcAddress(handle, symbol.c_str()));
        if (found == nullptr) {
            fail(span, "FFI: library '" + library +
                           "' has no symbol '" + symbol + "'");
        }
        return found;
    }
    handle = LoadLibraryA(library.c_str());
    if (handle == nullptr) {
        fail(span, "FFI: cannot load library '" + library + "'");
    }
    void* found = reinterpret_cast<void*>(
        GetProcAddress(handle, symbol.c_str()));
    if (found == nullptr) {
        fail(span, "FFI: library '" + library + "' has no symbol '" +
                       symbol + "'");
    }
    return found;
#else
    void* handle = nullptr;
    if (library == "c") {
        handle = RTLD_DEFAULT;
    } else {
        handle = dlopen(library.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (handle == nullptr) {
            fail(span, "FFI: cannot load library '" + library + "'");
        }
    }
    void* found = dlsym(handle, symbol.c_str());
    if (found == nullptr) {
        fail(span, "FFI: library '" + library + "' has no symbol '" +
                       symbol + "'");
    }
    return found;
#endif
}

inline const char* ffi_cstring(const std::string& text, Span span) {
    if (text.find('\0') != std::string::npos) {
        fail(span, "FFI: string argument contains a NUL byte and "
                   "cannot cross as a C string");
    }
    return text.c_str();
}

inline std::string ffi_string(const char* text, Span span) {
    if (text == nullptr) {
        fail(span, "FFI: C function returned a null string");
    }
    return std::string(text);
}

inline void* ffi_alloc(int64_t bytes, Span span) {
    if (bytes < 1 || bytes > 268435456) {
        fail(span, "ffi.alloc size must be between 1 and "
                   "268435456 bytes");
    }
    void* memory = std::calloc(1, static_cast<size_t>(bytes));
    if (memory == nullptr) fail(span, "ffi.alloc out of memory");
    return memory;
}

inline void ffi_free(void* memory) { std::free(memory); }

inline void* ffi_ptr_add(void* base, int64_t offset, Span span) {
    if (base == nullptr) {
        fail(span, "ffi.ptr_add on a null pointer");
    }
    return static_cast<char*>(base) + offset;
}

inline int64_t ffi_read_int(void* at, Span span) {
    if (at == nullptr) fail(span, "ffi.read_int on a null pointer");
    int64_t value;
    std::memcpy(&value, at, sizeof value);
    return value;
}
inline void ffi_write_int(void* at, int64_t value, Span span) {
    if (at == nullptr) fail(span, "ffi.write_int on a null pointer");
    std::memcpy(at, &value, sizeof value);
}
inline double ffi_read_float(void* at, Span span) {
    if (at == nullptr) fail(span, "ffi.read_float on a null pointer");
    double value;
    std::memcpy(&value, at, sizeof value);
    return value;
}
inline void ffi_write_float(void* at, double value, Span span) {
    if (at == nullptr) {
        fail(span, "ffi.write_float on a null pointer");
    }
    std::memcpy(at, &value, sizeof value);
}
inline int64_t ffi_read_byte(void* at, Span span) {
    if (at == nullptr) fail(span, "ffi.read_byte on a null pointer");
    return *static_cast<unsigned char*>(at);
}
inline void ffi_write_byte(void* at, int64_t value, Span span) {
    if (at == nullptr) fail(span, "ffi.write_byte on a null pointer");
    *static_cast<unsigned char*>(at) =
        static_cast<unsigned char>(value);
}

// A persistent callback handle: a closure exposed to C as a
// function pointer through a generated trampoline slot.
template <typename Fn>
struct Callback {
    struct State {
        Fn fn;
        void* pointer = nullptr;
        bool released = false;
        int slot = -1;
        std::function<void()> on_release;
    };
    std::shared_ptr<State> state;
    Callback() = default;
    explicit Callback(std::shared_ptr<State> s)
        : state(std::move(s)) {}
    void* ptr(Span span) const {
        if (state == nullptr || state->released) {
            fail(span, "FFI: callback handle was released");
        }
        return state->pointer;
    }
    bool is_released() const {
        return state == nullptr || state->released;
    }
};

// ----------------------------------------------------------------
// Async: cooperative single-threaded tasks on C++20 coroutines.
// Calling an async function creates a future without running the
// body. Tasks run only while block_on drives the scheduler;
// spawned tasks nobody awaits still run while the loop is driven
// for other work, and pending tasks are dropped when the
// outermost block_on returns.
// ----------------------------------------------------------------

struct Unit {
    bool operator==(const Unit&) const { return true; }
};

template <typename T>
using Storage = std::conditional_t<std::is_void_v<T>, Unit, T>;

struct Scheduler;

struct FutureStateBase
    : std::enable_shared_from_this<FutureStateBase> {
    enum class Status { Pending, Ready, Failed, Cancelled };
    Status status = Status::Pending;
    std::exception_ptr error;
    bool cancel_requested = false;
    bool cancel_delivered = false;
    bool started = false;
    bool scheduled = false;
    bool frame_destroyed = false;
    std::coroutine_handle<> handle;
    std::vector<std::weak_ptr<FutureStateBase>> waiters;
    Scheduler* owner = nullptr;
    bool has_deadline = false;
    std::chrono::steady_clock::time_point deadline;
    virtual ~FutureStateBase() { destroy_frame(); }
    void destroy_frame() {
        if (handle && !frame_destroyed) {
            frame_destroyed = true;
            handle.destroy();
        }
    }
    bool done() const { return status != Status::Pending; }
};

template <typename T>
struct FutureState : FutureStateBase {
    std::optional<Storage<T>> value;
};

struct Scheduler {
    std::deque<std::shared_ptr<FutureStateBase>> runnable;
    std::vector<std::shared_ptr<FutureStateBase>> spawned;
    std::vector<std::weak_ptr<FutureStateBase>> timers;
    std::mutex mutex;
    std::condition_variable cv;
    std::deque<std::function<void()>> external;
    int external_waiters = 0;
    int driving = 0;
};

inline Scheduler& scheduler() {
    thread_local Scheduler instance;
    return instance;
}

inline FutureStateBase*& current_task() {
    thread_local FutureStateBase* task = nullptr;
    return task;
}

inline void schedule(const std::shared_ptr<FutureStateBase>& state) {
    if (state->done() || state->scheduled) return;
    state->scheduled = true;
    scheduler().runnable.push_back(state);
}

// Completes a future and wakes every task waiting on it. Runs on
// the scheduler thread; cross-thread completions are queued
// through post_external first.
inline void complete_state(
    const std::shared_ptr<FutureStateBase>& state,
    FutureStateBase::Status status) {
    if (state->done()) return;
    state->status = status;
    std::vector<std::weak_ptr<FutureStateBase>> waiters =
        std::move(state->waiters);
    state->waiters.clear();
    for (const auto& weak : waiters) {
        if (auto waiter = weak.lock()) schedule(waiter);
    }
}

// Queues a completion from another thread (channel send, file
// worker) onto the owning scheduler and wakes block_on.
inline void post_external(Scheduler* owner,
                          std::function<void()> action) {
    {
        std::lock_guard<std::mutex> lock(owner->mutex);
        owner->external.push_back(std::move(action));
    }
    owner->cv.notify_all();
}

inline void resume_state(
    const std::shared_ptr<FutureStateBase>& state) {
    state->scheduled = false;
    if (state->done()) return;
    if (state->cancel_requested) {
        // Cancellation destroys the frame without resuming the
        // body: deferred cleanups run, code after the await point
        // does not, and an unstarted body never runs.
        state->destroy_frame();
        complete_state(state, FutureStateBase::Status::Cancelled);
        return;
    }
    if (!state->handle) return; // primitive: readiness completes it
    state->started = true;
    FutureStateBase* previous = current_task();
    current_task() = state.get();
    if (++call_depth() > 256) {
        --call_depth();
        current_task() = previous;
        state->error = std::make_exception_ptr(Error(
            "recursion limit exceeded (256 nested calls)"));
        state->destroy_frame();
        complete_state(state, FutureStateBase::Status::Failed);
        return;
    }
    state->handle.resume();
    --call_depth();
    current_task() = previous;
    if (state->handle && state->handle.done()) {
        state->destroy_frame();
    }
}

template <typename T>
struct Future {
    std::shared_ptr<FutureState<T>> state;
    Future() = default;
    explicit Future(std::shared_ptr<FutureState<T>> s)
        : state(std::move(s)) {}
    bool is_done() const { return state != nullptr && state->done(); }

    struct promise_type {
        std::weak_ptr<FutureState<T>> weak;
        Future get_return_object() {
            auto shared = std::make_shared<FutureState<T>>();
            weak = shared;
            shared->handle =
                std::coroutine_handle<promise_type>::from_promise(
                    *this);
            shared->owner = &scheduler();
            return Future(shared);
        }
        std::suspend_always initial_suspend() noexcept { return {}; }
        struct FinalAwaiter {
            bool await_ready() noexcept { return false; }
            void await_suspend(
                std::coroutine_handle<promise_type> handle) noexcept {
                if (auto shared = handle.promise().weak.lock()) {
                    complete_state(
                        shared, FutureStateBase::Status::Ready);
                }
            }
            void await_resume() noexcept {}
        };
        FinalAwaiter final_suspend() noexcept { return {}; }
        void return_value(Storage<T> value) {
            if (auto shared = weak.lock()) {
                shared->value = std::move(value);
            }
        }
        // Generated async functions with a void result co_return
        // frt::Unit{}; a promise cannot declare both return_value
        // and return_void.
        void unhandled_exception() {
            if (auto shared = weak.lock()) {
                shared->error = std::current_exception();
                complete_state(shared,
                               shared->cancel_delivered
                                   ? FutureStateBase::Status::Cancelled
                                   : FutureStateBase::Status::Failed);
            }
        }
    };
};

template <typename T>
struct Task {
    std::shared_ptr<FutureState<T>> state;
    Task() = default;
    explicit Task(std::shared_ptr<FutureState<T>> s)
        : state(std::move(s)) {}
    bool is_done() const { return state != nullptr && state->done(); }
    bool cancel() {
        if (state == nullptr || state->done() ||
            state->cancel_requested) {
            return false;
        }
        state->cancel_requested = true;
        if (current_task() == state.get()) {
            // Delivered at the next await point.
            return true;
        }
        if (!state->handle) {
            // A primitive future completes as cancelled at once;
            // its readiness source finds it done and stands down.
            complete_state(state,
                           FutureStateBase::Status::Cancelled);
            return true;
        }
        schedule(state);
        return true;
    }
};

template <typename T>
Future<T> make_ready_future(Storage<T> value) {
    auto state = std::make_shared<FutureState<T>>();
    state->owner = &scheduler();
    state->started = true;
    state->value = std::move(value);
    state->status = FutureStateBase::Status::Ready;
    return Future<T>(state);
}

template <typename T>
struct FutureAwaiter {
    std::shared_ptr<FutureState<T>> state;
    Span span;
    bool await_ready() const { return state->done(); }
    void await_suspend(std::coroutine_handle<>) {
        FutureStateBase* current = current_task();
        if (current != nullptr && current->cancel_requested) {
            current->cancel_delivered = true;
            fail(span, "task cancelled");
        }
        if (current != nullptr) {
            state->waiters.push_back(current->shared_from_this());
        }
        if (!state->started) schedule(state);
    }
    Storage<T> await_resume() {
        if (state->status == FutureStateBase::Status::Cancelled) {
            fail(span, "task cancelled");
        }
        if (state->status == FutureStateBase::Status::Failed) {
            std::rethrow_exception(state->error);
        }
        return std::move(*state->value);
    }
};

template <typename T>
FutureAwaiter<T> await_future(const Future<T>& future, Span span) {
    return FutureAwaiter<T>{future.state, span};
}

template <typename T>
FutureAwaiter<T> await_task(const Task<T>& task, Span span) {
    return FutureAwaiter<T>{task.state, span};
}

template <typename T>
Task<T> spawn_task(Future<T> future) {
    schedule(future.state);
    scheduler().spawned.push_back(future.state);
    return Task<T>(future.state);
}

struct YieldAwaiter {
    Span span;
    bool await_ready() const noexcept { return false; }
    void await_suspend(std::coroutine_handle<>) {
        FutureStateBase* current = current_task();
        if (current != nullptr && current->cancel_requested) {
            current->cancel_delivered = true;
            fail(span, "task cancelled");
        }
        if (current != nullptr) {
            schedule(current->shared_from_this());
        }
    }
    void await_resume() const noexcept {}
};

inline Future<void> async_sleep(int64_t ms, Span span) {
    if (ms < 0) fail(span, "async.sleep duration is negative");
    auto state = std::make_shared<FutureState<void>>();
    state->owner = &scheduler();
    state->started = true;
    state->has_deadline = true;
    state->deadline = std::chrono::steady_clock::now() +
                      std::chrono::milliseconds(ms);
    state->value = Unit{};
    scheduler().timers.push_back(state);
    return Future<void>(state);
}

inline Future<void> async_yield() {
    // async.yield_now is an async function whose body awaits this
    // awaiter through generated code; see YieldAwaiter. This
    // primitive form completes immediately.
    return make_ready_future<void>(Unit{});
}

// Drives the scheduler until the future completes. Pending
// spawned tasks are dropped when the outermost block_on returns.
template <typename T>
Storage<T> block_on(Future<T> future, Span span) {
    Scheduler& sched = scheduler();
    struct DropPending {
        Scheduler& sched;
        bool outermost;
        ~DropPending() {
            if (outermost) {
                for (auto& state : sched.spawned) {
                    if (!state->done()) state->destroy_frame();
                }
                sched.spawned.clear();
            }
            sched.driving--;
        }
    };
    bool outermost = sched.driving == 0;
    sched.driving++;
    DropPending drop{sched, outermost};
    if (!future.state->started) schedule(future.state);
    while (!future.state->done()) {
        {
            std::deque<std::function<void()>> actions;
            {
                std::lock_guard<std::mutex> lock(sched.mutex);
                actions = std::move(sched.external);
                sched.external.clear();
            }
            for (auto& action : actions) action();
        }
        auto now = std::chrono::steady_clock::now();
        std::optional<std::chrono::steady_clock::time_point>
            nearest;
        for (auto it = sched.timers.begin();
             it != sched.timers.end();) {
            auto state = it->lock();
            if (state == nullptr || state->done()) {
                it = sched.timers.erase(it);
                continue;
            }
            if (state->deadline <= now) {
                it = sched.timers.erase(it);
                complete_state(state,
                               FutureStateBase::Status::Ready);
                continue;
            }
            if (!nearest.has_value() || state->deadline < *nearest) {
                nearest = state->deadline;
            }
            ++it;
        }
        if (future.state->done()) break;
        if (!sched.runnable.empty()) {
            auto state = sched.runnable.front();
            sched.runnable.pop_front();
            resume_state(state);
            continue;
        }
        if (nearest.has_value() || sched.external_waiters > 0) {
            std::unique_lock<std::mutex> lock(sched.mutex);
            if (sched.external.empty()) {
                if (nearest.has_value()) {
                    sched.cv.wait_until(lock, *nearest);
                } else {
                    sched.cv.wait(lock);
                }
            }
            continue;
        }
        fail(span,
             "async deadlock: the future waits on a task that can "
             "never run (a wait cycle, or a future nobody spawned "
             "or awaited)");
    }
    if (future.state->status ==
        FutureStateBase::Status::Cancelled) {
        fail(span, "task cancelled");
    }
    if (future.state->status == FutureStateBase::Status::Failed) {
        std::rethrow_exception(future.state->error);
    }
    return std::move(*future.state->value);
}

inline Future<IoResult<std::string>> async_read_file(std::string path,
                                              bool text_mode) {
    auto state =
        std::make_shared<FutureState<IoResult<std::string>>>();
    state->owner = &scheduler();
    state->started = true;
    Scheduler* owner = state->owner;
    owner->external_waiters++;
    std::thread([state, owner, path = std::move(path),
                 text_mode]() {
        IoResult<std::string> result = read_file(path, text_mode);
        post_external(owner, [state, result = std::move(result),
                              owner]() mutable {
            owner->external_waiters--;
            state->value = std::move(result);
            complete_state(state,
                           FutureStateBase::Status::Ready);
        });
    }).detach();
    return Future<IoResult<std::string>>(state);
}

inline Future<IoResult<int64_t>> async_write_file(std::string path,
                                           std::string data,
                                           bool text_mode) {
    auto state =
        std::make_shared<FutureState<IoResult<int64_t>>>();
    state->owner = &scheduler();
    state->started = true;
    Scheduler* owner = state->owner;
    owner->external_waiters++;
    std::thread([state, owner, path = std::move(path),
                 data = std::move(data), text_mode]() {
        IoResult<int64_t> result = write_file(path, data, text_mode);
        post_external(owner, [state, result = std::move(result),
                              owner]() mutable {
            owner->external_waiters--;
            state->value = std::move(result);
            complete_state(state,
                           FutureStateBase::Status::Ready);
        });
    }).detach();
    return Future<IoResult<int64_t>>(state);
}

// ----------------------------------------------------------------
// Generators: lazy coroutine iterators. Calling a generator
// function runs no body code; each pull resumes to the next yield.
// Dropping the iterator destroys the frame and runs deferred
// cleanups. An error propagates to the pull that resumed it.
// ----------------------------------------------------------------

template <typename T>
struct GeneratorState {
    std::coroutine_handle<> handle;
    std::optional<T> current;
    std::exception_ptr error;
    bool done = false;
    bool running = false;
    ~GeneratorState() {
        if (handle) handle.destroy();
    }
    std::optional<T> next(Span span) {
        if (done) return std::nullopt;
        if (running) {
            fail(span, "generator is already running; a generator "
                       "cannot pull elements from itself");
        }
        if (++call_depth() > 256) {
            --call_depth();
            fail(span,
                 "recursion limit exceeded (256 nested calls)");
        }
        running = true;
        handle.resume();
        running = false;
        --call_depth();
        if (error) {
            done = true;
            std::exception_ptr captured = error;
            error = nullptr;
            handle.destroy();
            handle = nullptr;
            std::rethrow_exception(captured);
        }
        if (handle.done()) {
            done = true;
            handle.destroy();
            handle = nullptr;
            return std::nullopt;
        }
        return std::move(current);
    }
};

// The promise type lives on Iter so a generator function can
// declare Iterator<T> as its return type and yield T values.
template <typename T>
struct GeneratorPromise {
    std::weak_ptr<GeneratorState<T>> weak;
    Iter<T> get_return_object() {
        auto state = std::make_shared<GeneratorState<T>>();
        weak = state;
        state->handle =
            std::coroutine_handle<GeneratorPromise>::from_promise(
                *this);
        struct Impl : IterBase<T> {
            std::shared_ptr<GeneratorState<T>> state;
            explicit Impl(std::shared_ptr<GeneratorState<T>> s)
                : state(std::move(s)) {}
            std::optional<T> next(Span span) override {
                return state->next(span);
            }
        };
        return Iter<T>(std::make_shared<Impl>(state));
    }
    std::suspend_always initial_suspend() noexcept { return {}; }
    std::suspend_always final_suspend() noexcept { return {}; }
    std::suspend_always yield_value(T value) {
        if (auto state = weak.lock()) {
            state->current = std::move(value);
        }
        return {};
    }
    void return_void() noexcept {}
    void unhandled_exception() {
        if (auto state = weak.lock()) {
            state->error = std::current_exception();
        }
    }
};

// ----------------------------------------------------------------
// Channels and threads. Messages and results are deep-copied by
// generated code before they cross; the channel handle itself is
// shared. Capacity 0 is unbounded; a positive capacity blocks
// senders while full.
// ----------------------------------------------------------------

template <typename T>
struct Channel {
    struct RecvWaiter {
        std::shared_ptr<FutureState<std::optional<T>>> state;
        Scheduler* owner;
    };
    struct SendWaiter {
        std::shared_ptr<FutureState<bool>> state;
        Scheduler* owner;
        T value;
    };
    struct Impl {
        std::mutex mutex;
        std::condition_variable not_empty;
        std::condition_variable not_full;
        std::deque<T> queue;
        int64_t capacity = 0;
        bool closed = false;
        std::deque<RecvWaiter> recv_waiters;
        std::deque<SendWaiter> send_waiters;
    };
    std::shared_ptr<Impl> impl = std::make_shared<Impl>();
    Channel() = default;

    // Hands queued values to async receivers and promotes async
    // senders into freed space. Called with impl->mutex held;
    // completions post to the owning schedulers.
    void pump() {
        for (;;) {
            bool progressed = false;
            while (!impl->queue.empty() &&
                   !impl->recv_waiters.empty()) {
                RecvWaiter waiter =
                    std::move(impl->recv_waiters.front());
                impl->recv_waiters.pop_front();
                if (waiter.state->done()) continue;
                T value = std::move(impl->queue.front());
                impl->queue.pop_front();
                Scheduler* owner = waiter.owner;
                auto state = waiter.state;
                post_external(owner, [state, owner,
                                      value = std::move(value)]() mutable {
                    owner->external_waiters--;
                    state->value = std::optional<T>(std::move(value));
                    complete_state(
                        state, FutureStateBase::Status::Ready);
                });
                progressed = true;
            }
            while (!impl->send_waiters.empty() &&
                   (impl->capacity == 0 ||
                    static_cast<int64_t>(impl->queue.size()) <
                        impl->capacity) &&
                   !impl->closed) {
                SendWaiter waiter =
                    std::move(impl->send_waiters.front());
                impl->send_waiters.pop_front();
                if (waiter.state->done()) continue;
                impl->queue.push_back(std::move(waiter.value));
                Scheduler* owner = waiter.owner;
                auto state = waiter.state;
                post_external(owner, [state, owner]() {
                    owner->external_waiters--;
                    state->value = true;
                    complete_state(
                        state, FutureStateBase::Status::Ready);
                });
                progressed = true;
            }
            if (!progressed) break;
        }
        impl->not_empty.notify_all();
        impl->not_full.notify_all();
    }

    bool send(T value) {
        std::unique_lock<std::mutex> lock(impl->mutex);
        for (;;) {
            if (impl->closed) return false;
            bool space = impl->capacity == 0 ||
                         static_cast<int64_t>(impl->queue.size()) <
                             impl->capacity;
            if (space || !impl->recv_waiters.empty()) {
                impl->queue.push_back(std::move(value));
                pump();
                return true;
            }
            impl->not_full.wait(lock);
        }
    }

    std::optional<T> recv() {
        std::unique_lock<std::mutex> lock(impl->mutex);
        for (;;) {
            if (!impl->queue.empty()) {
                T value = std::move(impl->queue.front());
                impl->queue.pop_front();
                pump();
                return value;
            }
            if (impl->closed) return std::nullopt;
            impl->not_empty.wait(lock);
        }
    }

    std::optional<T> try_recv() {
        std::lock_guard<std::mutex> lock(impl->mutex);
        if (impl->queue.empty()) return std::nullopt;
        T value = std::move(impl->queue.front());
        impl->queue.pop_front();
        pump();
        return value;
    }

    void close() {
        std::lock_guard<std::mutex> lock(impl->mutex);
        if (impl->closed) return;
        impl->closed = true;
        pump();
        while (!impl->recv_waiters.empty()) {
            RecvWaiter waiter = std::move(impl->recv_waiters.front());
            impl->recv_waiters.pop_front();
            Scheduler* owner = waiter.owner;
            auto state = waiter.state;
            post_external(owner, [state, owner]() {
                owner->external_waiters--;
                if (!state->done()) {
                    state->value = std::optional<T>();
                    complete_state(
                        state, FutureStateBase::Status::Ready);
                }
            });
        }
        while (!impl->send_waiters.empty()) {
            SendWaiter waiter = std::move(impl->send_waiters.front());
            impl->send_waiters.pop_front();
            Scheduler* owner = waiter.owner;
            auto state = waiter.state;
            post_external(owner, [state, owner]() {
                owner->external_waiters--;
                if (!state->done()) {
                    state->value = false;
                    complete_state(
                        state, FutureStateBase::Status::Ready);
                }
            });
        }
        impl->not_empty.notify_all();
        impl->not_full.notify_all();
    }

    bool is_closed() const {
        std::lock_guard<std::mutex> lock(impl->mutex);
        return impl->closed;
    }

    Future<std::optional<T>> async_recv() {
        auto state =
            std::make_shared<FutureState<std::optional<T>>>();
        state->owner = &scheduler();
        state->started = true;
        std::lock_guard<std::mutex> lock(impl->mutex);
        impl->recv_waiters.push_back(
            RecvWaiter{state, state->owner});
        state->owner->external_waiters++;
        if (impl->closed && impl->queue.empty()) {
            // Drain through close semantics immediately.
            impl->recv_waiters.pop_back();
            state->owner->external_waiters--;
            state->value = std::optional<T>();
            state->status = FutureStateBase::Status::Ready;
            return Future<std::optional<T>>(state);
        }
        pump();
        return Future<std::optional<T>>(state);
    }

    Future<bool> async_send(T value) {
        auto state = std::make_shared<FutureState<bool>>();
        state->owner = &scheduler();
        state->started = true;
        std::lock_guard<std::mutex> lock(impl->mutex);
        if (impl->closed) {
            state->value = false;
            state->status = FutureStateBase::Status::Ready;
            return Future<bool>(state);
        }
        impl->send_waiters.push_back(
            SendWaiter{state, state->owner, std::move(value)});
        state->owner->external_waiters++;
        pump();
        return Future<bool>(state);
    }
};

template <typename T>
Channel<T> make_channel(int64_t capacity, Span span) {
    if (capacity < 0) {
        fail(span, "std.channel capacity is negative");
    }
    Channel<T> channel;
    channel.impl->capacity = capacity;
    return channel;
}

template <typename T>
struct JoinState {
    std::mutex mutex;
    std::condition_variable cv;
    bool done = false;
    bool joined = false;
    std::optional<Storage<T>> value;
    std::string error;
    bool has_error = false;
};

template <typename T>
struct JoinHandle {
    std::shared_ptr<JoinState<T>> state;
    JoinHandle() = default;
    explicit JoinHandle(std::shared_ptr<JoinState<T>> s)
        : state(std::move(s)) {}
};

template <typename T>
struct JoinOutcome {
    bool ok = false;
    Storage<T> value{};
    std::string error;
};

template <typename T>
JoinHandle<T> thread_spawn(std::function<Storage<T>()> fn) {
    auto state = std::make_shared<JoinState<T>>();
    std::thread([state, fn = std::move(fn)]() mutable {
        try {
            Storage<T> value = fn();
            std::lock_guard<std::mutex> lock(state->mutex);
            state->value = std::move(value);
        } catch (const Exit& exit) {
            std::lock_guard<std::mutex> lock(state->mutex);
            state->has_error = true;
            state->error = "thread exited with code " +
                           std::to_string(exit.code);
        } catch (const Error& error) {
            std::lock_guard<std::mutex> lock(state->mutex);
            state->has_error = true;
            state->error = error.message;
        } catch (const std::exception& error) {
            std::lock_guard<std::mutex> lock(state->mutex);
            state->has_error = true;
            state->error = error.what();
        }
        {
            std::lock_guard<std::mutex> lock(state->mutex);
            state->done = true;
        }
        state->cv.notify_all();
    }).detach();
    return JoinHandle<T>(state);
}

template <typename T>
JoinOutcome<T> join_thread(const JoinHandle<T>& handle) {
    JoinOutcome<T> outcome;
    auto state = handle.state;
    std::unique_lock<std::mutex> lock(state->mutex);
    if (state->joined) {
        outcome.error = "join handle was already joined";
        return outcome;
    }
    state->joined = true;
    state->cv.wait(lock, [&state] { return state->done; });
    if (state->has_error) {
        outcome.error = state->error;
        return outcome;
    }
    outcome.ok = true;
    outcome.value = std::move(*state->value);
    return outcome;
}


template <typename T>
T min_value(T a, T b) {
    return b < a ? b : a;
}

template <typename T>
T max_value(T a, T b) {
    return b > a ? b : a;
}

// Stable error codes by class, matching the VM diagnostic
// rendering: the code is derived from the message text.
inline const char* error_code_for(const std::string& message) {
    auto contains = [&message](const char* needle) {
        return message.find(needle) != std::string::npos;
    };
    if (contains("unknown") || contains("no function") ||
        contains("no such") || contains("has no field") ||
        contains("has no variant") || contains("has no method")) {
        return "E0001";
    }
    if (contains("type mismatch") || contains("expected")) {
        return "E0002";
    }
    if (contains("argument")) return "E0003";
    if (contains("capability") || contains("sandbox")) {
        return "E0005";
    }
    if (contains("unexpected")) return "E0004";
    return "E0000";
}

inline std::string truncate_message(const std::string& message,
                                    std::size_t limit) {
    return message.substr(0, limit);
}

inline void assert_bool(bool condition,
                        const std::optional<std::string>& message,
                        const char* name, Span span) {
    if (!condition) {
        std::string headline = std::string(name) + " failed";
        if (message.has_value()) {
            headline += assert_message_suffix(*message);
        }
        fail(span, headline);
    }
}

[[noreturn]] inline Unit exit_program(int64_t code) {
    throw Exit{static_cast<int>(code)};
}

inline Array<int64_t> string_bytes(const std::string& value) {
    Array<int64_t> out;
    for (unsigned char byte : value) {
        out.items->push_back(static_cast<int64_t>(byte));
    }
    return out;
}

inline int64_t string_byte_at(const std::string& value,
                              int64_t index, Span span) {
    if (index < 0 ||
        static_cast<std::size_t>(index) >= value.size()) {
        fail(span, "byte index " + std::to_string(index) +
                       " is out of bounds for byte length " +
                       std::to_string(value.size()));
    }
    return static_cast<unsigned char>(
        value[static_cast<std::size_t>(index)]);
}

inline Array<char32_t> string_chars(const std::string& value) {
    Array<char32_t> out;
    std::size_t offset = 0;
    while (offset < value.size()) {
        char32_t cp = 0;
        std::size_t length = utf8_decode(value, offset, cp);
        out.items->push_back(cp);
        offset += length;
    }
    return out;
}

template <typename T>
bool array_contains(const Array<T>& array, const T& value) {
    for (const T& item : *array.items) {
        if (item == value) return true;
    }
    return false;
}

template <typename T, typename Eq>
bool array_contains(const Array<T>& array, const T& value, Eq eq) {
    for (const T& item : *array.items) {
        if (eq(item, value)) return true;
    }
    return false;
}

template <typename T, typename F>
auto map_future(Future<T> future, F fn, Span span)
    -> Future<decltype(fn(std::declval<Storage<T>>()))> {
    co_return fn(co_await await_future(future, span));
}

} // namespace frt
