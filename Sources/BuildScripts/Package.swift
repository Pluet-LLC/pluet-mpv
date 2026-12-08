// swift-tools-version:5.8

import PackageDescription

let package = Package(
    name: "build",
    // The driver uses CryptoKit and FileHandle.read(upToCount:) (macOS
    // 10.15.4) and Process APIs of macOS 13. Without a minimum, Xcode 26's
    // toolchain builds it for macOS 10.13 and refuses those calls (the CI
    // image); newer toolchains default higher, which hid it on Macs.
    platforms: [.macOS(.v13)],
    products: [
    ],
    targets: [
        .executableTarget(
            name: "build",
            path: "XCFrameworkBuild"
        )
    ]
)
