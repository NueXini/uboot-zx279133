#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0+
# Uses an existing host environment and cross toolchain; installs nothing.
set -euo pipefail

src_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
build_dir="${1:-$src_dir/out/sk-d840n}"
mkdir -p -- "$build_dir"
build_dir="$(cd -- "$build_dir" && pwd)"
export CROSS_COMPILE="${CROSS_COMPILE:-aarch64-linux-gnu-}"

make -C "$src_dir" O="$build_dir" zx279133_skyworth_sk-d840n_defconfig
make -C "$src_dir" O="$build_dir" -j"${JOBS:-4}" all
cp -- "$src_dir/board/zte/sk-d840n/ram-boot.its" "$build_dir/ram-boot.its"
(
	cd -- "$build_dir"
	./tools/mkimage -f ram-boot.its u-boot-sk-d840n-ram.itb
)
printf 'RAM-only outputs:\n  %s/u-boot.bin\n  %s/u-boot-sk-d840n-ram.itb\n' \
	"$build_dir" "$build_dir"
