const std = @import("std");
const version = @import("build.zig.zon").version;
const zcc = @import("compile_commands");

pub fn build(b: *std.Build) void {
    var git_exit_code: u8 = 0;
    const commit = std.mem.trim(u8, b.runAllowFail(&.{ "git", "rev-parse", "--short", "HEAD" }, &git_exit_code, .ignore) catch "unknown", " \r\n");

    const supported_targets = &.{
        std.Target.Query{ .cpu_arch = .x86, .os_tag = .windows, .abi = .gnu },
    };
    const target = b.standardTargetOptions(.{
        .default_target = supported_targets[0],
        .whitelist = supported_targets,
    });
    const optimize = b.standardOptimizeOption(.{});

    const minhook = b.dependency("minhook", .{
        .target = target,
        .optimize = .ReleaseFast,
    }).module("minhook");

    const dxvk = b.dependency("dxvk", .{
        .target = target,
        .optimize = optimize,
    });
    const d3d9 = dxvk.artifact("d3d9");

    const dxvk_241 = b.dependency("dxvk_241", .{
        .target = target,
        .optimize = optimize,
    });
    const imgui = b.dependency("imgui", .{});

    var mod = b.createModule(.{
        .target = target,
        .optimize = optimize,
        .link_libc = true,
        .link_libcpp = true,
        .sanitize_c = .off,
    });

    mod.addImport("minhook", minhook);
    mod.addCMacro("OPENRBRVR_COMMIT", b.fmt("\"{s}\"", .{commit}));
    for (minhook.include_dirs.items) |dir| {
        mod.addIncludePath(dir.path);
    }

    mod.addCSourceFiles(.{ .files = &.{
        "src/API.cpp",
        "src/DebugOverlay.cpp",
        "src/DummyVR.cpp",
        "src/Dx.cpp",
        "src/Globals.cpp",
        "src/GpuTimer.cpp",
        "src/HandAssets.cpp",
        "src/HandMesh.cpp",
        "src/HandTexture.cpp",
        "src/HandTracking.cpp",
        "src/HedgeHog.cpp",
        "src/Menu.cpp",
        "src/OpenVR.cpp",
        "src/OpenXR.cpp",
        "src/PerfLog.cpp",
        "src/RBR.cpp",
        "src/RenderTarget.cpp",
        "src/VR.cpp",
        "src/Vertex.cpp",
        "src/Util.cpp",
        "src/openRBRVR.cpp",
    }, .flags = &.{
        "-Wno-ignored-attributes",
        "--std=c++23",
    } });

    mod.addCSourceFiles(.{
        .root = imgui.path(""),
        .files = &.{
            "imgui.cpp",
            "imgui_draw.cpp",
            "imgui_tables.cpp",
            "imgui_widgets.cpp",
            "backends/imgui_impl_dx9.cpp",
        },
        .flags = &.{"--std=c++23"},
    });
    mod.addIncludePath(imgui.path(""));

    mod.addIncludePath(.{ .cwd_relative = "thirdparty" });
    mod.addIncludePath(.{ .cwd_relative = "thirdparty/glm" });
    mod.addIncludePath(.{ .cwd_relative = "thirdparty/openvr" });
    mod.addIncludePath(.{ .cwd_relative = "thirdparty/openxr" });
    mod.addIncludePath(.{ .dependency = .{ .dependency = dxvk, .sub_path = "include" } });
    mod.addIncludePath(d3d9.getEmittedIncludeTree());

    const dll = b.addLibrary(.{
        .name = "openRBRVR",
        .linkage = .dynamic,
        .root_module = mod,
    });

    const semver = comptime std.SemanticVersion.parse(version) catch @compileError("build.zig.zon must specify a semantic version");
    const versionHeader = b.addConfigHeader(
        .{
            .style = .{ .cmake = b.path("src/Version.hpp.in") },
            .include_path = "Version.hpp",
        },
        .{ .openRBRVR_Version = version },
    );
    const resourceFile = b.addConfigHeader(
        .{
            .style = .{ .cmake = b.path("src/Version.rc.in") },
            .include_path = "Version.rc",
        },
        .{
            .openRBRVR_Version = version,
            .openRBRVR_WindowsVersion = b.fmt("{d},{d},{d},0", .{ semver.major, semver.minor, semver.patch }),
        },
    );

    mod.addLibraryPath(b.path("thirdparty/dll"));

    mod.addConfigHeader(versionHeader);
    mod.addWin32ResourceFile(.{ .file = resourceFile.getOutputFile() });

    // Keep an unmodified copy to distinguish the shipped file from user edits.
    const defaults = @embedFile("thirdparty/quad-views-foveated/settings-quadviews.cfg");
    const quad_views_header = b.addWriteFile("QuadViewsDefaults.hpp", "constexpr char quad_views_defaults[] = R\"cfg(" ++ defaults ++ ")cfg\";\n");
    mod.addIncludePath(quad_views_header.getDirectory());

    mod.linkSystemLibrary("advapi32", .{});
    mod.linkSystemLibrary("d3d11", .{});
    mod.linkSystemLibrary("dxgi", .{});
    mod.linkSystemLibrary("openvr_api", .{});
    mod.addObjectFile(b.path("thirdparty/lib/openxr_loader.lib"));
    mod.linkSystemLibrary("user32", .{});
    mod.linkSystemLibrary("version", .{});

    b.installFile("assets/valve_hands/LICENSE", "Plugins/openRBRVR/Valve-hand-models-LICENSE.txt");
    b.installFile("assets/valve_hands/glove.dds", "Plugins/openRBRVR/hand_textures/glove.dds");
    b.installFile("LICENSE", "Plugins/openRBRVR/LICENSE");
    b.installFile("README.md", "Plugins/openRBRVR/README.openrbrvr.txt");
    b.installFile("README_FR.md", "Plugins/openRBRVR/README_FR.openrbrvr.txt");
    b.installFile("README_CZ.md", "Plugins/openRBRVR/README_CZ.openrbrvr.txt");
    b.installFile("thirdparty/dll/openvr_api.dll", "openvr_api.dll");
    b.installFile("thirdparty/dll/openxr_loader.dll", "openxr_loader.dll");
    b.installDirectory(.{ .source_dir = b.path("thirdparty/quad-views-foveated"), .install_dir = .prefix, .install_subdir = "Plugins/openRBRVR/quad-views-foveated" });
    b.installDirectory(.{ .source_dir = b.path("thirdparty/obsmirror"), .install_dir = .prefix, .install_subdir = "Plugins/openRBRVR/obsmirror" });

    b.getInstallStep().dependOn(&b.addInstallArtifact(dll, .{
        .dest_dir = .{ .override = .{ .custom = "Plugins" } },
        .implib_dir = .disabled,
        .pdb_dir = .{ .override = .{ .custom = "Plugins" } },
    }).step);

    b.getInstallStep().dependOn(&b.addInstallArtifact(d3d9, .{
        .dest_dir = .{ .override = .{ .custom = "." } },
        .h_dir = .disabled,
        .implib_dir = .disabled,
    }).step);

    b.getInstallStep().dependOn(&b.addInstallArtifact(dxvk_241.artifact("d3d9"), .{
        .dest_dir = .{ .override = .{ .custom = "." } },
        .h_dir = .disabled,
        .implib_dir = .disabled,
        .pdb_dir = .disabled,
        .dest_sub_path="d3d9.dll.2.4.1",
    }).step);

    // For compile_commands.json
    var targets: std.ArrayListUnmanaged(*std.Build.Step.Compile) = .empty;
    targets.append(b.allocator, dll) catch @panic("OOM");
    var cdb_step = zcc.createStep(b, "cdb", targets.toOwnedSlice(b.allocator) catch @panic("OOM"));
    cdb_step.dependOn(&d3d9.step);
}
