const std = @import("std");

pub fn build(b: *std.Build) void {
    const target = b.standardTargetOptions(.{
        .default_target = .{
            .cpu_arch = .aarch64,
            .os_tag = .linux,
            .abi = .gnu,
        },
    });
    const optimize = b.standardOptimizeOption(.{
        .preferred_optimize_mode = .ReleaseSmall,
    });

    b.resolveInstallPrefix("bin", .{ .exe_dir = "" });

    const mod = b.createModule(.{
        .target = target,
        .optimize = optimize,
        .link_libc = true,
        .strip = true,
    });

    mod.addCSourceFiles(.{
        .files = &.{
            "src/xvcd.c",
            "src/io_wiringpi.c",
        },
        .flags = &.{
            "-Wall",
            "-Werror",
        },
    });

    mod.addIncludePath(b.path("src"));
    mod.linkSystemLibrary("dl", .{});

    const exe = b.addExecutable(.{
        .name = "xvcd",
        .root_module = mod,
    });

    exe.build_id = .sha1;

    b.installArtifact(exe);
}
