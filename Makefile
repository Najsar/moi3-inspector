.PHONY: test build-arm64 emulator-install emulator-start emulator-test
QEMU ?= qemu-aarch64
FIXTURE ?= fixtures/session.jsonl

test:
	go test ./...
build-arm64:
	mkdir -p dist
	CGO_ENABLED=0 GOOS=linux GOARCH=arm64 go build -trimpath -o dist/inspector-linux-arm64 ./cmd/inspector

# Debian/Ubuntu/Zorin OS; explicit opt-in package installation.
emulator-install:
	@if command -v $(QEMU) >/dev/null 2>&1; then $(QEMU) --version; else sudo apt-get update && sudo apt-get install -y --no-install-recommends qemu-user; fi

emulator-start: build-arm64
	@command -v $(QEMU) >/dev/null 2>&1 || { echo 'Run make emulator-install first'; exit 1; }
	$(QEMU) ./dist/inspector-linux-arm64 -input "$(FIXTURE)"

emulator-test: emulator-start
