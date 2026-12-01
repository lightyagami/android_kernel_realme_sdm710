#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
if [[ -z "${CLANG_DIR:-}" ]]; then
	CLANG_DIR="$ROOT_DIR/.toolchains/proton-clang"
	if [[ ! -d "$CLANG_DIR" && -x /tmp/ksu-proton-clang/bin/clang-13 ]]; then
		CLANG_DIR=/tmp/ksu-proton-clang
	fi
fi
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
		echo "To install Proton Clang from the repository root, run:" >&2
		echo "  git clone --depth=1 https://github.com/kdrag0n/proton-clang.git .toolchains/proton-clang" >&2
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

TEMPLATE="${ANYKERNEL_TEMPLATE:-$ROOT_DIR/AnyKernel3}"
if [[ -d "$TEMPLATE" || -f "$TEMPLATE" ]]; then
	PACKAGE="$ROOT_DIR/RMX1921-BakaSU.zip"
	PACKAGE_DIR="$(mktemp -d "$ROOT_DIR/.rmx1921-package.XXXXXX")"
	trap 'rm -rf -- "$PACKAGE_DIR"' EXIT
	ARCHIVE="$PACKAGE_DIR/kernel.zip"
	if [[ -d "$TEMPLATE" ]]; then
		(
			cd "$TEMPLATE"
			test -f anykernel.sh && test -f META-INF/com/google/android/update-binary || {
				echo "Incomplete AnyKernel template: $TEMPLATE" >&2
				exit 1
			}
			zip -qry "$ARCHIVE" . -x '.git' '.git/*' '.github/*' 'README.md' '*/placeholder' 'Image.gz-dtb'
		)
	else
		cp "$TEMPLATE" "$ARCHIVE"
	fi
	zip -q -j "$ARCHIVE" "$IMAGE"
	unzip -tq "$ARCHIVE"
	unzip -p "$ARCHIVE" Image.gz-dtb | cmp - "$IMAGE"
	mv -f "$ARCHIVE" "$PACKAGE"
	echo "Packaged: $PACKAGE"
else
	echo "No AnyKernel template found at $TEMPLATE; set ANYKERNEL_TEMPLATE to a folder or ZIP."
fi
