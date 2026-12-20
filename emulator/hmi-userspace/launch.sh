#!/bin/sh
# Local userspace HMI bench. Reads a lawfully obtained firmware tree.
# Does not write system.img, does not connect to a vehicle, and does not download firmware.
set -eu

HERE=$(CDPATH= cd -- "$(dirname "$0")" && pwd)
MOI3_SYSROOT=${MOI3_SYSROOT:?set MOI3_SYSROOT to the read-only system root}
MOI3_HMI=${MOI3_HMI:?set MOI3_HMI to the unpacked HMI tree}
MOI3_APP_RW=${MOI3_APP_RW:?set MOI3_APP_RW to a writable app_rw overlay that already contains libNme*.so}
MOI3_WORK=${MOI3_WORK:-$HERE/build/work}
MOI3_BUILD=${MOI3_BUILD:-$HERE/build}
DISPLAY=${DISPLAY:-:1}
WAYLAND_DISPLAY=${WAYLAND_DISPLAY:-moi3-wl}

need() {
	command -v "$1" >/dev/null 2>&1 || { echo "missing command: $1" >&2; exit 1; }
}

need bwrap
need qemu-aarch64
need python3
need weston

test -r "$MOI3_SYSROOT/lge/hmi/jvm/bin/java" || { echo "system root is missing the vendor JVM" >&2; exit 1; }
test -r "$MOI3_HMI/hmi/runHMI.sh" || { echo "HMI tree is missing hmi/runHMI.sh" >&2; exit 1; }
test -r "$MOI3_HMI/hmi/config/threads.properties" || { echo "HMI tree is missing hmi/config/threads.properties" >&2; exit 1; }
if [ -d "$MOI3_SYSROOT/var/lib/nav" ] && [ ! -d "$MOI3_SYSROOT/var/lib/nav/coredump" ]; then
	echo "warning: read-only system root has no /var/lib/nav/coredump" >&2
fi
test -r "$MOI3_APP_RW/lib64/libNmeSDK.so" || { echo "app_rw overlay is missing libNmeSDK.so" >&2; exit 1; }

if [ ! -x "$MOI3_BUILD/gl-host" ] || [ ! -f "$MOI3_BUILD/libdsi-synth.so" ]; then
	make -C "$HERE"
fi

mkdir -p "$MOI3_WORK/bwrap-root" "$MOI3_WORK/data" "$MOI3_WORK/tmp" "$MOI3_WORK/guest-sys/devices/soc/soc:common_gpio_default"
printf '0x2\n' > "$MOI3_WORK/guest-sys/devices/soc/soc:common_gpio_default/display_id"

# The vendor threads file stays outside Git. The bench only raises the RSI pool size.
awk '
	$1 == "rsi.thread.poolsize" { print "rsi.thread.poolsize = 32"; next }
	{ print }
' "$MOI3_HMI/hmi/config/threads.properties" > "$MOI3_WORK/threads.properties"

export MOI3_GL_SOCK="$MOI3_BUILD/gl.sock"
export MOI3_TOUCH_SOCK="$MOI3_BUILD/touch.sock"
export MOI3_SYSROOT

if [ ! -S "${XDG_RUNTIME_DIR:-/run/user/$(id -u)}/$WAYLAND_DISPLAY" ]; then
	mkdir -p "${XDG_RUNTIME_DIR:-/run/user/$(id -u)}"
	weston --backend=headless-backend.so --renderer=pixman --shell=ivi-shell.so \
		--socket="$WAYLAND_DISPLAY" --idle-time=0 \
		>"$MOI3_WORK/weston.log" 2>&1 &
	sleep 1
fi

if ! python3 -c 'import socket; s=socket.socket(); s.settimeout(0.2); s.connect(("127.0.0.1", 8443))' 2>/dev/null; then
	python3 "$HERE/rsi/rsi-registry.py" >"$MOI3_WORK/rsi-registry.log" 2>&1 &
	sleep 0.3
fi

if [ ! -S "$MOI3_GL_SOCK" ]; then
	(
		cd "$MOI3_BUILD"
		DISPLAY="$DISPLAY" ./gl-host
	) >"$MOI3_WORK/gl-host.log" 2>&1 &
	sleep 0.3
fi

# Bind the qemu Java wrapper over the vendor JVM path. The vendor runHMI.sh is not copied into Git.
LOG="$MOI3_WORK/hmi-launch.log"
: > "$LOG"

bwrap \
	--bind "$MOI3_WORK/bwrap-root" / \
	--ro-bind /usr /usr \
	--ro-bind /bin /bin \
	--ro-bind /sbin /sbin \
	--ro-bind /lib /lib \
	--ro-bind /lib64 /lib64 \
	--ro-bind "$MOI3_SYSROOT/usr/lib64" /usr/lib64 \
	--ro-bind "$MOI3_SYSROOT/lge" /lge \
	--ro-bind "$HERE/bin/java" /lge/hmi/jvm/bin/java \
	--bind "$MOI3_APP_RW" /lge/app_rw \
	--ro-bind "$MOI3_BUILD" /lge-gl \
	--ro-bind "$MOI3_HMI" /vw \
	--ro-bind "$MOI3_WORK/threads.properties" /vw/hmi/config/threads.properties \
	--ro-bind "$MOI3_SYSROOT/var" /var \
	--ro-bind "$MOI3_SYSROOT/etc" /etc \
	--bind "$MOI3_WORK/data" /data \
	--bind "$MOI3_WORK/tmp" /tmp \
	--dev /dev \
	--bind /dev/shm /dev/shm \
	--proc /proc \
	--bind "$MOI3_WORK/guest-sys" /sys \
	--ro-bind /sys/block /sys/block \
	--ro-bind /sys/bus /sys/bus \
	--ro-bind /sys/class /sys/class \
	--ro-bind /sys/dev /sys/dev \
	--ro-bind /sys/firmware /sys/firmware \
	--ro-bind /sys/fs /sys/fs \
	--ro-bind /sys/hypervisor /sys/hypervisor \
	--ro-bind /sys/kernel /sys/kernel \
	--ro-bind /sys/module /sys/module \
	--ro-bind /sys/power /sys/power \
	--ro-bind /sys/devices/LNXSYSTM:00 /sys/devices/LNXSYSTM:00 \
	--ro-bind /sys/devices/breakpoint /sys/devices/breakpoint \
	--ro-bind /sys/devices/cpu_atom /sys/devices/cpu_atom \
	--ro-bind /sys/devices/cpu_core /sys/devices/cpu_core \
	--ro-bind /sys/devices/cstate_core /sys/devices/cstate_core \
	--ro-bind /sys/devices/cstate_pkg /sys/devices/cstate_pkg \
	--ro-bind /sys/devices/faux /sys/devices/faux \
	--ro-bind /sys/devices/intel_bts /sys/devices/intel_bts \
	--ro-bind /sys/devices/intel_pt /sys/devices/intel_pt \
	--ro-bind /sys/devices/isa /sys/devices/isa \
	--ro-bind /sys/devices/kprobe /sys/devices/kprobe \
	--ro-bind /sys/devices/msr /sys/devices/msr \
	--ro-bind /sys/devices/pci0000:00 /sys/devices/pci0000:00 \
	--ro-bind /sys/devices/platform /sys/devices/platform \
	--ro-bind /sys/devices/pnp0 /sys/devices/pnp0 \
	--ro-bind /sys/devices/power /sys/devices/power \
	--ro-bind /sys/devices/software /sys/devices/software \
	--ro-bind /sys/devices/system /sys/devices/system \
	--ro-bind /sys/devices/tracepoint /sys/devices/tracepoint \
	--ro-bind /sys/devices/uncore_arb_0 /sys/devices/uncore_arb_0 \
	--ro-bind /sys/devices/uncore_arb_1 /sys/devices/uncore_arb_1 \
	--ro-bind /sys/devices/uncore_cbox_0 /sys/devices/uncore_cbox_0 \
	--ro-bind /sys/devices/uncore_cbox_1 /sys/devices/uncore_cbox_1 \
	--ro-bind /sys/devices/uncore_cbox_10 /sys/devices/uncore_cbox_10 \
	--ro-bind /sys/devices/uncore_cbox_11 /sys/devices/uncore_cbox_11 \
	--ro-bind /sys/devices/uncore_cbox_2 /sys/devices/uncore_cbox_2 \
	--ro-bind /sys/devices/uncore_cbox_3 /sys/devices/uncore_cbox_3 \
	--ro-bind /sys/devices/uncore_cbox_4 /sys/devices/uncore_cbox_4 \
	--ro-bind /sys/devices/uncore_cbox_5 /sys/devices/uncore_cbox_5 \
	--ro-bind /sys/devices/uncore_cbox_6 /sys/devices/uncore_cbox_6 \
	--ro-bind /sys/devices/uncore_cbox_7 /sys/devices/uncore_cbox_7 \
	--ro-bind /sys/devices/uncore_cbox_8 /sys/devices/uncore_cbox_8 \
	--ro-bind /sys/devices/uncore_cbox_9 /sys/devices/uncore_cbox_9 \
	--ro-bind /sys/devices/uncore_clock /sys/devices/uncore_clock \
	--ro-bind /sys/devices/uncore_imc_0 /sys/devices/uncore_imc_0 \
	--ro-bind /sys/devices/uncore_imc_1 /sys/devices/uncore_imc_1 \
	--ro-bind /sys/devices/uncore_imc_free_running_0 /sys/devices/uncore_imc_free_running_0 \
	--ro-bind /sys/devices/uncore_imc_free_running_1 /sys/devices/uncore_imc_free_running_1 \
	--ro-bind /sys/devices/uprobe /sys/devices/uprobe \
	--ro-bind /sys/devices/virtual /sys/devices/virtual \
	--bind "${XDG_RUNTIME_DIR:-/run/user/$(id -u)}" "${XDG_RUNTIME_DIR:-/run/user/$(id -u)}" \
	--chdir /tmp \
	--die-with-parent \
	--setenv LC_ALL C \
	--setenv TZ "${TZ:-Europe/Warsaw}" \
	--setenv LD_PRELOAD /lge-gl/libsigsegv-chain.so:/lge-gl/libdsi-synth.so \
	--setenv VMOPTIONS "-Xint -Dde.vw.mib.rsi.framework.server.port=8443" \
	--setenv XDG_RUNTIME_DIR "${XDG_RUNTIME_DIR:-/run/user/$(id -u)}" \
	--setenv WAYLAND_DISPLAY "$WAYLAND_DISPLAY" \
	--setenv MOI3_GL_SOCK /lge-gl/gl.sock \
	--setenv MOI3_TOUCH_SOCK /lge-gl/touch.sock \
	--setenv HOME /tmp \
	/bin/sh /vw/hmi/runHMI.sh \
	>"$LOG" 2>&1
