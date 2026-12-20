# MOI3 Inspector

Independent, open-source diagnostics and observability research for Volkswagen Group infotainment, initially focusing on CUPRA Leon KL and the LG MOI3 / MIB3 family.

**Status: early research. No supported in-vehicle installation yet.** The current scaffold validates synthetic diagnostic records on a development computer. Hardware, firmware, execution permissions and USB support must be verified per unit.

## Milestone 1

Milestone 1 records one local userspace HMI bench. Launch helpers live in the [userspace HMI bench](emulator/hmi-userspace/README.md). Facts, known limits, decisions and hypotheses from that bench are in [Progress](docs/progress.md).

The image below is a local bench capture. It is not a vehicle compatibility claim.

![Local userspace HMI bench window moi3-hmi-gl showing the trip view](docs/media/milestone-1-hmi.png)

Visible in this capture: window title `moi3-hmi-gl`, clock `0:26`, climate bar `21.0°C`, `CLIMA` and `AUTO`, and the trip view with `Since start`, `Long-term`, and `Since refuel`. No VIN is visible.

### Facts

- This repository contains the local userspace HMI bench sources merged in [pull request 3](https://github.com/Najsar/moi3-inspector/pull/3).
- One published screenshot shows the local bench window described above.

### Limits

- Firmware, `system.img`, unpacked OEM trees, logs, and other captures stay outside Git.
- This capture shows one local bench window. It does not document a vehicle installation.
- A visible HMI window on this bench does not establish vehicle compatibility.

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
