"""Cross toolchains for the tier-2 Linux targets.

hermetic_cc_toolchain (zig cc) covers the musl targets but does
not declare armv7 or riscv64 toolchains, so those two use the
system cross GCC (apt packages gcc-arm-linux-gnueabihf and
gcc-riscv64-linux-gnu on Debian/Ubuntu, as installed by CI).
The toolchain is selected only through the --config=linux_armv7
and --config=linux_riscv64 configurations in .bazelrc; native
builds never see it.
"""

load("@bazel_tools//tools/cpp:unix_cc_toolchain_config.bzl", "cc_toolchain_config")
load("@rules_cc//cc/toolchains:cc_toolchain.bzl", "cc_toolchain")

def cross_toolchain(name, cpu, triple):
    """Declare a platform, cc_toolchain, and toolchain for a triple.

    Args:
      name: Target name stem, e.g. "linux_armv7". The platform is
        :<name>, the toolchain :<name>_toolchain.
      cpu: Bazel cpu name for the toolchain config, e.g. "armv7".
      triple: GNU triple prefix of the cross tools in /usr/bin,
        e.g. "arm-linux-gnueabihf".
    """
    native.platform(
        name = name,
        constraint_values = [
            "@platforms//os:linux",
            "@platforms//cpu:" + cpu,
        ],
        visibility = ["//visibility:public"],
    )

    cc_toolchain_config(
        name = name + "_config",
        abi_libc_version = "local",
        abi_version = "local",
        compile_flags = [
            "-fstack-protector",
            "-Wall",
            "-Wunused-but-set-parameter",
            "-Wno-free-nonheap-object",
            "-fno-omit-frame-pointer",
        ],
        compiler = "gcc",
        cpu = cpu,
        cxx_builtin_include_directories = [
            "/usr/lib/gcc-cross/" + triple + "/13/include",
            "/usr/" + triple + "/include",
            "/usr/include",
        ],
        dbg_compile_flags = ["-g"],
        fastbuild_compile_flags = [],
        host_system_name = "local",
        link_flags = [
            "-Wl,-no-as-needed",
            "-Wl,-z,relro,-z,now",
        ],
        link_libs = ["-lm"],
        opt_compile_flags = [
            "-g0",
            "-O2",
            "-D_FORTIFY_SOURCE=1",
            "-DNDEBUG",
            "-ffunction-sections",
            "-fdata-sections",
        ],
        opt_link_flags = ["-Wl,--gc-sections"],
        supports_start_end_lib = False,
        target_libc = "glibc",
        target_system_name = triple,
        tool_paths = {
            "ar": "/usr/bin/" + triple + "-ar",
            "cpp": "/usr/bin/" + triple + "-cpp",
            "dwp": "/usr/bin/" + triple + "-dwp",
            "gcc": "/usr/bin/" + triple + "-gcc",
            "gcov": "/usr/bin/" + triple + "-gcov",
            "ld": "/usr/bin/" + triple + "-ld",
            "nm": "/usr/bin/" + triple + "-nm",
            "objcopy": "/usr/bin/" + triple + "-objcopy",
            "objdump": "/usr/bin/" + triple + "-objdump",
            "strip": "/usr/bin/" + triple + "-strip",
        },
        toolchain_identifier = name,
        unfiltered_compile_flags = [
            "-no-canonical-prefixes",
            "-Wno-builtin-macro-redefined",
            "-D__DATE__=\"redacted\"",
            "-D__TIMESTAMP__=\"redacted\"",
            "-D__TIME__=\"redacted\"",
        ],
    )

    native.filegroup(
        name = name + "_empty",
        srcs = [],
    )

    cc_toolchain(
        name = name + "_cc_toolchain",
        all_files = ":" + name + "_empty",
        ar_files = ":" + name + "_empty",
        as_files = ":" + name + "_empty",
        compiler_files = ":" + name + "_empty",
        dwp_files = ":" + name + "_empty",
        linker_files = ":" + name + "_empty",
        objcopy_files = ":" + name + "_empty",
        strip_files = ":" + name + "_empty",
        supports_param_files = 1,
        toolchain_config = ":" + name + "_config",
        toolchain_identifier = name,
    )

    native.toolchain(
        name = name + "_toolchain",
        exec_compatible_with = [
            "@platforms//os:linux",
            "@platforms//cpu:x86_64",
        ],
        target_compatible_with = [
            "@platforms//os:linux",
            "@platforms//cpu:" + cpu,
        ],
        toolchain = ":" + name + "_cc_toolchain",
        toolchain_type = "@bazel_tools//tools/cpp:toolchain_type",
        visibility = ["//visibility:public"],
    )
