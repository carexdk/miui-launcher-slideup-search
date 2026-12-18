#!/usr/bin/env bash
# Build libSlideUpSearch.so for arm64-v8a and place it into app/src/main/jniLibs.
# Works with the Android NDK command line tools only (no CMake required).
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
SRC="$ROOT/app/src/main/cpp/slideup_native.cpp"
OUT_DIR="$ROOT/app/src/main/jniLibs/arm64-v8a"
OUT="$OUT_DIR/libSlideUpSearch.so"

find_ndk() {
    local candidate
    for candidate in "${ANDROID_NDK_HOME:-}" "${ANDROID_NDK_ROOT:-}" "${ANDROID_NDK_LATEST_HOME:-}" "${ANDROID_NDK:-}"; do
        if [ -n "$candidate" ] && [ -d "$candidate/toolchains/llvm/prebuilt" ]; then
            echo "$candidate"
            return 0
        fi
    done
    for sdk in "${ANDROID_SDK_ROOT:-}" "${ANDROID_HOME:-}" "$HOME/Android/Sdk" "/c/android-sdk" "/c/Users/XDK/AppData/Local/Android/Sdk"; do
        if [ -n "$sdk" ] && [ -d "$sdk/ndk" ]; then
            candidate="$(ls -d "$sdk"/ndk/* 2>/dev/null | sort -V | tail -1 || true)"
            if [ -n "$candidate" ] && [ -d "$candidate/toolchains/llvm/prebuilt" ]; then
                echo "$candidate"
                return 0
            fi
        fi
    done
    return 1
}

NDK="$(find_ndk || true)"
if [ -z "$NDK" ]; then
    echo "error: Android NDK not found (set ANDROID_NDK_HOME)" >&2
    exit 1
fi

PREBUILT="$NDK/toolchains/llvm/prebuilt"
if [ -d "$PREBUILT/windows-x86_64" ]; then
    HOST="windows-x86_64"
elif [ -d "$PREBUILT/linux-x86_64" ]; then
    HOST="linux-x86_64"
elif [ -d "$PREBUILT/darwin-x86_64" ]; then
    HOST="darwin-x86_64"
else
    echo "error: unsupported host in $PREBUILT" >&2
    exit 1
fi

CXX="$PREBUILT/$HOST/bin/aarch64-linux-android28-clang++"
if [ ! -x "$CXX" ] && [ ! -x "$CXX.exe" ]; then
    echo "error: compiler not found: $CXX" >&2
    exit 1
fi

mkdir -p "$OUT_DIR"
# -nostdlib++: the HYOS linker namespace exposes no libc++_shared.so.
# -llog: the loader needs an explicit NEEDED entry for __android_log_print.
"$CXX" \
    -std=c++17 -O2 -fPIC -shared -fvisibility=hidden \
    -nostdlib++ -llog \
    -Wall -Wextra -Wno-unused-parameter \
    -Wl,--build-id=sha1 -Wl,-z,max-page-size=16384 -Wl,-z,text \
    -o "$OUT" "$SRC"

echo "built $OUT"
sha256sum "$OUT" 2>/dev/null || true
