"""Enable project-local LTO linking without modifying the installed SDK.

The SDK builder appends -fno-lto to LINKFLAGS. This post script overrides only
that option after framework configuration; compilation uses esp32_base flags.
Keep ABI diagnostics fatal: a successful size check cannot hide C/C++ drift.
"""


def configure_project_lto(build_env):
    flags = [flag for flag in build_env.get("LINKFLAGS", []) if str(flag) != "-fno-lto"]
    build_env.Replace(LINKFLAGS=flags)
    build_env.AppendUnique(LINKFLAGS=["-flto=2", "-fuse-linker-plugin", "-Werror=lto-type-mismatch"])
    # A single LTO partition saves Flash here. Xtensa would exceed its literal range.
    if build_env.get("PIOENV") in ("esp32c3-F4R0", "esp32c6-F4R0"):
        build_env.AppendUnique(LINKFLAGS=["-flto-partition=one"])
    elif build_env.get("PIOENV") in (
        "esp32-F4R0", "esp32-F8R0", "esp32-F8R8", "esp32c6-F8R0",
        "esp32s3-F4R0", "esp32s3-F8R0", "esp32s3-F8R8", "esp32s3-F16R0", "esp32s3-F16R8",
        "esp32s3-F4R0-ros", "esp32s3-F4R2-ros",
    ):
        # Reduce duplicate code across partitions without forcing a single
        # Xtensa partition. Keep the compiler's balanced partition algorithm.
        build_env.AppendUnique(LINKFLAGS=["--param=lto-partitions=8"])


Import("env")
configure_project_lto(env)
