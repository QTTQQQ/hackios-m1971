#!/bin/bash
# Build Linux's ath10k for WCN3990 (SNOC, controlled by WLFW on MPSS) on HackiOS's official
# kernel/lx layer. Uses the exact Linux (7.0.14) and FreeBSD (15.1) releases, LinuxKPI patches
# and kernel/lx/src/{lx_base,lx_80211,lx_wpa}.c of kernel/lx/build.sh, with our own bus/platform
# glue in kernel/lx-ath10k/src/host.c instead of ath11k's lx_bus.c.
#
# Link the resulting ath10k.o with DARWIN_WIFI_OBJECT in kernel/build.sh.
set -e
VERSION=7.0.14
SHA256=de9999b784d2293f00d39c62d8f92a08ab8a54bc4e80ffd250a0c09cb07a0f98
ROOT=$(cd "$(dirname "$(readlink -f "$0")")/../.." && pwd)
source "$ROOT/kernel/env.sh"
# Allow overriding the output directory without touching the shared ath11k object.
OUT_BASE=${ATH10K_OUT_DIR:-$XNUDEPS/build/ath10k}
B=$OUT_BASE
ATH=drivers/net/wireless/ath
mkdir -p "$B" "$B/cache"

fetch() { # archive url sha256
	local file=$1 url=$2 sha=$3
	if [ ! -f "$B/$file" ]; then
		if [ -f "$XNUDEPS/build/ath11k/$file" ] && echo "$sha  $XNUDEPS/build/ath11k/$file" | sha256sum -c --quiet; then
			cp "$XNUDEPS/build/ath11k/$file" "$B/$file"
		else
			mkdir -p "$B/cache"
			curl -sL --fail -o "$B/cache/$file" "$url"
			echo "$sha  $B/cache/$file" | sha256sum -c --quiet
			mv "$B/cache/$file" "$B/$file"
		fi
	fi
	echo "$sha  $B/$file" | sha256sum -c --quiet
}

# 1. Linux ath10k sources + shared ath/regd.c (checked licences, pristine)
SNOC_PATCH="$ROOT/kernel/lx-ath10k/patches/hackios-snoc.patch"
RELEASE="$VERSION $SHA256 $(sha256sum "$SNOC_PATCH" | cut -d' ' -f1)"
if [ "$(cat "$B/src-ath10k/.release" 2>/dev/null)" != "$RELEASE" ]; then
	fetch linux-$VERSION.tar.xz https://cdn.kernel.org/pub/linux/kernel/v${VERSION%%.*}.x/linux-$VERSION.tar.xz "$SHA256"
	rm -rf "$B/unpacked" "$B/src-ath10k"
	mkdir "$B/unpacked"
	tar xJf "$B/linux-$VERSION.tar.xz" -C "$B/unpacked" --strip-components=5 \
		linux-$VERSION/$ATH/ath10k \
		linux-$VERSION/$ATH/regd.c linux-$VERSION/$ATH/regd.h linux-$VERSION/$ATH/regd_common.h \
		linux-$VERSION/$ATH/ath.h linux-$VERSION/$ATH/dfs_pattern_detector.h linux-$VERSION/$ATH/spectral_common.h
	for f in "$B/unpacked/ath10k"/*.[ch]; do
		[ -f "$f" ] || continue
		case "$(head -8 "$f")" in
		*"SPDX-License-Identifier: BSD-3-Clause-Clear"*|*"Permission to use, copy, modify, and/or distribute this software"*|*"SPDX-License-Identifier: ISC"*) ;;
		*) echo "lx-ath10k: $f licence not checked-compatible" >&2; exit 1 ;;
		esac
	done
	mkdir "$B/src-ath10k"
	mv "$B/unpacked/ath10k" "$B/src-ath10k/ath10k"
	mv "$B/unpacked"/*.[ch] "$B/src-ath10k/"
	rm -rf "$B/unpacked"
	patch --batch --fuzz=0 -d "$B/src-ath10k" -p1 < "$SNOC_PATCH"
	echo "$RELEASE" > "$B/src-ath10k/.release"
fi

# 2. FreeBSD LinuxKPI headers with the official kernel/lx patches
FREEBSD=15.1
FREEBSD_SHA256=cf5762da53fd52e1eaf0f9ceee9bf58cbe314c821031d0d9ffa76823185a89e1
FSYS="compat/linuxkpi sys arm64/include net net80211 netinet netinet6 vm kern tools libkern ddb
	security fs/pseudofs crypto opencrypto geom bsm isa cam rpc xdr x86/include ofed/include
	dev/pci dev/ofw dev/fdt dev/acpica dev/usb dev/iicbus dev/backlight
	contrib/ck/include contrib/dev/acpica/include contrib/libnv"
PATCHES=$(cat "$ROOT/kernel/lx/patches"/*.patch | sha256sum | cut -d' ' -f1)
if [ "$(cat "$B/freebsd/.release" 2>/dev/null)" != "$FREEBSD $FREEBSD_SHA256 $PATCHES" ]; then
	fetch freebsd-$FREEBSD-src.txz https://download.freebsd.org/releases/amd64/$FREEBSD-RELEASE/src.txz "$FREEBSD_SHA256"
	rm -rf "$B/freebsd"
	mkdir "$B/freebsd"
	tar xJf "$B/freebsd-$FREEBSD-src.txz" -C "$B/freebsd" --strip-components=2 usr/src/COPYRIGHT \
		$(for d in $FSYS; do echo usr/src/sys/$d; done)
	for p in "$ROOT/kernel/lx/patches"/*.patch; do
		[ -f "$p" ] && patch -s --no-backup-if-mismatch -d "$B/freebsd" -p1 < "$p"
	done
	echo "$FREEBSD $FREEBSD_SHA256 $PATCHES" > "$B/freebsd/.release"
fi
S=$B/freebsd/sys
mkdir -p "$B/gen"
(
	cd "$B/gen"
	[ -e machine ] || ln -s "$S/arm64/include" machine
	for m in kern/device_if.m kern/bus_if.m dev/pci/pci_if.m dev/pci/pci_iov_if.m dev/pci/pcib_if.m \
		dev/iicbus/iicbus_if.m dev/iicbus/iicbb_if.m dev/backlight/backlight_if.m dev/usb/usb_if.m \
		dev/ofw/ofw_bus_if.m; do
		awk -f "$S/tools/makeobjops.awk" "$S/$m" -h
	done
	for o in h p q; do awk -f "$S/tools/vnode_if.awk" "$S/kern/vnode_if.src" -$o; done
	for o in $(grep -rhoE "opt_[a-z0-9_]+\.h" "$S" | sort -u) lkpi_iic_if.h; do : > "$o"; done
	printf '#define INET 1\n#define INET6 1\n' > opt_inet.h
	printf '#define INET6 1\n' > opt_inet6.h
	printf '#define SMP 1\n' > opt_global.h
	printf '#define CONFIG_ACPI 0\n' > opt_acpi.h
)

CC=${XNU_CLANG_DIR:-/usr/lib/llvm-20/bin}/clang
[ -x "$CC" ] || CC=clang
LD=$XNUDEPS/host/bin/ld64
SDK=$THEOS/sdks/iPhoneOS16.5.sdk
export IPHONEOS_DEPLOYMENT_TARGET=16.5
CFLAGS="-target arm64-apple-ios16.5 -isysroot $SDK -mkernel -mgeneral-regs-only -fno-builtin -fno-common -ffreestanding -fno-strict-aliasing
	-funsigned-char -nostdinc -std=gnu17 -O2 -g -w -D__FreeBSD__=15 -D_KERNEL -DKLD_MODULE -DHAVE_KERNEL_OPTION_HEADERS
	-include $B/gen/opt_global.h -DLINUXKPI_VERSION=70000 -U__APPLE__"
W=$ROOT/kernel/lx
WA=$ROOT/kernel/lx-ath10k
XNUH=$XNU_SRC/bsd
CFLAGS="$CFLAGS -I$WA/include -I$W/include -I$W/src -I$B/src-ath10k -I$B/src-ath10k/ath10k -I$B/src-ath10k/regd.c -I$B/gen -I$S
	-I$S/contrib/ck/include -I$S/compat/linuxkpi/common/include -I$S/compat/linuxkpi/dummy/include
	-include $S/compat/linuxkpi/common/include/linux/kconfig.h"
CFLAGS="$CFLAGS -include $W/include/lx_prelude.h -include $WA/include/ath10k_prelude.h"

CFLAGS="$CFLAGS -include $WA/include/lx_printk_redirect.h"
CFLAGS="$CFLAGS -DLX_SNOC_TZ_MSA -DCONFIG_ATH10K_SNOC -DCONFIG_ATH10K_DEBUG -DKBUILD_MODNAME=\"ath10k\""
CFLAGS="$CFLAGS -DLX_DARWIN_LX_H=\"$XNUH/sys/board/lx.h\" -DLX_DARWIN_QMI_H=\"$XNUH/sys/board/qmi.h\""

mkdir -p "$B/obj" "$B/out"
DRIVER="core ce hw htc htt htt_rx htt_tx mac wmi wmi-tlv bmi p2p swap txrx snoc qmi qmi_wlfw_v01 debug"
jobs_list=()
for f in $DRIVER; do jobs_list+=("$B/src-ath10k/ath10k/$f.c:$B/obj/ath10k_$f.o"); done
jobs_list+=("$B/src-ath10k/regd.c:$B/obj/regd.o")
jobs_list+=("$WA/src/host.c:$B/obj/lx_host.o")
for f in lx_base lx_80211 lx_wpa; do jobs_list+=("$W/src/$f.c:$B/obj/lx_$f.o"); done
# FreeBSD's crc32_raw() references a single external table.
python3 - "$B/gen/crc32table.c" <<'PYEOF'
import sys
with open(sys.argv[1], "w") as table:
    print("const unsigned int crc32_tab[256] = {", file=table)
    for value in range(256):
        for _ in range(8):
            value = (value >> 1) ^ (0xedb88320 if value & 1 else 0)
        print(f"  {value:#010x}u,", file=table)
    print("};", file=table)
PYEOF
jobs_list+=("$B/gen/crc32table.c:$B/obj/crc32.o")
echo "lx-ath10k: compiling ${#jobs_list[@]} units with $CC"
PIDS=()
for entry in "${jobs_list[@]}"; do
	src="${entry%%:*}"; obj="${entry##*:}"
	"$CC" $CFLAGS -MMD -MF "$obj.d" -c "$src" -o "$obj" 2> "$obj.err" &
	PIDS+=($!)
done
bad=0
for i in "${!PIDS[@]}"; do
	if ! wait "${PIDS[$i]}"; then
		cat "${jobs_list[$i]##*:}.err" >&2
		bad=1
	fi
done
[ "$bad" -eq 0 ] || exit 1
OBJECTS=()
for entry in "${jobs_list[@]}"; do OBJECTS+=("${entry##*:}"); done
"$LD" -r -arch arm64 "${OBJECTS[@]}" -o "$B/out/all.o"
NM=${XNU_CLANG_DIR:-/usr/lib/llvm-20/bin}/llvm-nm
"$NM" -u --format=just-symbols "$B/out/all.o" | sed 's/^_//' | sort -u > "$B/out/undefined.txt"
cat "$B/out/undefined.txt"
KERNEL="memcmp memcpy memmove memset strcmp strncmp strlen strnlen strchr strrchr strlcpy strlcat bzero snprintf vsnprintf __stack_chk_fail __stack_chk_guard printf panic read_random"
missing=0
for s in $(cat "$B/out/undefined.txt"); do
	case " $KERNEL " in *" $s "*) continue ;; esac
	case "$s" in lx_os_*|qmi_*|darwin_qmi_*|darwin_wcn3990_*|qmi_response_type_v01_ei|qmi_send_request|darwin_mpss_qrtr|darwin_qmi_connect|section$*) continue ;; esac
	echo "lx-ath10k: UNDEFINED $s" >&2
	missing=1
done
[ "$missing" -eq 0 ] || exit 1

printf '_lx_prepare\n_lx_start\n_lx_stop\n_lx_transmit\n_lx_station_country\n' > "$B/out/exported.txt"
"$LD" -r -arch arm64 -exported_symbols_list "$B/out/exported.txt" "$B/out/all.o" -o "$B/out/ath10k.o"
echo "lx-ath10k: wrote $B/out/ath10k.o ($(stat -c%s "$B/out/ath10k.o") bytes)"
