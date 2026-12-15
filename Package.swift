// swift-tools-version:5.8

import PackageDescription

let package = Package(
    name: "MPVKit",
    platforms: [.macOS(.v12), .iOS(.v15), .tvOS(.v15)],
    products: [
        .library(
            name: "MPVKit",
            targets: ["_MPVKit"]
        ),
    ],
    targets: [
        .target(
            name: "_MPVKit",
            dependencies: [
                "Libmpv", "_FFmpeg", "Libuchardet", "Libbluray", "Libdvdread", "Libdvdnav",
                .target(name: "Libluajit", condition: .when(platforms: [.macOS])),
            ],
            path: "Sources/_MPVKit",
            // The licence texts of every component the package links (scripts/licenses.py apple). Every app that
            // links MPVKit embeds them in MPVKit__MPVKit.bundle under licenses/<component>/.
            resources: [.copy("licenses")],
            linkerSettings: [
                .linkedFramework("Accelerate"),
                .linkedFramework("AVFoundation"),
                .linkedFramework("CoreImage"),
                .linkedFramework("CoreMedia"),
                .linkedFramework("CoreVideo"),
                .linkedFramework("Metal"),
                .linkedFramework("QuartzCore"),
                .linkedFramework("AppKit", .when(platforms: [.macOS])),
                .linkedFramework("UIKit", .when(platforms: [.iOS, .tvOS])),
                .linkedFramework("CoreAudio"),
            ]
        ),
        .target(
            name: "_FFmpeg",
            dependencies: [
                "Libavcodec", "Libavdevice", "Libavfilter", "Libavformat", "Libavutil", "Libswresample", "Libswscale",
                "Libssl", "Libcrypto", "Libass", "Libfreetype", "Libfribidi", "Libharfbuzz",
                "MoltenVK", "Libshaderc_combined", "lcms2", "Libplacebo", "Libdovi", "Libunibreak",
                "Libdav1d", "Libuavs3d", "Libzvbi"
            ],
            path: "Sources/_FFmpeg",
            linkerSettings: [
                .linkedFramework("AudioToolbox"),
                .linkedFramework("CoreVideo"),
                .linkedFramework("CoreFoundation"),
                .linkedFramework("CoreMedia"),
                .linkedFramework("CoreText"),
                .linkedFramework("Metal"),
                .linkedFramework("Security"),
                .linkedFramework("VideoToolbox"),
                .linkedLibrary("bz2"),
                // FreeType 2.15's HVF driver (Apple's own fonts, PingFang among them) calls the system's
                // libhvf, there from macOS 15.4, iOS and tvOS 18.4; every call is weak, so earlier systems
                // load the app and just lack HVF fonts.
                .linkedLibrary("hvf"),
                .linkedLibrary("iconv"),
                .linkedLibrary("expat"),
                .linkedLibrary("resolv"),
                .linkedLibrary("xml2"),
                .linkedLibrary("z"),
                .linkedLibrary("c++"),
            ]
        ),

        //AUTO_GENERATE_TARGETS_BEGIN//

        .binaryTarget(
            name: "Libunibreak",
            url: "https://github.com/mpvkit/libass-build/releases/download/0.17.4/Libunibreak.xcframework.zip",
            checksum: "001087c0e927ae00f604422b539898b81eb77230ea7700597b70393cd51e946c"
        ),

        .binaryTarget(
            name: "Libfreetype",
            url: "https://github.com/Pluet-LLC/pluet-mpv/releases/download/binaries-6d44956e7f7b/Libfreetype-2.15.0-a2243663912d.xcframework.zip",
            checksum: "a2243663912dfc78286e4c9ec3a6da7971c3351a56b15a5689f1a9103cb799f3"
        ),

        .binaryTarget(
            name: "Libfribidi",
            url: "https://github.com/mpvkit/libass-build/releases/download/0.17.4/Libfribidi.xcframework.zip",
            checksum: "4a55513792ef7a17893875f74cc84c56f3657e8768c07a7a96f563a11dc4b743"
        ),

        .binaryTarget(
            name: "Libharfbuzz",
            url: "https://github.com/mpvkit/libass-build/releases/download/0.17.4/Libharfbuzz.xcframework.zip",
            checksum: "91558d8497d9d97bc11eeef8b744d104315893bfee8f17483d8002e14565f84b"
        ),

        .binaryTarget(
            name: "Libass",
            url: "https://github.com/Pluet-LLC/pluet-mpv/releases/download/binaries-dbd8b19b12a3/Libass-26a897667758.xcframework.zip",
            checksum: "36773e57c9fb509bb25381f18a0c7b47b85fba53e7342ca041ad203bf255dc7b"
        ),

        .binaryTarget(
            name: "Libbluray",
            url: "https://github.com/mpvkit/libbluray-build/releases/download/1.4.0/Libbluray.xcframework.zip",
            checksum: "bc037d34e2b0b5ab7f202fb371f5fb298136cc66fdf406c2172185d06f53f18d"
        ),

        .binaryTarget(
            name: "Libcrypto",
            url: "https://github.com/Pluet-LLC/pluet-mpv/releases/download/binaries-0cf7b74e5cc5/Libcrypto-4.0.4-08bbe25c3a59.xcframework.zip",
            checksum: "08bbe25c3a593c1583869057f0f6006e2fe8259a5354f25d9803d495d2347840"
        ),
        .binaryTarget(
            name: "Libssl",
            url: "https://github.com/Pluet-LLC/pluet-mpv/releases/download/binaries-0cf7b74e5cc5/Libssl-4.0.4-615d6be8824b.xcframework.zip",
            checksum: "615d6be8824bee6bfb83050b339c8aa3574b9aac958ecce48c0d69772f13b736"
        ),

        .binaryTarget(
            name: "Libuavs3d",
            url: "https://github.com/mpvkit/libuavs3d-build/releases/download/1.2.1-fix/Libuavs3d.xcframework.zip",
            checksum: "bd5256081486d16c51c868d755bf70266c424b54c895269580de44ec6707f789"
        ),

        .binaryTarget(
            name: "Libdovi",
            url: "https://github.com/mpvkit/libdovi-build/releases/download/3.3.2/Libdovi.xcframework.zip",
            checksum: "e693e239808350868e79c5448ef9f02e2716bc822dd8632a41a368a1eae5ca7d"
        ),

        .binaryTarget(
            name: "MoltenVK",
            url: "https://github.com/mpvkit/moltenvk-build/releases/download/1.4.1/MoltenVK.xcframework.zip",
            checksum: "9bd1ca1e4563bacd25d6e55d37b10341d50b2601bc2684bc332188e79daa2b79"
        ),

        .binaryTarget(
            name: "Libshaderc_combined",
            url: "https://github.com/mpvkit/libshaderc-build/releases/download/2025.5.0/Libshaderc_combined.xcframework.zip",
            checksum: "758047b615708575b580eb960a2d083f760a29dc462d6eaa360416c946ce433b"
        ),

        .binaryTarget(
            name: "lcms2",
            url: "https://github.com/mpvkit/lcms2-build/releases/download/2.17.0/lcms2.xcframework.zip",
            checksum: "dc0dce0606f6ab6841a8ec5a6bd4448e2f3ef00661a050460f806c9393dc6982"
        ),

        .binaryTarget(
            name: "Libplacebo",
            url: "https://github.com/Pluet-LLC/pluet-mpv/releases/download/binaries-302f8d7a9ba2/Libplacebo-7.387.0-54ded8dcc5f1.xcframework.zip",
            checksum: "54ded8dcc5f1a03ed22add85c6494122ec45281017944c324b92ea30ca50fae6"
        ),

        .binaryTarget(
            name: "Libdav1d",
            url: "https://github.com/corruptmods/mpv-build/releases/download/binaries-apple/Libdav1d-1.5.3-neon.xcframework.zip",
            checksum: "7965ecf274af5448fa830bc1fec4e78257cf1d7509ed1cd95e32023b7bdff965"
        ),

        .binaryTarget(
            name: "Libavcodec",
            url: "https://github.com/Pluet-LLC/pluet-mpv/releases/download/binaries-53c24d27c417/Libavcodec-4a4e74df0779.xcframework.zip",
            checksum: "0e3ef839390da7be9b43d1599cedda9b0d34909d35cef2b317241083a1b5b421"
        ),
        .binaryTarget(
            name: "Libavdevice",
            url: "https://github.com/Pluet-LLC/pluet-mpv/releases/download/binaries-53c24d27c417/Libavdevice-4a4e74df0779.xcframework.zip",
            checksum: "3b9e7633a40c0318a7f7044fe54f0130416e19bb0e35ebf0cd3fefa279530098"
        ),
        .binaryTarget(
            name: "Libavformat",
            url: "https://github.com/Pluet-LLC/pluet-mpv/releases/download/binaries-53c24d27c417/Libavformat-4a4e74df0779.xcframework.zip",
            checksum: "17292d56d79c9db150fe2842be5d4617f85e249696536f77c9ce4abaa8554658"
        ),
        .binaryTarget(
            name: "Libavfilter",
            url: "https://github.com/Pluet-LLC/pluet-mpv/releases/download/binaries-53c24d27c417/Libavfilter-4a4e74df0779.xcframework.zip",
            checksum: "11d49e6a8c082fab0b20ecd5e82c29c9468d20e4f539491649e517d7abbbe4e4"
        ),
        .binaryTarget(
            name: "Libavutil",
            url: "https://github.com/Pluet-LLC/pluet-mpv/releases/download/binaries-53c24d27c417/Libavutil-4a4e74df0779.xcframework.zip",
            checksum: "3f450d34d97e2d1e7a5d3653e65461a419f48e057febd877cf8faae7f5556a4e"
        ),
        .binaryTarget(
            name: "Libswresample",
            url: "https://github.com/Pluet-LLC/pluet-mpv/releases/download/binaries-53c24d27c417/Libswresample-4a4e74df0779.xcframework.zip",
            checksum: "f879d2d78374f8474ab7cc2752843679903a6e29e204489e86306edb1013c668"
        ),
        .binaryTarget(
            name: "Libswscale",
            url: "https://github.com/Pluet-LLC/pluet-mpv/releases/download/binaries-53c24d27c417/Libswscale-4a4e74df0779.xcframework.zip",
            checksum: "a3c6a512f3adf6292b474eaac43259d628f77503ad54cad1acd91bd196411a6c"
        ),

        .binaryTarget(
            name: "Libuchardet",
            url: "https://github.com/mpvkit/libuchardet-build/releases/download/0.0.8-xcode/Libuchardet.xcframework.zip",
            checksum: "503202caa0dafb6996b2443f53408a713b49f6c2d4a26d7856fd6143513a50d7"
        ),

        .binaryTarget(
            name: "Libluajit",
            url: "https://github.com/mpvkit/libluajit-build/releases/download/2.1.0-xcode/Libluajit.xcframework.zip",
            checksum: "8e76f267ee100ff5f3bbde7641b2240566df722241cdf8e135be7ef3d29e237a"
        ),

        .binaryTarget(
            name: "Libmpv",
            url: "https://github.com/Pluet-LLC/pluet-mpv/releases/download/binaries-53c24d27c417/Libmpv-ff7ac9b1b67c.xcframework.zip",
            checksum: "7c6db9cdd38020cfeeb5ee2076c9934f61a80114e1036b62b6ddee927406d9d8"
        ),

        .binaryTarget(
            name: "Libdvdnav",
            url: "https://github.com/Pluet-LLC/pluet-mpv/releases/download/binaries-302f8d7a9ba2/Libdvdnav-7.0.0-ceb02b475a8a.xcframework.zip",
            checksum: "ceb02b475a8a5c8cdab9d828fe13860a11d8b8043e78784a828fc9e66b25a569"
        ),

        .binaryTarget(
            name: "Libdvdread",
            url: "https://github.com/Pluet-LLC/pluet-mpv/releases/download/binaries-302f8d7a9ba2/Libdvdread-7.1.1-0988217d8638.xcframework.zip",
            checksum: "0988217d86386090cb7e6d1def97a60c01532bf6835b05d8edb4cc8653e137db"
        ),

        .binaryTarget(
            name: "Libzvbi",
            url: "https://github.com/Pluet-LLC/pluet-mpv/releases/download/binaries-302f8d7a9ba2/Libzvbi-0.2.46-8d356d0453a1.xcframework.zip",
            checksum: "8d356d0453a17a449614f02ad1762fd10b211fa445dcc16a6b55fea5c6e11c51"
        ),
        //AUTO_GENERATE_TARGETS_END//
    ]
)
