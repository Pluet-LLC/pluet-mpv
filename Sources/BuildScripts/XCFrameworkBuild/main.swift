import Foundation

do {
    let options = try ArgumentOptions.parse(CommandLine.arguments)
    // Pins live in versions.json at the repository root; load them before
    // performCommand() changes the working directory to dist/.
    try Versions.load()
    try Build.performCommand(options)

    // Dependency order matters: every library links against the ones before it.
    // `ZipBaseBuild` is a concrete class whose only parameter is the library, so
    // the prebuilt-download libraries need no named subclass.
    let builds: [BaseBuild] = [
        // libass
        ZipBaseBuild(library: .libunibreak),
        BuildFreetype(),
        ZipBaseBuild(library: .libfribidi),
        ZipBaseBuild(library: .libharfbuzz),
        BuildASS(),

        // libbluray
        ZipBaseBuild(library: .libbluray),

        // DVD: libdvdread, then libdvdnav on it (decrypted discs only; no libdvdcss)
        BuildDvdread(),
        BuildDvdnav(),

        // Teletext for FFmpeg's libzvbi_teletext decoder
        BuildZvbi(),

        // ffmpeg
        BuildOpenSSL(),
        ZipBaseBuild(library: .libuavs3d),
        ZipBaseBuild(library: .libdovi),
        BuildVulkan(),
        ZipBaseBuild(library: .libshaderc),
        ZipBaseBuild(library: .lcms2),
        BuildPlacebo(),
        ZipBaseBuild(library: .libdav1d),
        BuildFFMPEG(),

        // mpv
        ZipBaseBuild(library: .libuchardet),
        ZipBaseBuild(library: .libluajit),
        BuildMPV(),
    ]

    if !options.libs.isEmpty {
        print("libs=\(options.libs.map(\.rawValue).joined(separator: ",")): only these libraries are compiled from source")
    }
    if options.usePrebuilt {
        print("use-prebuilt: self-built libraries outside libs= are restored from artifacts.json when it covers them")
    }

    // No library is ever skipped: `buildALL()` restores it from the manifest when that is
    // possible and compiles it otherwise, so an unlisted, unpublished library still builds.
    for build in builds {
        try build.buildALL()
    }
} catch {
    print(error.localizedDescription)
    exit(1)
}

/// One component entry of `versions.json`, with its `overrides.apple` folded
/// in (an apple override is how a component shared with other groups records
/// the apple prebuilt's hash without moving their keys). Other keys
/// (platforms, provenance, other groups' overrides, ...) are ignored here: the
/// Swift driver only consumes the pins it clones or downloads from.
struct ComponentPin: Decodable {
    let kind: String
    let version: String
    let url: String
    let sha256: String?
    let ref: String?
    let commit: String?

    private struct Override: Decodable {
        let kind: String?
        let version: String?
        let url: String?
        let sha256: String?
        let ref: String?
        let commit: String?
    }

    private enum CodingKeys: String, CodingKey {
        case kind, version, url, sha256, ref, commit, overrides
    }

    init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        let apple = (try c.decodeIfPresent([String: Override].self, forKey: .overrides))?["apple"]
        kind = try apple?.kind ?? c.decode(String.self, forKey: .kind)
        version = try apple?.version ?? c.decode(String.self, forKey: .version)
        url = try apple?.url ?? c.decode(String.self, forKey: .url)
        sha256 = try apple?.sha256 ?? c.decodeIfPresent(String.self, forKey: .sha256)
        ref = try apple?.ref ?? c.decodeIfPresent(String.self, forKey: .ref)
        commit = try apple?.commit ?? c.decodeIfPresent(String.self, forKey: .commit)
    }
}

/// Reader for the repository-root `versions.json`, the single source of truth
/// for every component's version and acquisition URL across all platform
/// drivers. Loaded once at tool startup, while the working directory is still
/// the repository root.
enum Versions {
    private struct Root: Decodable {
        let formatVersion: Int
        let components: [String: ComponentPin]
    }

    private static var components: [String: ComponentPin] = [:]

    static func load(from url: URL = URL.currentDirectory + "versions.json") throws {
        let data = try Data(contentsOf: url)
        components = try JSONDecoder().decode(Root.self, from: data).components
    }

    static func pin(_ name: String) -> ComponentPin {
        guard let pin = components[name] else {
            fatalError("versions.json has no component named \(name)")
        }
        return pin
    }
}

enum Library: String, CaseIterable {
    case libmpv, FFmpeg, libshaderc, vulkan, lcms2, libdovi, openssl, libunibreak, libfreetype,
        libfribidi, libharfbuzz, libass, libplacebo, libdav1d, libuchardet, libbluray, libluajit, libuavs3d,
        libdvdread, libdvdnav, libzvbi

    /// Component name in `versions.json` and `patches/`. The only mapping
    /// between Swift raw values and canonical component names.
    var canonicalName: String {
        switch self {
        case .libmpv:
            return "mpv"
        case .FFmpeg:
            return "ffmpeg"
        default:
            return rawValue.lowercased()
        }
    }

    var version: String {
        Versions.pin(canonicalName).version
    }

    var url: String {
        Versions.pin(canonicalName).url
    }

    /// The commit a source clone must be at; versions.json records it for
    /// every git pin.
    var commit: String? {
        Versions.pin(canonicalName).commit
    }

    /// The SHA-256 a prebuilt archive must have.
    var sha256: String? {
        Versions.pin(canonicalName).sha256
    }

    /// The xcframework names this library publishes, in the order `Package.swift`
    /// lists them. `artifacts.json` keys its framework entries by these names, and
    /// a prebuilt restore is only taken when every one of them is present.
    var frameworks: [String] {
        switch self {
        case .libmpv:
            return ["Libmpv"]
        case .FFmpeg:
            return [
                "Libavcodec", "Libavdevice", "Libavformat", "Libavfilter", "Libavutil",
                "Libswresample", "Libswscale",
            ]
        case .openssl:
            return ["Libcrypto", "Libssl"]
        case .libass:
            return ["Libass"]
        case .libunibreak:
            return ["Libunibreak"]
        case .libfreetype:
            return ["Libfreetype"]
        case .libfribidi:
            return ["Libfribidi"]
        case .libharfbuzz:
            return ["Libharfbuzz"]
        case .lcms2:
            return ["lcms2"]
        case .libplacebo:
            return ["Libplacebo"]
        case .libdav1d:
            return ["Libdav1d"]
        case .libdovi:
            return ["Libdovi"]
        case .vulkan:
            return ["MoltenVK"]
        case .libshaderc:
            return ["Libshaderc_combined"]
        case .libuchardet:
            return ["Libuchardet"]
        case .libbluray:
            return ["Libbluray"]
        case .libluajit:
            return ["Libluajit"]
        case .libuavs3d:
            return ["Libuavs3d"]
        case .libdvdread:
            return ["Libdvdread"]
        case .libdvdnav:
            return ["Libdvdnav"]
        case .libzvbi:
            return ["Libzvbi"]
        }
    }
}

private class BuildMPV: BaseBuild {
    init() {
        super.init(library: .libmpv)
    }

    private func spatialTarget(platform: PlatformType, arch: ArchType) -> String? {
        switch (platform, arch) {
        case (.ios, .arm64): return "aarch64-apple-ios"
        case (.isimulator, .arm64): return "aarch64-apple-ios-sim"
        case (.isimulator, .x86_64): return "x86_64-apple-ios"
        case (.tvos, .arm64): return "aarch64-apple-tvos"
        case (.tvsimulator, .arm64): return "aarch64-apple-tvos-sim"
        // macOS includes LuaJIT; adding Rust exceeds its unwind personality limit.
        default: return nil // macOS, Catalyst and unsupported Rust targets keep PCM.
        }
    }

    private func spatialDirectory(platform: PlatformType, arch: ArchType) -> URL {
        scratch(platform: platform, arch: arch) + "spatial"
    }

    override func environment(platform: PlatformType, arch: ArchType) -> [String: String] {
        var environment = super.environment(platform: platform, arch: arch)
        if spatialTarget(platform: platform, arch: arch) != nil {
            environment["PKG_CONFIG_LIBDIR"] = (spatialDirectory(platform: platform, arch: arch) + "pkgconfig").path
                + ":" + (environment["PKG_CONFIG_LIBDIR"] ?? "")
        }
        return environment
    }

    override func build(platform: PlatformType, arch: ArchType) throws {
        let spatial = spatialDirectory(platform: platform, arch: arch)
        if let target = spatialTarget(platform: platform, arch: arch) {
            // Utility.launch passes only HOME and a default PATH; keep a
            // non-default Rust installation reachable.
            let rust = ProcessInfo.processInfo.environment.filter { ["CARGO_HOME", "RUSTUP_HOME"].contains($0.key) }
            try Utility.launch(path: "python3", arguments: [
                (URL.currentDirectory + "../scripts/build_spatial.py").path,
                "--source", (URL.currentDirectory + "SpatialAudioBridge-\(Versions.pin("spatialaudiobridge").commit!)").path,
                "--output", spatial.path, "--mpv", directoryURL.path,
                "--target", platform.deploymentTarget(arch), "--sdk", platform.isysroot,
                "--rust-target", target,
            ], environment: rust)
        }
        try super.build(platform: platform, arch: arch)
        if spatialTarget(platform: platform, arch: arch) != nil {
            let library = thinDir(platform: platform, arch: arch) + "lib/libmpv.a"
            let combined = spatial + "libmpv.a"
            try Utility.launch(path: "/usr/bin/libtool", arguments: [
                "-static", "-o", combined.path, library.path,
                (spatial + "libmpv_spatial.a").path, (spatial + "libspatial_audio_core.a").path,
            ], environment: ["ZERO_AR_DATE": "1"])
            try FileManager.default.removeItem(at: library)
            try FileManager.default.moveItem(at: combined, to: library)
            let notices = thinDir(platform: platform, arch: arch) + "share/licenses/SpatialAudioBridge"
            try FileManager.default.createDirectory(at: notices, withIntermediateDirectories: true)
            try FileManager.default.copyItem(at: spatial + "ThirdPartyNotices.txt", to: notices + "ThirdPartyNotices.txt")
            // The private libraries are now inside libmpv.a; installed clients
            // must not need the build-only pkg-config dependency.
            let pkgConfig = thinDir(platform: platform, arch: arch) + "lib/pkgconfig/mpv.pc"
            let swiftCompiler = try Utility.launch(path: "/usr/bin/xcrun", arguments: ["--find", "swiftc"], isOutput: true)
            let swiftToolchain = URL(fileURLWithPath: swiftCompiler)
                .deletingLastPathComponent().deletingLastPathComponent().deletingLastPathComponent()
            let swiftLinkFlags = " -L\"${swift_toolchain}/usr/lib/swift/\(platform.sdk.lowercased())\""
                + " -L/usr/lib/swift -framework Accelerate"
            let text = try String(contentsOf: pkgConfig, encoding: .utf8)
            let lines = text.components(separatedBy: "\n").map { line in
                if line.hasPrefix("Libs.private:") {
                    return line + swiftLinkFlags
                }
                guard line.hasPrefix("Requires:") || line.hasPrefix("Requires.private:"),
                      let colon = line.firstIndex(of: ":") else { return line }
                let dependencies = line[line.index(after: colon)...].components(separatedBy: ",")
                    .map { $0.trimmingCharacters(in: .whitespaces) }
                    .filter { $0 != "mpv-spatial" }
                return String(line[...colon]) + " " + dependencies.joined(separator: ", ")
            }
            let extra = lines.contains { $0.hasPrefix("Libs.private:") }
                ? "" : "Libs.private:" + swiftLinkFlags + "\n"
            try ("swift_toolchain=\(swiftToolchain.path)\n" + lines.joined(separator: "\n") + extra)
                .write(to: pkgConfig, atomically: true, encoding: .utf8)
        }
    }

    override func createFramework(framework: String, platform: PlatformType) throws -> String? {
        guard let path = try super.createFramework(framework: framework, platform: platform) else { return nil }
        let notices = spatialDirectory(platform: platform, arch: .arm64) + "ThirdPartyNotices.txt"
        if FileManager.default.fileExists(atPath: notices.path) {
            try FileManager.default.copyItem(at: notices, to: URL(fileURLWithPath: path) + "LICENSE.SpatialAudioBridge")
        }
        return path
    }

    override func packagePkgConfigRelease() throws {
        try super.packagePkgConfigRelease()
        // This hook runs after the release tree is created, before it is zipped.
        for platform in BaseBuild.platforms {
            for arch in architectures(platform) where spatialTarget(platform: platform, arch: arch) != nil {
                let pkgConfig = URL.currentDirectory
                    + ["release/libmpv/pkgconfig-example", platform.rawValue, arch.rawValue, "mpv.pc"]
                let text = try String(contentsOf: pkgConfig, encoding: .utf8)
                // Consumers select their toolchain; never distribute the builder's Xcode path.
                try text.replacingOccurrences(of: "(?m)^swift_toolchain=.*$",
                    with: "swift_toolchain=/path/to/Swift.xctoolchain", options: .regularExpression)
                    .write(to: pkgConfig, atomically: true, encoding: .utf8)
            }
        }
        for platform in BaseBuild.platforms {
            let notices = spatialDirectory(platform: platform, arch: .arm64) + "ThirdPartyNotices.txt"
            if FileManager.default.fileExists(atPath: notices.path) {
                try FileManager.default.copyItem(at: notices,
                    to: URL.currentDirectory + "release/libmpv/LICENSE.SpatialAudioBridge")
                break
            }
        }
    }

    override func arguments(platform: PlatformType, arch: ArchType) -> [String] {
        var array = [
            "-Dlibmpv=true",
            // No __DATE__/__TIME__ stamp: a rebuild of a published content key
            // has to reproduce its bytes (keys.py publish-assets checks). The
            // android and linux drivers pass the same flag.
            "-Dbuild-date=false",
            "-Dgl=enabled",
            "-Dplain-gl=enabled",
            "-Diconv=enabled",
            "-Duchardet=enabled",
            "-Dvulkan=enabled",
            "-Dmoltenvk=enabled",  // from patch option

            "-Djavascript=disabled",
            // mpv 0.42's libcurl stream backend stays off: Apple has no
            // libcurl to link, and network files keep FFmpeg's http
            // protocol with its keep-alive patches (ffmpeg 0080, 0081; mpv
            // 0241). subrandr (0.42) has no Apple build either.
            "-Dlibcurl=disabled",
            "-Dsubrandr=disabled",
            "-Dzimg=disabled",
            "-Djpeg=disabled",
            "-Dvapoursynth=disabled",
            "-Drubberband=disabled",
        ]
        array.append("-Dgpl=true")
        array.append("-Dspatial-audio=\(spatialTarget(platform: platform, arch: arch) == nil ? "disabled" : "enabled")")
        let blurayLibPath =
            URL.currentDirectory + [
                Library.libbluray.rawValue, platform.rawValue, "thin", arch.rawValue,
            ]
        if FileManager.default.fileExists(atPath: blurayLibPath.path) {
            array.append("-Dlibbluray=enabled")
        } else {
            array.append("-Dlibbluray=disabled")
        }
        // DVD folders and images (VIDEO_TS, .iso): libdvdnav over libdvdread.
        // DVD-Audio (dvda) stays off.
        let dvdnavLibPath = URL.currentDirectory + [Library.libdvdnav.rawValue, platform.rawValue, "thin", arch.rawValue]
        array.append(FileManager.default.fileExists(atPath: dvdnavLibPath.path) ? "-Ddvdnav=enabled" : "-Ddvdnav=disabled")
        array.append("-Ddvda=disabled")
        if !(platform == .macos && arch.executable) {
            array.append("-Dcplayer=false")
        }
        if platform == .macos {
            array.append(
                "-Dswift-flags=-sdk \(platform.isysroot) -target \(platform.deploymentTarget(arch))"
            )
            array.append("-Dcocoa=enabled")
            array.append("-Dcoreaudio=enabled")
            array.append("-Davfoundation=enabled")
            array.append("-Dvo-avfoundation=enabled")
            array.append("-Dgl-cocoa=enabled")
            array.append("-Dvideotoolbox-gl=enabled")
            array.append("-Dvideotoolbox-pl=enabled")
            array.append("-Dmacos-touchbar=disabled")
            array.append("-Dmacos-media-player=disabled")
            array.append("-Dlua=luajit")
        } else {
            array.append("-Dvideotoolbox-gl=disabled")
            array.append("-Dvideotoolbox-pl=enabled")
            array.append("-Dswift-build=disabled")
            array.append("-Daudiounit=enabled")
            array.append("-Davfoundation=enabled")
            array.append("-Dvo-avfoundation=enabled")
            array.append("-Dlua=disabled")
            if platform == .maccatalyst {
                array.append("-Dcocoa=disabled")
                array.append("-Dcoreaudio=disabled")
            } else {
                array.append("-Dios-gl=enabled")
            }
        }
        return array
    }

}

private class BuildFFMPEG: BaseBuild {
    init() {
        super.init(library: .FFmpeg)
    }

    override func beforeBuild() throws {
        try super.beforeBuild()

        if Utility.shell("which nasm") == nil {
            Utility.shell("brew install nasm")
        }
        if Utility.shell("which sdl2-config") == nil {
            Utility.shell("brew install sdl2")
        }

        let lldbFile = URL.currentDirectory + "LLDBInitFile"
        try? FileManager.default.removeItem(at: lldbFile)
        FileManager.default.createFile(atPath: lldbFile.path, contents: nil, attributes: nil)
        let path = directoryURL + "libavcodec/videotoolbox.c"
        if let data = FileManager.default.contents(atPath: path.path), var str = String(data: data, encoding: .utf8) {
            str = str.replacingOccurrences(of: "kCVPixelBufferOpenGLESCompatibilityKey", with: "kCVPixelBufferMetalCompatibilityKey")
            str = str.replacingOccurrences(of: "kCVPixelBufferIOSurfaceOpenGLTextureCompatibilityKey", with: "kCVPixelBufferMetalCompatibilityKey")
            try? str.write(toFile: path.path, atomically: true, encoding: .utf8)
        }
    }

    override func flagsDependencelibrarys() -> [Library] {
        [.libdovi]
    }

    override func frameworks() throws -> [String] {
        var frameworks: [String] = []
        if let platform = platforms().first {
            if let arch = platform.architectures.first {
                let lib = thinDir(platform: platform, arch: arch) + "lib"
                let fileNames = try FileManager.default.contentsOfDirectory(atPath: lib.path)
                for fileName in fileNames {
                    if fileName.hasPrefix("lib"), fileName.hasSuffix(".a") {
                        // 因为其他库也可能引入libavformat,所以把lib改成大写，这样就可以排在前面，覆盖别的库。
                        frameworks.append("Lib" + fileName.dropFirst(3).dropLast(2))
                    }
                }
            }
        }
        return frameworks
    }

    override func build(platform: PlatformType, arch: ArchType) throws {
        try super.build(platform: platform, arch: arch)
        let buildURL = scratch(platform: platform, arch: arch)
        let prefix = thinDir(platform: platform, arch: arch)
        let lldbFile = URL.currentDirectory + "LLDBInitFile"
        if let data = FileManager.default.contents(atPath: lldbFile.path),
            var str = String(data: data, encoding: .utf8)
        {
            str.append(
                "settings \(str.isEmpty ? "set" : "append") target.source-map \((buildURL + "src").path) \(directoryURL.path)\n"
            )
            try str.write(toFile: lldbFile.path, atomically: true, encoding: .utf8)
        }
        try FileManager.default.copyItem(
            at: buildURL + "config.h", to: prefix + "include/libavutil/config.h")
        try FileManager.default.copyItem(
            at: buildURL + "config.h", to: prefix + "include/libavcodec/config.h")
        try FileManager.default.copyItem(
            at: buildURL + "config.h", to: prefix + "include/libavformat/config.h")
        try FileManager.default.copyItem(
            at: buildURL + "src/libavutil/getenv_utf8.h",
            to: prefix + "include/libavutil/getenv_utf8.h")
        try FileManager.default.copyItem(
            at: buildURL + "src/libavutil/libm.h", to: prefix + "include/libavutil/libm.h")
        try FileManager.default.copyItem(
            at: buildURL + "src/libavutil/thread.h", to: prefix + "include/libavutil/thread.h")
        try FileManager.default.copyItem(
            at: buildURL + "src/libavutil/intmath.h", to: prefix + "include/libavutil/intmath.h")
        try FileManager.default.copyItem(
            at: buildURL + "src/libavutil/mem_internal.h",
            to: prefix + "include/libavutil/mem_internal.h")
        try FileManager.default.copyItem(
            at: buildURL + "src/libavutil/attributes_internal.h",
            to: prefix + "include/libavutil/attributes_internal.h")
        try FileManager.default.copyItem(
            at: buildURL + "src/libavcodec/mathops.h", to: prefix + "include/libavcodec/mathops.h")
        try FileManager.default.copyItem(
            at: buildURL + "src/libavformat/os_support.h",
            to: prefix + "include/libavformat/os_support.h")
        let internalPath = prefix + "include/libavutil/internal.h"
        try FileManager.default.copyItem(
            at: buildURL + "src/libavutil/internal.h", to: internalPath)
        if let data = FileManager.default.contents(atPath: internalPath.path),
            var str = String(data: data, encoding: .utf8)
        {
            str = str.replacingOccurrences(
                of: """
                    #include "timer.h"
                    """,
                with: """
                    // #include "timer.h"
                    """)
            str = str.replacingOccurrences(
                of: "kCVPixelBufferIOSurfaceOpenGLTextureCompatibilityKey",
                with: "kCVPixelBufferMetalCompatibilityKey")
            try str.write(toFile: internalPath.path, atomically: true, encoding: .utf8)
        }

    }

    override func arguments(platform: PlatformType, arch: ArchType) -> [String] {
        var arguments = ffmpegConfiguers
        if BaseBuild.options.enableDebug {
            arguments.append("--enable-debug")
            arguments.append("--disable-stripping")
            arguments.append("--disable-optimizations")
        } else {
            arguments.append("--disable-debug")
            arguments.append("--enable-stripping")
            arguments.append("--enable-optimizations")
        }
        arguments.append("--enable-gpl")
        // arguments += Build.ffmpegConfiguers
        arguments.append("--disable-large-tests")
        arguments.append("--ignore-tests=TESTS")
        arguments.append("--arch=\(arch.cpuFamily)")
        arguments.append("--target-os=darwin")
        // arguments.append(arch.cpu())

        /**
         aacpsdsp.o), building for Mac Catalyst, but linking in object file built for
         x86_64 binaries are built without ASM support, since ASM for x86_64 is actually x86 and that confuses `xcodebuild -create-xcframework` https://stackoverflow.com/questions/58796267/building-for-macos-but-linking-in-object-file-built-for-free-standing/59103419#59103419
         */
        if platform == .maccatalyst || arch == .x86_64 {
            arguments.append("--disable-neon")
            arguments.append("--disable-asm")
        } else {
            arguments.append("--enable-neon")
            arguments.append("--enable-asm")
        }
        if platform == .macos, arch.executable {
            arguments.append("--enable-ffplay")
            arguments.append("--enable-sdl2")
            arguments.append("--enable-decoder=rawvideo")
            arguments.append("--enable-filter=color")
            arguments.append("--enable-filter=lut")
            arguments.append("--enable-filter=testsrc")
        } else {
            arguments.append("--disable-programs")
        }
        //        if platform == .isimulator || platform == .tvsimulator {
        //            arguments.append("--assert-level=1")
        //        }
        // libdovi is what makes Dolby Vision profile 7 conversion possible:
        // patch 0021 registers it with configure and #if CONFIG_LIBDOVI guards
        // the real conversion, so without --enable-libdovi the VideoToolbox
        // path keeps asking for profile 8.1 and always gets ENOSYS back.
        let dependencyLibrary = [
            Library.libfreetype, .libharfbuzz, .libfribidi, .libass, .vulkan,
            .libshaderc, .lcms2, .libplacebo, .libdav1d, .libdovi, .libuavs3d,
            .openssl, .libzvbi,
        ]
        for library in dependencyLibrary {
            let path =
                URL.currentDirectory + [library.rawValue, platform.rawValue, "thin", arch.rawValue]
            if FileManager.default.fileExists(atPath: path.path) {
                arguments.append("--enable-\(library.rawValue)")
                if library == .libdav1d || library == .libuavs3d {
                    arguments.append("--enable-decoder=\(library.rawValue)")
                } else if library == .libass {
                    arguments.append("--enable-filter=ass")
                    arguments.append("--enable-filter=subtitles")
                } else if library == .libplacebo {
                    arguments.append("--enable-filter=libplacebo")
                }
            }
        }

        return arguments
    }

    override func frameworkExcludeHeaders(_ framework: String) -> [String] {
        if framework == "Libavcodec" {
            return ["xvmc", "vdpau", "qsv", "dxva2", "d3d11va", "d3d12va"]
        } else if framework == "Libavutil" {
            return [
                "hwcontext_vulkan", "hwcontext_vdpau", "hwcontext_vaapi", "hwcontext_qsv",
                "hwcontext_opencl", "hwcontext_dxva2", "hwcontext_d3d11va", "hwcontext_d3d12va",
                "hwcontext_cuda",
            ]
        } else {
            return super.frameworkExcludeHeaders(framework)
        }
    }

    private let ffmpegConfiguers = [
        // Configuration options:
        "--disable-armv5te", "--disable-armv6", "--disable-armv6t2",
        "--disable-bzlib", "--disable-gray", "--disable-iconv", "--disable-linux-perf",
        "--disable-shared", "--disable-small", "--disable-symver", "--disable-xlib",
        "--enable-cross-compile", "--enable-libxml2",
        "--enable-optimizations", "--enable-pic", "--enable-runtime-cpudetect", "--enable-static",
        "--enable-thumb", "--enable-version3",
        "--pkg-config-flags=--static",
        // Documentation options:
        "--disable-doc", "--disable-htmlpages", "--disable-manpages", "--disable-podpages",
        "--disable-txtpages",
        // Component options:
        "--enable-avcodec", "--enable-avformat", "--enable-avutil", "--enable-network",
        "--enable-swresample", "--enable-swscale",
        "--disable-securetransport", "--disable-gnutls",
        "--disable-libtls", "--disable-mbedtls",
        "--disable-devices", "--disable-outdevs", "--disable-indevs",
        // ,"--disable-pthreads"
        // ,"--disable-w32threads"
        // ,"--disable-os2threads"
        // ,"--disable-dct"
        // ,"--disable-dwt"
        // ,"--disable-lsp"
        // ,"--disable-lzo"
        // ,"--disable-mdct"
        // ,"--disable-rdft"
        // ,"--disable-fft"
        // Hardware accelerators:
        "--disable-d3d11va", "--disable-d3d12va", "--disable-dxva2", "--disable-vaapi",
        "--disable-vdpau",
        // Individual component options:
        // ,"--disable-everything"
        // ./configure --list-muxers
        "--enable-muxers",
        // ./configure --list-encoders
        "--enable-encoders",
        // ./configure --list-protocols
        "--enable-protocols",
        // ./configure --list-demuxers
        "--enable-demuxers",
        // ./configure --list-bsfs
        "--enable-bsfs",
        // ./configure --list-decoders
        "--enable-decoders",

        // ./configure --list-filters
        "--disable-filters",
        "--enable-filter=crop",
        "--enable-filter=aformat", "--enable-filter=amix", "--enable-filter=anull",
        "--enable-filter=aresample",
        "--enable-filter=areverse", "--enable-filter=asetrate", "--enable-filter=atempo",
        "--enable-filter=atrim",
        "--enable-filter=bwdif", "--enable-filter=decimate", "--enable-filter=delogo",
        "--enable-filter=equalizer", "--enable-filter=estdif",
        "--enable-filter=fieldmatch",
        "--enable-filter=firequalizer", "--enable-filter=format", "--enable-filter=fps",
        "--enable-filter=hflip", "--enable-filter=hwdownload", "--enable-filter=hwmap",
        "--enable-filter=hwupload",
        "--enable-filter=idet", "--enable-filter=lenscorrection", "--enable-filter=lut*",
        "--enable-filter=negate", "--enable-filter=null",
        "--enable-filter=overlay",
        "--enable-filter=palettegen", "--enable-filter=paletteuse", "--enable-filter=pan",
        "--enable-filter=rotate",
        "--enable-filter=scale", "--enable-filter=setpts", "--enable-filter=superequalizer",
        "--enable-filter=transpose", "--enable-filter=trim",
        "--enable-filter=vflip", "--enable-filter=volume", "--enable-filter=loudnorm",
        "--enable-filter=w3fdif",
        "--enable-filter=yadif",
        "--enable-filter=avgblur_vulkan", "--enable-filter=blend_vulkan",
        "--enable-filter=bwdif_vulkan",
        "--enable-filter=chromaber_vulkan", "--enable-filter=flip_vulkan",
        "--enable-filter=gblur_vulkan",
        "--enable-filter=hflip_vulkan", "--enable-filter=nlmeans_vulkan",
        "--enable-filter=overlay_vulkan",
        "--enable-filter=vflip_vulkan", "--enable-filter=xfade_vulkan",
    ]

}

/// OpenSSL from source, FFmpeg's TLS backend (versions.json overrides.apple):
/// mpvkit publishes no Apple build newer than 3.3.5. Static libssl and
/// libcrypto with their headers, in the Libssl and Libcrypto XCFrameworks
/// the 3.3.5 prebuilt had. Its options are that prebuilt's (no-async,
/// no-shared, no-dso; ENGINE is gone in 4.0) plus nothing FFmpeg calls: no
/// apps, tests, docs, loadable modules or config file, and no source file
/// names in the error queue. Every algorithm and protocol the prebuilt had
/// stays.
private class BuildOpenSSL: BaseBuild {
    init() {
        super.init(library: .openssl)
    }

    /// A shallow clone of the pinned tag without its submodules, which are
    /// test-only, checked against the pinned commit. No patches.
    override func beforeBuild() throws {
        if FileManager.default.fileExists(atPath: directoryURL.path) {
            if (try? BuildInputs.verifyCommit(of: directoryURL, library: library)) != nil {
                return
            }
            print("\(library.rawValue) checkout is not at the pinned commit; cloning again")
            try FileManager.default.removeItem(at: directoryURL)
        }
        guard let ref = Versions.pin(library.canonicalName).ref else {
            throw BuildInputError(message: "versions.json records no ref for openssl")
        }
        try Utility.launch(path: "/usr/bin/git", arguments: [
            "-c", "advice.detachedHead=false", "clone", "--depth", "1", "--branch", ref, library.url, directoryURL.path,
        ])
        do {
            try BuildInputs.verifyCommit(of: directoryURL, library: library)
        } catch {
            try? FileManager.default.removeItem(at: directoryURL)
            throw error
        }
    }

    override func frameworks() throws -> [String] {
        ["libssl", "libcrypto"]
    }

    /// OpenSSL is on Apple's list of commonly used SDKs, which carry a
    /// privacy manifest of their own. It collects and tracks nothing; it
    /// reads file metadata (stat, fstat) when it loads a certificate file,
    /// the one FFmpeg's tls-ca-file names inside the app (C617.1).
    override func createFramework(framework: String, platform: PlatformType) throws -> String? {
        guard let path = try super.createFramework(framework: framework, platform: platform) else { return nil }
        let frameworkDir = URL(fileURLWithPath: path)
        let resources = platform == .macos ? frameworkDir + ["Versions", "A", "Resources"] : frameworkDir
        try """
        <?xml version="1.0" encoding="UTF-8"?>
        <!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
        <plist version="1.0">
        <dict>
        \t<key>NSPrivacyTracking</key>
        \t<false/>
        \t<key>NSPrivacyTrackingDomains</key>
        \t<array/>
        \t<key>NSPrivacyCollectedDataTypes</key>
        \t<array/>
        \t<key>NSPrivacyAccessedAPITypes</key>
        \t<array>
        \t\t<dict>
        \t\t\t<key>NSPrivacyAccessedAPIType</key>
        \t\t\t<string>NSPrivacyAccessedAPICategoryFileTimestamp</string>
        \t\t\t<key>NSPrivacyAccessedAPITypeReasons</key>
        \t\t\t<array>
        \t\t\t\t<string>C617.1</string>
        \t\t\t</array>
        \t\t</dict>
        \t</array>
        </dict>
        </plist>

        """.write(to: resources + "PrivacyInfo.xcprivacy", atomically: true, encoding: .utf8)
        return path
    }

    /// OpenSSL's own darwin targets add `-arch arm64` or `-arch x86_64`. tvOS
    /// arm64e has none, so it gets a target of its own without assembly, as
    /// the 3.3.5 prebuilt's arm64e slice had none.
    private func target(arch: ArchType) -> String {
        switch arch {
        case .arm64: return "darwin64-arm64"
        case .x86_64: return "darwin64-x86_64"
        case .arm64e: return "pluet-darwin-arm64e"
        }
    }

    override func build(platform: PlatformType, arch: ArchType) throws {
        let buildURL = scratch(platform: platform, arch: arch)
        try? FileManager.default.removeItem(at: buildURL)
        try FileManager.default.createDirectory(at: buildURL, withIntermediateDirectories: true, attributes: nil)
        let config = buildURL + "pluet.conf"
        try """
        my %targets = (
            "pluet-darwin-arm64e" => {
                inherit_from => [ "darwin-common" ],
                CFLAGS       => add("-Wall"),
                lib_cppflags => add("-DL_ENDIAN"),
                bn_ops       => "SIXTY_FOUR_BIT_LONG",
            },
        );

        """.write(to: config, atomically: true, encoding: .utf8)
        var environ = environment(platform: platform, arch: arch)
        // OpenSSL takes CC and CFLAGS; the driver's CPPFLAGS repeat CFLAGS and
        // its LDFLAGS link C++, which static libraries do not need.
        environ["CPPFLAGS"] = nil
        environ["CXXFLAGS"] = nil
        environ["ASMFLAGS"] = nil
        environ["LDFLAGS"] = nil
        // OpenSSL stamps "built on: <date>" into libcrypto; mkbuildinf.pl takes
        // SOURCE_DATE_EPOCH instead of the clock, so a rebuild reproduces its
        // bytes. 2020-01-01, the mtime the packaged archives carry, as android.
        environ["SOURCE_DATE_EPOCH"] = "1577836800"
        // The installed paths (OPENSSLDIR, MODULESDIR) are compiled in. They
        // name no build machine: /usr, installed under DESTDIR and moved.
        try Utility.launch(path: "/usr/bin/perl", arguments: [
            (directoryURL + "Configure").path, target(arch: arch), "--config=\(config.path)",
            "--prefix=/usr", "--openssldir=/usr/ssl", "--libdir=lib", "--release",
            "no-shared", "no-module", "no-legacy", "no-dso", "no-async", "no-autoload-config",
            "no-apps", "no-tests", "no-docs", "no-filenames",
        ], currentDirectoryURL: buildURL, environment: environ)
        try Utility.launch(path: "/usr/bin/make", arguments: ["-j8", "build_libs"],
                           currentDirectoryURL: buildURL, environment: environ)
        let destdir = buildURL + "destdir"
        try Utility.launch(path: "/usr/bin/make", arguments: ["install_dev", "DESTDIR=\(destdir.path)"],
                           currentDirectoryURL: buildURL, environment: environ)
        let prefix = thinDir(platform: platform, arch: arch)
        try? FileManager.default.removeItem(at: prefix)
        try FileManager.default.createDirectory(at: prefix, withIntermediateDirectories: true, attributes: nil)
        for name in ["include", "lib"] {
            try FileManager.default.moveItem(at: destdir + ["usr", name], to: prefix + name)
        }
        // Consumers (FFmpeg's configure) find the headers and libraries
        // through these, whose other paths derive from prefix.
        for file in Utility.listAllFiles(in: prefix + ["lib", "pkgconfig"]) where file.pathExtension == "pc" {
            let text = try String(contentsOf: file, encoding: .utf8)
            try text.replacingOccurrences(of: "(?m)^prefix=/usr$", with: "prefix=\(prefix.path)",
                                          options: .regularExpression)
                .write(to: file, atomically: true, encoding: .utf8)
        }
        try? FileManager.default.removeItem(at: destdir)
    }
}

/// libplacebo from source: mpv 0.42 needs 7.387.0 or newer and there is no
/// Apple prebuilt of it. Configured as the published mpvkit build was
/// (OpenGL, Vulkan through MoltenVK, shaderc, lcms2, libdovi), static; its
/// vendored 3rdparty submodules come with the recursive clone.
private class BuildPlacebo: BaseBuild {
    init() {
        super.init(library: .libplacebo)
    }

    override func arguments(platform: PlatformType, arch: ArchType) -> [String] {
        [
            "-Dopengl=enabled",
            "-Dvulkan=enabled",
            "-Dshaderc=enabled",
            "-Dlcms=enabled",
            "-Ddovi=enabled",
            "-Dlibdovi=enabled",
            "-Dxxhash=disabled",
            "-Dunwind=disabled",
            "-Dglslang=disabled",
            "-Dd3d11=disabled",
            "-Ddemos=false",
            "-Dtests=false",
        ]
    }
}

/// FreeType from source (meson), static, on the SDK's zlib. 2.15 reads the
/// 'hvgl' outlines of Apple's own fonts (PingFang: Chinese, Japanese and
/// Korean subtitles), which 2.12 (mpvkit's prebuilt) drew as boxes. No
/// HarfBuzz (libass shapes with its own), PNG, bzip2 or Brotli.
private class BuildFreetype: BaseBuild {
    init() {
        super.init(library: .libfreetype)
    }

    override func arguments(platform: PlatformType, arch: ArchType) -> [String] {
        [
            "-Ddefault_library=static", "-Dharfbuzz=disabled", "-Dpng=disabled", "-Dbzip2=disabled",
            "-Dbrotli=disabled", "-Dzlib=system", "-Dtests=disabled",
        ]
    }
}

/// libdvdread from source (meson), static. No libdvdcss: decrypted discs
/// and folders only, as the App Store requires.
private class BuildDvdread: BaseBuild {
    init() {
        super.init(library: .libdvdread)
    }

    override func arguments(platform: PlatformType, arch: ArchType) -> [String] {
        ["-Ddefault_library=static", "-Dlibdvdcss=disabled", "-Denable_docs=false"]
    }
}

/// libdvdnav from source (meson), static, on BuildDvdread's library.
private class BuildDvdnav: BaseBuild {
    init() {
        super.init(library: .libdvdnav)
    }

    override func arguments(platform: PlatformType, arch: ArchType) -> [String] {
        ["-Ddefault_library=static", "-Denable_docs=false"]
    }
}

/// libzvbi from source (autotools), static: the teletext decoder only. No
/// capture devices, proxy, PNG export or translations.
private class BuildZvbi: BaseBuild {
    init() {
        super.init(library: .libzvbi)
    }

    override func beforeBuild() throws {
        try super.beforeBuild()
        if !FileManager.default.fileExists(atPath: (directoryURL + "configure").path) {
            try Utility.launch(path: "/bin/sh", arguments: ["-c", "autoreconf -fi -I m4"],
                currentDirectoryURL: directoryURL,
                environment: ["PATH": "/opt/homebrew/bin:/opt/homebrew/opt/gettext/bin:" + BaseBuild.defaultPath])
        }
    }

    override func arguments(platform: PlatformType, arch: ArchType) -> [String] {
        let host = arch == .x86_64 ? "x86_64-apple-darwin" : "aarch64-apple-darwin"
        return [
            "--host=\(host)", "--enable-static", "--disable-shared", "--with-pic",
            "--disable-v4l", "--disable-dvb", "--disable-bktr", "--disable-proxy",
            "--disable-nls", "--without-doxygen", "--disable-tests", "--disable-examples",
            "--without-x", "ac_cv_lib_png_png_destroy_write_struct=no",
            // Cross builds: configure cannot run its malloc/realloc probes and
            // would link against rpl_realloc, which nothing provides.
            "ac_cv_func_malloc_0_nonnull=yes", "ac_cv_func_realloc_0_nonnull=yes",
        ]
    }

    /// Only the library and its pkg-config file: the tools under contrib/,
    /// daemon/ and test/ are desktop programs that don't link for iOS/tvOS.
    override func build(platform: PlatformType, arch: ArchType) throws {
        let buildURL = scratch(platform: platform, arch: arch)
        try? FileManager.default.createDirectory(at: buildURL, withIntermediateDirectories: true, attributes: nil)
        let environ = environment(platform: platform, arch: arch)
        try configure(buildURL: buildURL, environ: environ, platform: platform, arch: arch)
        for target in [["-C", "src", "-j8"], ["-C", "src", "install"], ["install-pkgconfigDATA"]] {
            try Utility.launch(path: "/usr/bin/make", arguments: target, currentDirectoryURL: buildURL, environment: environ)
        }
    }
}

private class BuildASS: BaseBuild {
    init() {
        super.init(library: .libass)
    }

    override func arguments(platform: PlatformType, arch: ArchType) -> [String] {
        // AArch64 asm assembles with clang; x86 asm would need nasm, so keep
        // SIMD to the arm64 slices (mirrors the FFmpeg asm policy).
        let asm = arch == .arm64 || arch == .arm64e
        return [
            "-Dasm=\(asm ? "enabled" : "disabled")",
            "-Dlibunibreak=enabled",
            "-Dcoretext=enabled",
            "-Dfontconfig=disabled",
            "-Ddirectwrite=disabled",
            "-Dcheckasm=disabled",
            "-Dtest=disabled",
            "-Dprofile=disabled",
            "-Dcompare=disabled",
            "-Dfuzz=disabled",
        ]
    }
}

private class BuildVulkan: ZipBaseBuild {
    init() {
        super.init(library: .vulkan)
    }

    /// MoltenVK's `-all.zip` carries the static library inside the xcframework
    /// slice rather than in the shared `lib/<platform>/thin/<arch>/lib` layout.
    override func unpackedThinLib(root: URL, platform: PlatformType, arch: ArchType) -> URL {
        root + ["lib", "MoltenVK.xcframework", platform.frameworkName]
    }
}
