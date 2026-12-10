# Proposed architecture

Go agent with read-only collectors, session timestamps, bounded storage, incident correlation and a local authenticated HTTP API. A future React/Vite dashboard may be embedded using go:embed. Laptop tooling is optional; the agent should record offline. The current CLI is only a fixture validator.

Proposed storage: removable USB, segmented JSONL, bounded queue, rotating files, atomic manifests, export and recovery tests. Pilot budget: 100 MB, 7 days, sampling at 5–10 seconds. All performance budgets are targets, not measurements.

Record envelope: schema_version, session_id, boot_id, seq, ts_utc, monotonic_ms, source, type, payload. Sequence and monotonic clock provide ordering when wall-clock time changes. Missing observations must be explicitly recorded. Future API: GET health, sessions, metrics, logs, incidents, exports. No generic command execution. Network disabled by default.

Target ABI, kernel, writable mounts, lifecycle and graphics stack remain unverified. QEMU userspace tests cannot establish vehicle compatibility.
