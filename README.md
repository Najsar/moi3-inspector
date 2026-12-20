# MOI3 Inspector

Independent, open-source diagnostics and observability research for Volkswagen Group infotainment, initially focusing on CUPRA Leon KL and the LG MOI3 / MIB3 family.

**Status: early research. No supported in-vehicle installation yet.** The current scaffold validates synthetic diagnostic records on a development computer. Hardware, firmware, execution permissions and USB support must be verified per unit.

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
