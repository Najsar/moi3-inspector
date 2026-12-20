# Userspace HMI bench

This directory contains the local launch helpers, GL/EGL shims, and synthetic DSI/RSI services used to open the HMI window under `qemu-aarch64`.

Firmware, `system.img`, unpacked OEM trees, NME libraries, logs, and captures are not part of this repository. Supply those from a lawful local copy. Do not commit them.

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
