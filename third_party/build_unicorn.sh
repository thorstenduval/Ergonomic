#!/bin/sh
# Builds a patched Unicorn 2.1.4 (x86 only, static) into third_party/unicorn/.
# The patch adds guest-IDT exception delivery, an INTR line with a PIC
# acknowledge callback, and a halted/insn-count status query -- none of
# which stock Unicorn offers, and all of which a real OS kernel needs.
set -e
here=$(cd "$(dirname "$0")" && pwd)
work="${TMPDIR:-/tmp}/ergo-unicorn-build"
rm -rf "$work"; mkdir -p "$work"
cd "$work"
curl -sL -o uc.tar.gz https://github.com/unicorn-engine/unicorn/archive/refs/tags/2.1.4.tar.gz
tar xzf uc.tar.gz
cd unicorn-2.1.4
patch -p1 < "$here/unicorn-ergo.patch"
patch -p1 < "$here/unicorn-ergo-perf.patch"   # fast stores: dirty-page tracking that the stock build stubs out
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DUNICORN_ARCH=x86 \
      -DUNICORN_BUILD_SHARED=OFF -DUNICORN_INSTALL=OFF
cmake --build build -j4
mkdir -p "$here/unicorn/include/unicorn" "$here/unicorn/lib"
cp build/libunicorn.a "$here/unicorn/lib/"
cp include/unicorn/*.h "$here/unicorn/include/unicorn/"
echo "built: $here/unicorn/lib/libunicorn.a"
