# Agent instructions

Work in small reviewable changes. Treat docs and measurements as evidence, not proof of compatibility with any particular vehicle. Keep facts, hypotheses and decisions distinct. Do not publish VINs, account identifiers, private logs, firmware dumps or secrets.

Default to offline fixtures, least privilege and read-only interfaces. No arbitrary remote shell, CAN writes, bootloader/rootfs modifications, bypassing vehicle protections, automatic OEM restarts or unsafe deployment. Never claim target compatibility without evidence. Vehicle tests require owner approval, stationary conditions, supported access and verified rollback. Preserve OEM camera, audio, warnings, climate and driver assistance.

Run gofmt, go vet and go test; add regression tests. Document limits and assumptions. Use English for public docs and identifiers.
