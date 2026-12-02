#!/usr/bin/env bash
# Build the archived CPython sources and their six BeeWare prerequisites for Android.
set -euo pipefail
[ "$#" = 2 ] || { printf 'Usage: %s NEW_WORK_DIRECTORY ANDROID_SDK_DIRECTORY\n' "$0" >&2; exit 2; }
script=$(realpath "$0")
deps="$(dirname "$script")/dependencies"
sdk=$(realpath -e "$2")
if [ -e "$1" ]; then
    printf 'Use a new work directory for this build.\n' >&2
    exit 2
fi
grep -qF 27.3.13750724 "$sdk/ndk/27.3.13750724/source.properties"
case "${NX_CPYTHON_RECIPE_NDK:-}" in
    '') for version in 27.1.12297006 27.2.12479018; do
            grep -qF "$version" "$sdk/ndk/$version/source.properties"
        done;;
    27.3.13750724) ;;
    *) printf 'Supported recipe NDK override: 27.3.13750724 (r27d).\n' >&2; exit 2;;
esac
(cd "$deps" && sha256sum -c SHA256SUMS >&2)
mkdir -p "$1"
work=$(realpath "$1")
export ANDROID_HOME="$sdk" ANDROID_SDK_ROOT="$sdk"
export HOST=aarch64-linux-android
sources="$deps/sources"
mkdir -p "$work/recipes" "$work/offline-fetch" "$work/dependency-cache"
cat >"$work/offline-fetch/wget" <<'SH'
#!/bin/sh
set -eu
[ "$#" = 2 ] && [ "$1" = -c ] || exit 2
case "$2" in
  https://sourceware.org/pub/bzip2/bzip2-1.0.8.tar.gz|\
  https://github.com/libffi/libffi/releases/download/v3.4.4/libffi-3.4.4.tar.gz|\
  https://github.com/openssl/openssl/releases/download/openssl-3.5.7/openssl-3.5.7.tar.gz|\
  https://www.sqlite.org/2025/sqlite-autoconf-3500400.tar.gz|\
  https://github.com/tukaani-project/xz/releases/download/v5.4.6/xz-5.4.6.tar.gz|\
  https://github.com/facebook/zstd/releases/download/v1.5.7/zstd-1.5.7.tar.gz)
    file=$(basename "$2"); cp "$NX_CPYTHON_ARCHIVES/$file" "$file";;
  *) exit 8;;
esac
SH
chmod +x "$work/offline-fetch/wget"
export NX_CPYTHON_ARCHIVES="$sources/cpython-android-upstream"
export PATH="$work/offline-fetch:$PATH"
while read -r name version recipe; do
    pin="$name-$version-$recipe"
    dir="$work/recipes/$pin"
    tar -xf "$sources/android-dependencies/$pin.tar.gz" -C "$work/recipes"
    if [ -n "${NX_CPYTHON_RECIPE_NDK:-}" ]; then
        sed -i 's/^ndk_version=.*/ndk_version=27.3.13750724/' "$dir/android-env.sh"
    fi
    if ! bash "$dir/build.sh" "$name" "$version" "$recipe" "$HOST" >"$work/$pin.log" 2>&1; then
        tail -70 "$work/$pin.log" >&2
        exit 1
    fi
    filename="$pin-$HOST.tar.gz"
    cp "$dir/$name/build/$version/$HOST/$filename" "$work/dependency-cache/$filename"
done <<'PINS'
bzip2 1.0.8 3
libffi 3.4.4 3
xz 5.4.6 1
zstd 1.5.7 2
sqlite 3.50.4 0
openssl 3.5.7 0
PINS
tar -xf "$sources/Python-3.14.6.tar.xz" -C "$work"
git -C "$work/Python-3.14.6" init -q
git -C "$work/Python-3.14.6" add --all
build_tool="$work/Python-3.14.6/Android/android.py"
python3 "$build_tool" build --cross-build-dir "$work/cross" build
python3 "$build_tool" build --cross-build-dir "$work/cross" --cache-dir "$work/dependency-cache" "$HOST"
python3 "$build_tool" package --cross-build-dir "$work/cross" "$HOST"
mkdir "$work/stage-input"
tar -xf "$work/cross/$HOST/dist/python-3.14.6-$HOST.tar.gz" -C "$work/stage-input"
prefix="$work/stage-input/prefix"
test -s "$prefix/lib/libpython3.14.so"
test -f "$prefix/include/python3.14/Python.h"
printf 'Source-built CPython prefix: %s\n' "$prefix"
