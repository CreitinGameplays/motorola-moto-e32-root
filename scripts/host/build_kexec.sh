#!/bin/sh
# Build the static aarch64 kexec binary used by scripts/host/kexec_test.py.
#
# Android has no glibc, but a *statically linked* glibc binary runs fine
# (kexec only needs syscalls); that is much simpler than pulling in the NDK.
# Verified on the Moto E32: `kexec --version` -> "kexec-tools 2.0.28".
#
# Needs: aarch64-linux-gnu-gcc + libc6-dev-arm64-cross, curl, tar.
#   Debian/Ubuntu: apt-get install gcc-aarch64-linux-gnu libc6-dev-arm64-cross
#
# Output: $OUT/kexec (stripped), default OUT=./kexec-build
set -e
VER="${KEXEC_VER:-2.0.28}"
OUT="${OUT:-$(pwd)/kexec-build}"
URL="https://mirrors.edge.kernel.org/pub/linux/utils/kernel/kexec/kexec-tools-$VER.tar.xz"
CROSS="${CROSS:-aarch64-linux-gnu-}"

mkdir -p "$OUT"
cd "$OUT"
[ -f "kexec-tools-$VER.tar.xz" ] || curl -sSLO "$URL"
[ -d "kexec-tools-$VER" ] || tar xf "kexec-tools-$VER.tar.xz"
cd "kexec-tools-$VER"

# --without-zlib/-lzma/-xen: the test kernel is an uncompressed Image and we
# do not want to cross-build the optional compression libs just for this.
./configure --host="${CROSS%-}" --without-xen --without-lzma --without-zlib \
    LDFLAGS=-static
make -j"$(nproc)"
"${CROSS}strip" build/sbin/kexec
cp build/sbin/kexec "$OUT/kexec"
echo "built $OUT/kexec"
file "$OUT/kexec" || true
sha256sum "$OUT/kexec" || true
