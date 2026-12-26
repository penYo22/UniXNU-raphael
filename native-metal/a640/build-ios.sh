#!/bin/bash
# Build only. No device, deployment, simulator or executable invocation.
set -euo pipefail
export LC_ALL=C
src=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$src/../.." && pwd)
upstream=$(cd "${1:?NativeMetal checkout required}" && pwd)
out=${2:?new output directory required}
revision=13fdbead63070f54d7f0a95dfbbac80874fc1c81
test "$(git -C "$upstream" rev-parse HEAD)" = "$revision"
test -z "$(git -C "$upstream" status --porcelain)"
test "$(uname -s)" = Darwin
mkdir "$out"
out=$(cd "$out" && pwd)
tmp=$(mktemp -d)
export IPHONEOS_DEPLOYMENT_TARGET=18.0
SDKROOT=$(xcrun --sdk iphoneos --show-sdk-path)
export SDKROOT
arch=(-target arm64-apple-ios18.0 -isysroot "$SDKROOT" -Os)
rust=(rustc --edition=2024 --target aarch64-apple-ios -C opt-level=2 -C panic=abort -L "dependency=$tmp")
rlib() {
    local name=$1 path=$2
    "${rust[@]}" --crate-type=rlib --crate-name "$name" "$upstream/$path/src/lib.rs" -o "$tmp/lib$name.rlib"
    rust+=(--extern "$name=$tmp/lib$name.rlib")
}
rlib native_metal_schema schema/rust
rlib metal_plan rust/metal-plan
rlib backend_xnu_adreno rust/backend-xnu-adreno
"${rust[@]}" --crate-type=staticlib --crate-name raphael_a640 "$src/lib.rs" -o "$tmp/session.a"
xcrun --sdk iphoneos clang++ "${arch[@]}" -std=c++20 -fno-exceptions -fno-rtti \
    -I"$repo/xnu/gpu-abi" -I"$upstream/schema/include" \
    -isystem "$upstream/cpp/pm4-a740/third_party/mesa-registers/generated" \
    -c "$src/copy.cpp" -o "$tmp/encoder.o"

lib=libRaphaelA640.dylib
cli=raphael-a640-check
exports=()
for sym in open copy clear clear_pass finish close; do
    exports+=("-Wl,-u,_a640_$sym" "-Wl,-exported_symbol,_a640_$sym")
done
# The public iPhoneOS SDK need not include IOKit. The local text stub only
# declares the eight imported functions. Their implementations must come from
# the system framework; never permit unresolved dynamic-lookup symbols.
xcrun --sdk iphoneos clang++ "${arch[@]}" -dynamiclib -Wl,-dead_strip -Wl,-undefined,error \
    -install_name "@rpath/$lib" "${exports[@]}" "$tmp/encoder.o" "$tmp/session.a" \
    "$src/IOKit.tbd" -framework CoreFoundation -o "$out/$lib"
# A root diagnostic launched outside an app bundle cannot rely on dyld
# expanding @rpath/@executable_path on Raphael. Link the same backend objects
# into this standalone executable. Continue shipping the library for clients.
xcrun --sdk iphoneos clang "${arch[@]}" -std=c11 -Wall -Wextra -Werror \
    -c "$src/check.c" -o "$tmp/check.o"
xcrun --sdk iphoneos clang++ "${arch[@]}" -Wl,-dead_strip -Wl,-undefined,error \
    "$tmp/check.o" "$tmp/encoder.o" "$tmp/session.a" "$src/IOKit.tbd" \
    -framework CoreFoundation -o "$out/$cli"
cp "$src/a640.h" "$out/"
for file in "$lib" "$cli"; do
    codesign --force --sign - --timestamp=none "$out/$file"
    codesign --verify --strict --verbose=2 "$out/$file"
    test "$(xcrun lipo -archs "$out/$file")" = arm64
    xcrun otool -L "$out/$file" > "$out/$file.deps"
    xcrun vtool -show-build "$out/$file" > "$out/$file.target"
    grep -Eq 'platform +IOS$' "$out/$file.target"
    grep -Eq 'minos +18\.0(\.0)?$' "$out/$file.target"
done
if grep -Eq '^[[:space:]]+@|libRaphaelA640\.dylib' "$out/$cli.deps"; then
    echo 'The standalone diagnostic must depend on system libraries only' >&2
    exit 1
fi
grep -F '/System/Library/Frameworks/IOKit.framework/Versions/A/IOKit ' "$out/$cli.deps"
grep -F '/System/Library/Frameworks/IOKit.framework/Versions/A/IOKit ' "$out/$lib.deps"
xcrun nm -gjU "$out/$lib" | sort > "$out/exports.txt"
xcrun nm -uj "$out/$cli" | sort > "$out/$cli.imports"
xcrun nm -uj "$out/$lib" | sort > "$out/imports.txt"
for sym in open copy clear clear_pass finish close; do
    grep -Fx "_a640_$sym" "$out/exports.txt"
    if grep -Fxq "_a640_$sym" "$out/$cli.imports"; then exit 1; fi
done
for sym in IOServiceMatching IOServiceGetMatchingService IOObjectRelease IOServiceOpen IOServiceClose \
           IOConnectCallStructMethod IOConnectMapMemory64 IOConnectUnmapMemory64 mach_task_self_; do
    grep -Fx "_$sym" "$out/imports.txt"
    grep -Fx "_$sym" "$out/$cli.imports"
done
{
    git -C "$repo" rev-parse HEAD
    echo "$revision"
    xcodebuild -version
    xcrun --sdk iphoneos --show-sdk-version
    rustc -V
} > "$out/toolchain.txt"
(cd "$out" && shasum -a 256 ./* > "$tmp/sums" && cp "$tmp/sums" SHA256SUMS && shasum -a 256 -c SHA256SUMS)
