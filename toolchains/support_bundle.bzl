"""The bundled support archive, built without instrumentation.

The bundle is a distribution artifact that generated programs
link with a system compiler. Sanitizer, coverage, and fuzz
configurations instrument every library they build, which both
breaks the static library validation (sanitizer runtime symbols
are undefined inside the archive) and produces an archive no
plain generated program can link. The transition therefore
clears the command-line copts and linkopts and coverage
collection for the bundle subtree, whatever configuration the
outer build uses; the target platform and compilation mode
carry through unchanged.
"""

def _uninstrumented_impl(settings, attr):
    return {
        "//command_line_option:copt": [],
        "//command_line_option:linkopt": [],
        "//command_line_option:collect_code_coverage": False,
    }

_uninstrumented = transition(
    implementation = _uninstrumented_impl,
    inputs = [],
    outputs = [
        "//command_line_option:copt",
        "//command_line_option:linkopt",
        "//command_line_option:collect_code_coverage",
    ],
)

def _support_bundle_impl(ctx):
    return [DefaultInfo(files = depset(ctx.files.dep))]

support_bundle = rule(
    implementation = _support_bundle_impl,
    attrs = {
        "dep": attr.label(
            cfg = _uninstrumented,
            mandatory = True,
        ),
    },
)
