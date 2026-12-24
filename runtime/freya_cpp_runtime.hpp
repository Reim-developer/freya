// freya_cpp_runtime.hpp - runtime support for C++20 code generated
// by `freya build --target cpp`.
//
// The runtime is a set of checked-in template headers under cpp/,
// split by responsibility. A generated project embeds the
// templates it needs, in dependency order, into its runtime
// header and compiles the reactor definitions into its runtime
// library target; the explicit single-file form embeds both
// into one self-contained C++20 translation unit. Programs
// reaching the crypto, TCP, or HTTP/HTTPS primitives also link
// the bundled support archive (mbedTLS, nghttp2, zlib, brotli,
// LibTomCrypt).
// This umbrella header includes every template and ships with the
// distribution for reference.
//
// Copyright 2026 Scheherazade. Licensed under Apache-2.0; see the
// NOTICE file shipped with Freya.

#pragma once

#include "cpp/freya_cpp_core.hpp"
#include "cpp/freya_cpp_cycle.hpp"
#include "cpp/freya_cpp_collections.hpp"
#include "cpp/freya_cpp_simd.hpp"
#include "cpp/freya_cpp_function.hpp"
#include "cpp/freya_cpp_iter_json.hpp"
#include "cpp/freya_cpp_std_ffi.hpp"
#include "cpp/freya_cpp_task.hpp"
#include "cpp/freya_cpp_generator.hpp"
#include "cpp/freya_cpp_channel.hpp"
#include "cpp/freya_cpp_select.hpp"
#include "cpp/freya_cpp_thread.hpp"
#include "cpp/freya_cpp_program.hpp"
#include "cpp/freya_cpp_host.hpp"
#include "cpp/freya_cpp_net.hpp"
