# Roadmap

- P0: identify exact hardware and firmware; gather lawful documentation and build compatibility matrix. Bootstrap QEMU ARM64 user-mode smoke tests and a reproducible ARM64 system VM; evaluate isolated OEM HMI research bench.
- P1: offline fixtures, read-only collectors, bounded storage, fault injection, offline viewer, authenticated local API and ARM64 CI.
- P2: confirm a supported execution route, stop conditions, USB and rollback before any stationary vehicle pilot. No unattended startup before lifecycle review.
- P3: investigate startup failures with evidence, RCA and regression tests; report findings to the vendor.
- P4+: separately evaluate optional HMI, telemetry, audio and camera feasibility. No interference with OEM or safety-critical functionality.

A local userspace HMI window has been observed on one bench. That observation is not vehicle compatibility. No vehicle installation is supported today. See [progress](progress.md).
