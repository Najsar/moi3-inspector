# P0: local ARM64 emulation

On Debian/Ubuntu/Zorin with Go and make installed:

```sh
make emulator-install
make emulator-start
make emulator-test
```

The first target installs the distribution QEMU user-mode package if missing (requires sudo). The start target builds the static Linux ARM64 CLI and runs a synthetic fixture through QEMU. It exits after validation; no daemon, VM or vehicle connection. Override `QEMU=qemu-aarch64-static` or `FIXTURE=path/to/synthetic.jsonl` if needed.

## Next stages
- QEMU system ARM64 VM: reproducible pinned guest, systemd, virtual removable storage, reboot/power-loss tests, isolated networking, start/stop/reset targets.
- OEM HMI research: isolated read-only environment with lawfully acquired firmware; no OEM files in Git. See https://github.com/lipedesign/mib3-moi3-lg-research/blob/main/docs/bench-emulation.md (research methodology, not a turnkey emulator).
- Userspace HMI bench sources and limits: [hmi-userspace](hmi-userspace/README.md) and [progress](../docs/progress.md).

User-mode emulates CPU instructions and uses host Linux syscalls; it does not emulate the MOI3 kernel, Qualcomm peripherals, GPU, vehicle buses or OEM services. Do not infer target compatibility from this smoke test.
