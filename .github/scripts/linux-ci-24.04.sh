#!/usr/bin/env bash
# Build and test the Linux plugins in Ubuntu 24.04.
set -euo pipefail

export DEBIAN_FRONTEND=noninteractive

apt-get update
apt-get install -y \
    ca-certificates git cmake ninja-build g++ pkg-config python3 binutils \
    libcairo2-dev libx11-dev fonts-inter xvfb

git config --global --add safe.directory /src
cd /src

g++ --version | head -1
cmake --version

echo "== build"
./build.sh --skip-tests

deliverables=(
    build/linux/FMVibe.vst3/Contents/x86_64-linux/FMVibe.so
    build/linux/FMVibe.clap
)
for f in "${deliverables[@]}"; do
    if [ ! -f "$f" ]; then
        echo "missing deliverable: $f" >&2
        exit 1
    fi
    strip --strip-unneeded "$f"
done

# The plugins carry their C++ runtime themselves, and their glibc needs are printed for the log.
for f in "${deliverables[@]}"; do
    echo "$f: newest glibc symbol $(objdump -T "$f" | grep -o 'GLIBC_[0-9.]*' | sort -uV | tail -1)"
    ldd "$f"
    if ldd "$f" | grep -E 'libstdc\+\+|libgcc_s'; then
        echo "$f links the C++ runtime dynamically" >&2
        exit 1
    fi
done

Xvfb :99 -screen 0 1920x1080x24 >/tmp/xvfb.log 2>&1 &
XVFB_PID=$!
trap 'kill "$XVFB_PID" 2>/dev/null || true' EXIT
export DISPLAY=:99
sleep 1

echo "== tests"
ctest --test-dir build/linux --output-on-failure -j 4
