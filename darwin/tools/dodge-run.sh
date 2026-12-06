#!/bin/bash
# One-shot launcher for the OnePlus 13 (dodge) iOS 26.6.2 (23G90) CI artifact.
# Packs payload.bin via mkpayload.py (kernel + root26-darwin.apfs + combined.bin),
# boots dodge-boot.img into xnuloader if needed, stages system26-prune.apfs and
# payload.bin, and starts XNU with `oem run`.
set -euo pipefail

HERE=$(cd "$(dirname "$0")" && pwd)
cd "$HERE"

usage() {
	cat <<'EOF'
Usage: ./run.sh [--payload-only | --no-ramdisk | --log [FILE]]

Options:
  --payload-only  Build ./payload.bin, verify XNUP header, and exit (no USB).
  --no-ramdisk    Skip `oem ramdisk` and staging system26-prune.apfs.
  --log [FILE]    Dump xnuloader log (`oem logdump`) to FILE (default: ios26_run.log).
  -h, --help      Show this help.

Environment:
  FASTBOOT        Path to fastboot binary (auto-detected if unset).
  SECS            loader_return_after timeout in seconds (default: 300).
  EXTRA_CMDLINE   Extra boot-args appended before `-v`.
EOF
}

find_fastboot() {
	if [ -n "${FASTBOOT:-}" ] && [ -x "$FASTBOOT" ]; then
		printf '%s\n' "$FASTBOOT"
		return 0
	fi
	local cand
	for cand in "$HERE/fastboot" "$HERE/platform-tools/fastboot"; do
		if [ -x "$cand" ]; then
			printf '%s\n' "$cand"
			return 0
		fi
	done
	command -v fastboot 2>/dev/null || return 1
}

is_xnuloader() {
	local fb=$1
	"$fb" getvar product 2>&1 | grep -q 'xnuloader'
}

build_payload() {
	local f cmdline epoch
	for f in mach.development.bcm2837 root26-darwin.apfs combined.bin mkpayload.py; do
		[ -s "$f" ] || { echo "run.sh: missing required file: $HERE/$f" >&2; exit 1; }
	done
	epoch=$(date +%s)
	cmdline="rd=md0 hv_wdt_pet=1 loader_return_after=${SECS:-300} epoch=${epoch} cpus=8 gpu=0 touchscreen=1 buttons=1 buttons_swap=1 haptic=4 haptic_tap_ms=9 slider=1 slider_power=1 cpufreq=0 wifi=1 adsp=0 batt_dsp=4 batt_dsp_wait=0 sound=0 cam=0 var_apfs=1 launchd_unsecure_cache=1 sb_delay=8 backlight=2"
	if [ -n "${EXTRA_CMDLINE:-}" ]; then
		cmdline="$cmdline $EXTRA_CMDLINE"
	fi
	cmdline="$cmdline -v"

	python3 ./mkpayload.py -o ./payload.bin \
		kernel=./mach.development.bcm2837 \
		ramdisk=./root26-darwin.apfs \
		wififw=./combined.bin \
		--cmdline "$cmdline"

	python3 -c 'import sys; d = open(sys.argv[1], "rb").read(4); assert d == b"XNUP", f"bad magic: {d!r}"' ./payload.bin
}

mode=run
log_file=ios26_run.log
while [ $# -gt 0 ]; do
	case "$1" in
	--payload-only) mode=payload ;;
	--no-ramdisk) mode=no_ramdisk ;;
	--log)
		mode=log
		if [ $# -gt 1 ] && [ "${2#-}" = "$2" ]; then
			log_file=$2
			shift
		fi
		;;
	-h|--help) usage; exit 0 ;;
	*) echo "run.sh: unknown option: $1" >&2; usage >&2; exit 2 ;;
	esac
	shift
done

if [ "$mode" = payload ]; then
	build_payload
	exit 0
fi

FB=$(find_fastboot) || { echo "run.sh: fastboot not found (set FASTBOOT=/path/to/fastboot)" >&2; exit 1; }

if [ "$mode" = log ]; then
	"$FB" oem logdump
	"$FB" get_staged "$log_file"
	exit 0
fi

[ -s dodge-boot.img ] || { echo "run.sh: missing required file: $HERE/dodge-boot.img" >&2; exit 1; }
if [ "$mode" = run ]; then
	[ -s system26-prune.apfs ] || { echo "run.sh: missing required file: $HERE/system26-prune.apfs" >&2; exit 1; }
fi

build_payload

if ! is_xnuloader "$FB"; then
	echo "Booting xnuloader (dodge-boot.img)..."
	"$FB" boot ./dodge-boot.img
	i=0
	while [ "$i" -lt 45 ]; do
		if is_xnuloader "$FB"; then
			break
		fi
		sleep 1
		i=$((i + 1))
	done
	is_xnuloader "$FB" || { echo "run.sh: timed out waiting for xnuloader" >&2; exit 1; }
fi

if [ "$mode" = run ]; then
	"$FB" oem ramdisk
	"$FB" stage ./system26-prune.apfs
fi
"$FB" stage ./payload.bin
"$FB" oem run
