#!/usr/bin/env bash
# ==============================================================================
# Standalone Clang/LLVM kernel builder for Meizu PRO 5 (m86) Android 17
#
# Usage:
#   KERNEL_DIR=/path/to/linux bash configs/kernel/build-kernel.sh [--clean] [--no-stage]
#
# Requirements:
#   - Clang >= 18 + LLD (LLVM=1 LLVM_IAS=1)
#   - Python 3
#   - meizu-pro5-dev/linux checked out on branch android17-m86
# ==============================================================================
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
DEVICE_DIR="$(cd "$SCRIPT_DIR/../.." && pwd)"
KERNEL_DIR="${KERNEL_DIR:-$(cd "$DEVICE_DIR/../../.." && pwd)/kernel/meizu/m86}"
OUT_DIR="${OUT_DIR:-$KERNEL_DIR/out-m86}"
CHECK_PY="$SCRIPT_DIR/check-android17-kconfig.py"
JOBS="${JOBS:-$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 8)}"

CLEAN=0
STAGE=1
for arg in "$@"; do
  case "$arg" in
    --clean) CLEAN=1 ;;
    --no-stage) STAGE=0 ;;
    -h|--help)
      sed -n '2,12p' "$0"
      exit 0
      ;;
    *)
      echo "Unknown option: $arg" >&2
      exit 2
      ;;
  esac
done

if [[ ! -f "$KERNEL_DIR/arch/arm64/configs/m86_android17_defconfig" ]]; then
  echo "ERROR: m86_android17_defconfig not found under KERNEL_DIR=$KERNEL_DIR" >&2
  echo "Clone https://github.com/meizu-pro5-dev/linux (branch android17-m86) and pass KERNEL_DIR=..." >&2
  exit 1
fi

if [[ "$CLEAN" == "1" ]]; then
  rm -rf "$OUT_DIR"
fi
mkdir -p "$OUT_DIR"

export ARCH=arm64
export LLVM=1
export LLVM_IAS=1

echo "==> [1/4] Configuring m86_android17_defconfig in $OUT_DIR ..."
make -C "$KERNEL_DIR" O="$OUT_DIR" LLVM=1 LLVM_IAS=1 m86_android17_defconfig
if [[ -f "$CHECK_PY" ]]; then
  python3 "$CHECK_PY" "$OUT_DIR/.config"
fi

echo "==> [2/4] Building exynos/exynos7420-m86.dtb ..."
make -C "$KERNEL_DIR" O="$OUT_DIR" LLVM=1 LLVM_IAS=1 -j"$JOBS" exynos/exynos7420-m86.dtb

echo "==> [3/4] Building vmlinux and modules (-j$JOBS) ..."
make -C "$KERNEL_DIR" O="$OUT_DIR" LLVM=1 LLVM_IAS=1 -j"$JOBS" vmlinux modules

echo "==> [4/4] Building uncompressed Image (with embedded DTB) ..."
make -C "$KERNEL_DIR" O="$OUT_DIR" LLVM=1 LLVM_IAS=1 -j"$JOBS" Image

python3 - "$OUT_DIR" <<'PY'
import sys, struct, pathlib

out_dir = pathlib.Path(sys.argv[1])
img_path = out_dir / "arch/arm64/boot/Image"
dtb_path = out_dir / "arch/arm64/boot/dts/exynos/exynos7420-m86.dtb"
data = img_path.read_bytes()
dtb_bytes = dtb_path.read_bytes()

code0, code1, text_off, img_size, flags, res2, res3, res4, magic = struct.unpack_from("<IIQQQQQQ4s", data, 0)
end_addr = 0x40080000 + img_size
ramdisk_addr = 0x42000000
boot_limit = 25_161_728
image_ceiling = 20_447_232
dtb_pos = data.find(dtb_bytes)
mod_order = out_dir / "modules.order"
ko_count = sum(1 for line in mod_order.read_text().splitlines() if line.strip()) if mod_order.exists() else 0

print("=== Meizu PRO 5 (m86) Kernel Build Verification ===")
print(f"Image        : {len(data):,} B ({len(data)/1048576:.2f} MiB), boot headroom {(boot_limit-len(data))/1048576:.2f} MiB")
print(f"ARM64 header : magic={magic!r}, text_offset=0x{text_off:x}, ram_end=0x{end_addr:x}")
print(f"Embedded DTB : {'FOUND @ 0x%x' % dtb_pos if dtb_pos >= 0 else 'MISSING!'} ({len(dtb_bytes):,} B)")
print(f"Modules      : {ko_count} .ko files")

assert magic == b"ARMd" and text_off == 0x80000
assert end_addr <= ramdisk_addr, f"Kernel overlaps ramdisk at 0x{ramdisk_addr:x}"
assert dtb_pos >= 0, "Embedded DTB missing from Image!"
assert len(data) <= image_ceiling, f"Image exceeds {image_ceiling/1048576:.1f} MiB ceiling"
PY

if [[ "$STAGE" == "1" ]]; then
  PREBUILT="$DEVICE_DIR/prebuilt"
  MOD_DIR="$PREBUILT/modules"
  mkdir -p "$MOD_DIR"
  rm -f "$MOD_DIR"/*.ko
  cp "$OUT_DIR/arch/arm64/boot/Image" "$PREBUILT/Image"
  cp "$OUT_DIR/arch/arm64/boot/dts/exynos/exynos7420-m86.dtb" "$PREBUILT/exynos7420-m86.dtb"
  while IFS= read -r rel; do
    [[ -z "$rel" ]] && continue
    ko="$OUT_DIR/${rel%.o}.ko"
    cp "$ko" "$MOD_DIR/$(basename "$ko")"
  done < "$OUT_DIR/modules.order"
  echo "==> Staged Image, DTB, and $(ls -1 "$MOD_DIR"/*.ko | wc -l | tr -d ' ') modules into $PREBUILT"
fi
