#!/usr/bin/env bash
# Builds qvnusbdvb for distribution: one file with libusb inside, its licence and its corresponding source.
#
# bash cmake/build-macos.sh <source revision> <empty work folder>
#
# The output is <work folder>/driver. MACOSX_DEPLOYMENT_TARGET is the oldest system claimed; libusb is built here
# for it. The program is left for the packager that ships it to sign.
set -euo pipefail

revision=${1:?Expected full source revision}
work=${2:?Expected an empty work folder}
root=$(cd "$(dirname "$0")/.." && pwd)
export MACOSX_DEPLOYMENT_TARGET=${MACOSX_DEPLOYMENT_TARGET:-14.0}
# The machine the program is built for. A compiler left to its default can differ from it under Rosetta.
arch=$(uname -m)
[[ $arch == arm64 || $arch == x86_64 ]] || { echo "Unsupported machine $arch" >&2; exit 2; }
# A package manager's copy of libusb claims the builder's own system.
libusb=1.0.30
libusb_sha256=fea36f34f9156400209595e300840767ab1a385ede1dc7ee893015aea9c6dbaf

[[ "$(git -C "$root" rev-parse HEAD)" == "$revision" ]]
[[ -z "$(git -C "$root" status --porcelain)" ]]
mkdir -p "$work"
[[ -z "$(ls -A "$work")" ]]
work=$(cd "$work" && pwd)
jobs=$(sysctl -n hw.ncpu)

mkdir -p "$work/source/upstream" "$work/libusb"
archive="$work/source/upstream/libusb-$libusb.tar.bz2"
curl -fsSL -o "$archive" "https://github.com/libusb/libusb/releases/download/v$libusb/libusb-$libusb.tar.bz2"
echo "$libusb_sha256  $archive" | shasum -a 256 -c -
tar -xjf "$archive" -C "$work/libusb"
(cd "$work/libusb/libusb-$libusb" && ./configure --prefix="$work/libusb/prefix" --disable-shared --enable-static \
    CC="/usr/bin/cc -arch $arch" CXX="/usr/bin/c++ -arch $arch" \
    && make -j"$jobs" && make install) > "$work/libusb.log" 2>&1
# Fails on a file of another architecture, which a linker may accept without notice.
require_arch() {
    for file in "$@"; do
        if [[ "$(lipo -archs "$file")" != "$arch" ]]; then
            echo "$file is not built for $arch" >&2
            exit 1
        fi
    done
}
require_arch "$work/libusb/prefix/lib/libusb-1.0.a"
export PKG_CONFIG_PATH="$work/libusb/prefix/lib/pkgconfig"

cmake -S "$root" -B "$work/build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DQVN_STATIC_LIBUSB=ON \
    -DCMAKE_OSX_ARCHITECTURES="$arch"
cmake --build "$work/build" 2>&1 | tee "$work/build.log"
if grep -q "was built for newer 'macOS' version" "$work/build.log"; then
    echo "A part of the program was built for a newer system than it claims" >&2
    exit 1
fi
ctest --test-dir "$work/build" --output-on-failure --timeout 90 -j "$jobs"

driver="$work/driver"
mkdir -p "$driver" "$work/source/qvnusbdvb"
cp "$work/build/qvnusbdvb" "$driver/qvnusbdvb"
strip -x "$driver/qvnusbdvb"
require_arch "$driver/qvnusbdvb"
cp "$root/LICENSE" "$driver/LICENSE"
# The parts taken from webcamd ask for their notice beside the program, not only in its source.
cp "$root/LICENSES/webcamd.txt" "$driver/webcamd.txt"
# The program may name no library but the system's.
if otool -L "$driver/qvnusbdvb" | tail -n +2 | grep -vq -e '/usr/lib/' -e '/System/Library/'; then
    echo "The program refers to a library of the builder" >&2
    exit 1
fi

# Corresponding source: this repository, the upstream files compiled with it and the libusb release linked in.
git -C "$root" archive "$revision" | tar -x -C "$work/source/qvnusbdvb"
cp -R "$work/build/upstream/media_tree" "$work/build/upstream/webcamd" "$work/source/upstream/"
rm -rf "$work/source/upstream/media_tree/.git" "$work/source/upstream/webcamd/.git"
cp "$work/libusb/libusb-$libusb/COPYING" "$driver/libusb-COPYING"
tar -czf "$driver/qvnusbdvb-source.tar.gz" -C "$work/source" qvnusbdvb upstream
# The stripped program lists the bus; 4 means it claimed no tuner, which a builder need not have.
probe=0
"$driver/qvnusbdvb" probe || probe=$?
[[ $probe -eq 0 || $probe -eq 4 ]]
