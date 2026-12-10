.PHONY: test build-arm64
test:
	go test ./...
build-arm64:
	mkdir -p dist
	CGO_ENABLED=0 GOOS=linux GOARCH=arm64 go build -trimpath -o dist/inspector-linux-arm64 ./cmd/inspector
