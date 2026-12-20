# MOI3 Inspector

Independent, open-source diagnostics and observability research for Volkswagen Group infotainment, initially focusing on CUPRA Leon KL and the LG MOI3 / MIB3 family.

**Status: early research. No supported in-vehicle installation yet.** The current scaffold validates synthetic diagnostic records on a development computer. Hardware, firmware, execution permissions and USB support must be verified per unit.

## Milestone 1

Milestone 1 is a local userspace HMI bench. On this development computer the bench boots the OEM HMI in userspace, opens one window, reaches the home screen, and accepts pointer interaction. The status clock runs after launch, and the climate bar shows the front temperature supplied by the local HVAC registry. Launch helpers are in the [userspace HMI bench](emulator/hmi-userspace/README.md). Facts, known limits, decisions and hypotheses from that bench are in [Progress](docs/progress.md).

The screenshot illustrates that bench run. These results come from this computer only. Vehicle compatibility remains unestablished.

![Userspace HMI bench running the OEM HMI on a development computer](docs/media/milestone-1-hmi.png)

### Facts

- The userspace HMI bench boots the OEM HMI on this development computer with `qemu-aarch64`, a read-only system image, and local shims. The vendor kernel is not booted.
- The HMI opens one visible window, reaches the home screen, and accepts window pointer input.
- The drawn status clock matches Europe/Warsaw local time and updates after launch.
- The climate bar shows `21.0°C` after the local HVAC registry supplies the front temperature and the front-row system-activation switch.

### Limits

- Firmware, `system.img`, unpacked OEM trees, logs, and other captures stay outside Git.
- The center home tile still reports that the function is unavailable. On this bench that tile is car controls.
- The multimedia tile stays on `Please wait...`.
- An early `qemu-aarch64` SIGSEGV is intermittent on this bench.
- Several vehicle DSI services are not synthesized. Missing services are a bench limit.
- Display size, touch, clock, and climate observations come from this userspace bench only.

## Goals
- Diagnose black screens, slow startup, sleep/wake failures and performance regressions.
- Autonomous read-only collection, bounded USB storage, session history and offline export.
- Local dashboard and optional development tooling.
- Evidence-based incident reports and responsible disclosure.

Experimental HMI, cameras, vehicle telemetry and DSP integration are future research, not supported features.

## Development
Install the Go version specified in `go.mod`, then:
```sh
go test ./...
go run ./cmd/inspector -input fixtures/session.jsonl
make build-arm64
```

The ARM64 build is a development artifact, **not an installation package**. Do not execute it on a vehicle without a verified supported execution path, rollback plan and stationary tests.

## Documentation
- [ARM64 emulation](emulator/README.md)
- [Userspace HMI bench](emulator/hmi-userspace/README.md)
- [Progress](docs/progress.md)
- [Architecture](docs/architecture.md)
- [Research and compatibility](research/README.md)
- [Roadmap](docs/roadmap.md)
- [Contributing](CONTRIBUTING.md)
- [Security](SECURITY.md)

Independent project, not affiliated with CUPRA, SEAT, Volkswagen or LG. Do not upload proprietary firmware, personal data, raw vehicle logs or credentials. See LICENSE.
