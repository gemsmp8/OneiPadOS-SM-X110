#!/system/bin/sh
# Read-only compatibility survey for OneiOS on Samsung Galaxy Tab A9 Wi-Fi (SM-X110).
# Run from adb: adb shell 'sh /sdcard/Download/tab-a9-probe.sh'
# Optional root view: adb shell su -c 'sh /sdcard/Download/tab-a9-probe.sh root'
# Writes a timestamped folder and archive under /sdcard/Download; it does not change device settings.

ROOT_VIEW=${1:-user}
case "$ROOT_VIEW" in user|root) ;; *) echo "usage: $0 [user|root]" >&2; exit 2 ;; esac
STAMP=$(date +%Y%m%d-%H%M%S 2>/dev/null || echo now)
BASE=/sdcard/Download/oneios-tab-a9-probe-$STAMP
mkdir -p "$BASE" || { echo "cannot create $BASE" >&2; exit 1; }
run() { name=$1; shift; { echo "# $*"; "$@" 2>&1; echo "# exit $?"; } > "$BASE/$name.txt"; }

{
  for key in ro.product.model ro.product.device ro.product.board ro.board.platform ro.soc.model ro.soc.manufacturer \
    ro.hardware ro.build.version.release ro.build.version.sdk ro.build.version.oneui ro.build.version.security_patch \
    ro.product.cpu.abilist ro.zygote ro.boot.verifiedbootstate ro.boot.flash.locked; do
    printf '%s=%s\n' "$key" "$(getprop "$key")"
  done
  echo "kernel=$(uname -a)"
  echo "page_size=$(getconf PAGESIZE 2>&1)"
  echo "selinux=$(getenforce 2>&1)"
  echo "identity=$(id 2>&1)"
} > "$BASE/identity.txt" 2>&1

run memory sh -c 'cat /proc/meminfo; echo ---; cat /proc/swaps; echo ---; cat /proc/sys/vm/overcommit_memory /proc/sys/vm/max_map_count 2>&1'
run cpu sh -c 'cat /proc/cpuinfo; echo ---; for c in /sys/devices/system/cpu/cpu[0-9]*; do echo "== $c"; for f in topology/core_id topology/cluster_id cpu_capacity cpufreq/cpuinfo_max_freq regs/identification/midr_el1; do [ -r "$c/$f" ] && echo "$f=$(cat "$c/$f")"; done; done'
run kernel_features sh -c 'grep -E "^Features" /proc/cpuinfo; ls /proc/sys/abi 2>&1; for f in /sys/module/udmabuf/parameters/*; do [ -r "$f" ] && echo "$f=$(cat "$f")"; done; for f in /proc/config.gz /proc/config; do [ -r "$f" ] && echo "config available: $f"; done'
run memory_mapping sh -c 'head -5 /proc/self/maps; echo ---; grep -E "stack|vdso" /proc/self/maps'
run gpu_nodes sh -c 'ls -lZ /dev/mali* /dev/*mali* /dev/dri /dev/dma_heap /dev/udmabuf /dev/kgsl* 2>&1'
run gpu_sysfs sh -c 'for d in /sys/class/misc/mali* /sys/class/devfreq/*gpu* /sys/class/devfreq/*mali* /sys/kernel/debug/mali /sys/class/drm/card*; do [ -e "$d" ] || continue; echo "== $d"; ls -laZ "$d" 2>&1; for f in "$d"/name "$d"/uevent "$d"/device/uevent "$d"/device/modalias "$d"/gpuinfo "$d"/gpu_clock "$d"/cur_freq "$d"/available_frequencies; do [ -r "$f" ] && { echo "-- $f"; head -c 1500 "$f"; echo; }; done; done'
run gpu_vulkan sh -c 'command -v vulkaninfo && vulkaninfo --summary 2>&1; echo ---; ls -lZ /vendor/lib64/hw/vulkan* /vendor/lib64/egl/*mali* /vendor/lib64/libvulkan* 2>&1'
run gpu_drm sh -c 'for d in /sys/class/drm/card* /sys/class/drm/renderD*; do [ -e "$d" ] || continue; echo "== $d"; cat "$d/device/uevent" 2>&1; done'
run display sh -c 'wm size; wm density; dumpsys display 2>&1 | grep -E "DisplayDeviceInfo|supportedModes|mActiveModeId|defaultModeId" | head -30; for d in /sys/class/backlight/*; do [ -d "$d" ] || continue; echo "== $d"; for f in type max_brightness brightness actual_brightness; do [ -r "$d/$f" ] && echo "$f=$(cat "$d/$f")"; done; done'
run input sh -c 'cat /proc/bus/input/devices; echo ---; getevent -lp 2>&1 | head -240'
run storage sh -c 'df -h /data /sdcard; echo ---; ls -lZ /dev/dma_heap /dev/ashmem /dev/memfd 2>&1'
run runtime_limits sh -c 'ulimit -a; echo ---; cat /proc/self/status | grep -E "Cap(Inh|Prm|Eff|Bnd|Amb)|Seccomp|NoNewPrivs|VmPeak|VmRSS|Threads"; echo ---; ls -lZ /dev/binder /dev/vndbinder /dev/hwbinder 2>&1'
run services sh -c 'service list 2>&1 | grep -i -E "vulkan|gpu|graphics|display|surfaceflinger|input|wifi|bluetooth|audio"'

if [ "$ROOT_VIEW" = root ]; then
  su -c 'dmesg 2>&1 | grep -i -E "mali|panfrost|panvk|gpu|dma-buf|udmabuf|selinux|avc: *denied" | tail -250' > "$BASE/root_kernel_gpu_log.txt" 2>&1
  su -c 'ls -lZ /dev/mali* /dev/*mali* /dev/dri /dev/dma_heap /dev/udmabuf 2>&1; echo ---; ls -laZ /sys/kernel/debug 2>&1 | head -80' > "$BASE/root_gpu_access.txt" 2>&1
fi

ARCHIVE=$BASE.tar.gz
tar -czf "$ARCHIVE" -C /sdcard/Download "$(basename "$BASE")" 2>/dev/null || ARCHIVE="(could not archive; files are in $BASE)"
echo "Probe complete: $BASE"
echo "Archive: $ARCHIVE"
echo "Share the archive for review. Sensitive serials, IMEI and account properties are not collected."
