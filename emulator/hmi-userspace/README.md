# Userspace HMI bench

This directory contains the local launch helpers, GL/EGL shims, and synthetic DSI/RSI services used to open the HMI window under `qemu-aarch64`.

Firmware, `system.img`, unpacked OEM trees, NME libraries, logs, and other captures are not part of this repository. Supply those from a lawful local copy. Do not commit them. The one published screenshot of the local bench run is [`docs/media/milestone-1-hmi.png`](../../docs/media/milestone-1-hmi.png).

## Bench result

On this development computer the userspace bench boots the OEM HMI, opens one window, reaches the home screen, and accepts pointer interaction. The status clock runs after launch, and the climate bar shows the front temperature supplied by the local HVAC registry. The screenshot illustrates that run. These results come from this computer only. Vehicle compatibility remains unestablished.

![Userspace HMI bench running the OEM HMI on a development computer](../../docs/media/milestone-1-hmi.png)

Facts and remaining limits: [progress](../../docs/progress.md).

## Build

```sh
make -C emulator/hmi-userspace
```

The guest libraries need `aarch64-linux-gnu-gcc`. The host window needs EGL, GLES, and X11 development files.

## Launch

The system root must already be available read-only. This script does not mount or modify `system.img`.

```sh
MOI3_SYSROOT=/path/to/read-only-sysroot \
MOI3_HMI=/path/to/unpacked-hmi \
MOI3_APP_RW=/path/to/app-rw-overlay \
emulator/hmi-userspace/launch.sh
```

`MOI3_HMI` is the local HMI extract root that contains `hmi/runHMI.sh`. `MOI3_APP_RW` must already contain the NME libraries required by that extract. The launcher binds a qemu Java wrapper over the vendor JVM path and runs the vendor `hmi/runHMI.sh`. That vendor script is not copied into Git. The sysfs bind list matches the host used for this bench.

The local RSI registry listens on `127.0.0.1:8443` and serves placeholder HVAC values only. Synthetic DSI replies cover the services this bench already requested, plus keypanel and display management. There is no vehicle connection.

## Limits

See [progress](../../docs/progress.md). A visible HMI window on this bench does not establish vehicle compatibility.
