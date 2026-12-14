// swift-tools-version: 6.0
import PackageDescription

let package = Package(
    name: "Engine",
    platforms: [.macOS(.v11)],
    products: [
        .library(name: "Engine", type: .static, targets: ["Engine"]),
        .executable(name: "engine-run", targets: ["engine-run"]),
    ],
    targets: [
        .target(name: "CEngine",
            cSettings: [
                .headerSearchPath("generated/zydis/include"),
                .headerSearchPath("generated/zydis/zycore/include"),
                .headerSearchPath("generated/zydis/src"),
                .define("ZYDIS_STATIC_BUILD"),
                .define("ZYCORE_STATIC_BUILD"),
                .define("ZYDIS_MINIMAL_MODE"),
                .define("ZYDIS_DISABLE_ENCODER"),
                .define("ZYDIS_DISABLE_FORMATTER"),
                .define("ZYDIS_DISABLE_AVX512"),
                .define("ZYDIS_DISABLE_KNC"),
                .define("ZYDIS_DISABLE_SEGMENT"),
                .unsafeFlags([
                    "-march=armv8.5-a+crc", "-target", "arm64-apple-macosx11.0"
                ]),
            ]
        ),
        .target(
            name: "Engine", dependencies: ["CEngine"],
            linkerSettings: [.linkedFramework("Hypervisor")]),
        .executableTarget(name: "engine-run", dependencies: ["Engine", "CEngine"]),
    ]
)
