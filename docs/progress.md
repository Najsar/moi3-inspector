# Progress

Status date: 2026-12-20. This note records one local userspace bench. It is not a vehicle compatibility claim.

## Facts

- The repository checkout used for this update is `Najsar/moi3-inspector`.
- A userspace HMI bench was run with `qemu-aarch64`, a read-only `system.img` mount, and local shims. The vendor kernel was not booted.
- On that bench the HMI opened one visible window, reached the home screen, and accepted window pointer input.
- The drawn status clock matched Europe/Warsaw local time and updated after launch.
- The heartbeat date matched the bench date after the synthetic clock sent the year as an offset from 2000.
- The climate bar showed `21.0°C` after the local HVAC registry supplied the front temperature and the front-row system-activation switch.
- The climate home tile left the not-ready view and showed air-conditioning controls.

## Known limits

- Firmware, `system.img`, unpacked OEM trees, logs, and captures stay outside Git.
- The center home tile still showed that the function is unavailable. On the bench that tile was the car-controls tile, not the climate tile. Car-controls functions logged as unavailable.
- The multimedia tile stayed on `Please wait...`.
- An early `qemu-aarch64` SIGSEGV was intermittent on this bench.
- Several vehicle DSI services were not synthesized. Missing services are a bench limit, not evidence about a vehicle.
- Display size, touch, clock, and climate observations come from this userspace bench only.

## Decisions

- Keep the system image read-only and keep proprietary firmware out of the repository.
- Use local synthetic DSI and RSI replies only for services the HMI already requested on this bench.
- Do not treat a successful userspace window as proof that the same image runs on a vehicle.

## Hypotheses

- The car-controls tile stays unavailable because no car-controls function became available before its empty-tile timer expired. That has not been confirmed by supplying those functions.
- The multimedia tile may be waiting on a media service that this bench does not provide. That cause is not confirmed.
