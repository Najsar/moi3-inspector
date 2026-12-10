# Contributing

Start with synthetic or properly sanitized data. Open an issue describing the problem, firmware/hardware family (without unique identifiers), evidence, expected behavior and proposed test. Use small pull requests, gofmt, go vet and go test. Do not upload OEM firmware or copy third-party code without compatible permissions. Keep any target-specific assumptions explicit. New collectors must be read-only and resource-bounded. Do not perform vehicle-side experiments without a documented safety and rollback review.
