"""Embeds build inputs into a C header.

Default mode embeds the C++ runtime template headers;
binary mode embeds the bundled support archive byte for
byte, so the compiler library carries it and `freya build
--target cpp` writes it beside the generated file.

A rule, not a genrule: a genrule runs through a shell, and
Bazel's default shell path does not exist on every tier-2
platform (FreeBSD has no /usr/local/bin/bash unless the bash
package is installed). Running the embed tool directly
keeps building Freya dependent only on a C compiler.
"""

def _embed_runtime_impl(ctx):
    out = ctx.actions.declare_file(ctx.attr.out)
    args = ctx.actions.args()
    if ctx.attr.binary:
        args.add("--binary")
    args.add(out)
    args.add_all(ctx.files.srcs)
    ctx.actions.run(
        outputs = [out],
        inputs = ctx.files.srcs,
        executable = ctx.executable.tool,
        arguments = [args],
        mnemonic = "EmbedRuntime",
        progress_message = "Embedding C++ runtime templates" if not ctx.attr.binary else "Embedding support archive",
    )
    return [DefaultInfo(files = depset([out]))]

embed_runtime = rule(
    implementation = _embed_runtime_impl,
    attrs = {
        "srcs": attr.label_list(allow_files = True, mandatory = True),
        "out": attr.string(mandatory = True),
        "binary": attr.bool(default = False),
        "tool": attr.label(
            executable = True,
            cfg = "exec",
            mandatory = True,
        ),
    },
)
