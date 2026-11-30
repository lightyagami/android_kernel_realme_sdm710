#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
CLANG_DIR="${CLANG_DIR:-/tmp/ksu-proton-clang}"
OUT_DIR="${OUT_DIR:-$ROOT_DIR/out-proton-susfs-v420}"
JOBS="${JOBS:-$(getconf _NPROCESSORS_ONLN)}"
HOSTCC="${HOSTCC:-gcc}"
HOSTCXX="${HOSTCXX:-g++}"
HOSTLD="${HOSTLD:-gcc}"
KSU_DIR="$ROOT_DIR/KernelSU"
KSU_PATCH="$ROOT_DIR/resukisu-linux49-compat.diff"

if [[ "$CLANG_DIR" != /* ]]; then
	CLANG_DIR="$ROOT_DIR/$CLANG_DIR"
fi
if [[ "$OUT_DIR" != /* ]]; then
	OUT_DIR="$ROOT_DIR/$OUT_DIR"
fi

CC="$CLANG_DIR/bin/clang-13"
LD="$CLANG_DIR/bin/ld.lld"
CROSS_COMPILE="$CLANG_DIR/bin/aarch64-linux-gnu-"

for tool in "$CC" "$LD" "${CROSS_COMPILE}ar" "$ROOT_DIR/scripts/config"; do
	if [[ ! -x "$tool" ]]; then
		echo "Required build tool not found or not executable: $tool" >&2
		echo "Set CLANG_DIR to the directory containing the Clang 13 toolchain." >&2
		exit 1
	fi
done

git -C "$ROOT_DIR" submodule update --init --recursive KernelSU
if git -C "$KSU_DIR" apply --ignore-space-change --check "$KSU_PATCH" >/dev/null 2>&1; then
	git -C "$KSU_DIR" apply --ignore-space-change "$KSU_PATCH"
elif ! git -C "$KSU_DIR" apply --ignore-space-change --reverse --check "$KSU_PATCH" >/dev/null 2>&1; then
	echo "The ReSukiSU Linux 4.9 compatibility patch does not apply cleanly." >&2
	exit 1
fi

cd "$ROOT_DIR"
mkdir -p "$OUT_DIR"

MAKE_ARGS=(
	ARCH=arm64
	O="$OUT_DIR"
	CC="$CC"
	HOSTCC="$HOSTCC"
	HOSTCXX="$HOSTCXX"
	HOSTLD="$HOSTLD"
	CROSS_COMPILE="$CROSS_COMPILE"
	LD="$LD"
	LLVM_IAS=1
)

make_kernel() {
	PATH="/usr/bin:/bin:$PATH" make "${MAKE_ARGS[@]}" "$@"
}

if [[ ! -f "$OUT_DIR/.config" ]]; then
	make_kernel sdm670-perf_defconfig
fi

"$ROOT_DIR/scripts/config" --file "$OUT_DIR/.config" \
	--enable KSU \
	--enable KSU_MULTI_MANAGER_SUPPORT \
	--set-str KSU_FULL_NAME_FORMAT '%TAG_NAME%-%COMMIT_SHA%' \
	--enable KSU_SUSFS \
	--enable KSU_SUSFS_ENABLE_LOG \
	--enable KSU_SUSFS_HIDE_KSU_SUSFS_SYMBOLS \
	--enable KSU_SUSFS_OPEN_REDIRECT \
	--enable KSU_SUSFS_SPOOF_CMDLINE_OR_BOOTCONFIG \
	--enable KSU_SUSFS_SPOOF_UNAME \
	--enable KSU_SUSFS_SUS_KSTAT \
	--enable KSU_SUSFS_SUS_MAP \
	--enable KSU_SUSFS_SUS_MOUNT \
	--enable KSU_SUSFS_SUS_PATH

make_kernel olddefconfig

for option in \
	CONFIG_KSU \
	CONFIG_KSU_SUSFS \
	CONFIG_KSU_SUSFS_SUS_PATH \
	CONFIG_KSU_SUSFS_SUS_MOUNT
do
	if ! grep -Fxq "$option=y" "$OUT_DIR/.config"; then
		echo "Required kernel option is not enabled: $option" >&2
		exit 1
	fi
done

make_kernel -j"$JOBS" Image.gz-dtb

IMAGE="$OUT_DIR/arch/arm64/boot/Image.gz-dtb"
echo "Built: $IMAGE"
sha256sum "$IMAGE"

DEFAULT_TEMPLATE="$ROOT_DIR/BakaSU-v4.2.0-rc3-RMX1921-4.9.337.zip"
TEMPLATE="${ANYKERNEL_TEMPLATE:-$DEFAULT_TEMPLATE}"
if [[ -f "$TEMPLATE" ]]; then
	PACKAGE="$ROOT_DIR/RMX1921-sdm670-perf-BakaSU-v4.2.0-rc3-SuSFS-v2.4.0-inline-SUS_PATH-SUS_MOUNT.zip"
	if ! unzip -Z -1 "$TEMPLATE" | grep -Fxq 'Image.gz-dtb'; then
		echo "AnyKernel template does not contain a root-level Image.gz-dtb: $TEMPLATE" >&2
		exit 1
	fi

	cp -p "$TEMPLATE" "$PACKAGE"
	(
		cd "$(dirname -- "$IMAGE")"
		zip -q -j "$PACKAGE" Image.gz-dtb
	)
	unzip -tq "$PACKAGE"

	EXPECTED="$(sha256sum "$IMAGE" | cut -d' ' -f1)"
	ACTUAL="$(unzip -p "$PACKAGE" Image.gz-dtb | sha256sum | cut -d' ' -f1)"
	if [[ "$EXPECTED" != "$ACTUAL" ]]; then
		echo "Packaged image hash does not match the build output." >&2
		exit 1
	fi
	echo "Packaged: $PACKAGE"
else
	echo "No AnyKernel template found; set ANYKERNEL_TEMPLATE to package a ZIP."
fi
