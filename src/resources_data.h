#pragma once
#include <cstdint>
#include <cstddef>

namespace maa_fastcap
{
// Embedded DroidCast APK (Android-side screenshot service, started via app_process).
extern const uint8_t kDroidCastApk[];
extern const size_t  kDroidCastApkSize;

// Embedded minitouch binary (arm64-v8a; the touch-injection daemon).
extern const uint8_t kMinitouchBin[];
extern const size_t  kMinitouchBinSize;
} // namespace maa_fastcap