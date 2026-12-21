// freya_cpp_runtime.hpp - runtime support for C++20 code generated
// by `freya build --target cpp`.
//
// The runtime is a set of checked-in template headers under cpp/,
// split by responsibility. Generated programs embed the templates
// they need, in dependency order, into one self-contained C++20
// translation unit, so no separate runtime library is needed at
// build or run time unless the program reaches the crypto, TCP,
// or HTTP/HTTPS primitives, which link libfreya_cpp_support with
// mbedTLS, nghttp2, zlib, and brotli.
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
#include "cpp/freya_cpp_async.hpp"
#include "cpp/freya_cpp_host.hpp"
#include "cpp/freya_cpp_net.hpp"
