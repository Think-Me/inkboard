#!/bin/sh
# 编译 Debian/Linux 静态二进制（纯 Go，go-ble 原生 HCI 后端，无需 CGO）
set -e
export PATH=/usr/local/go/bin:$PATH

echo "== go test (纯逻辑包，跨平台可跑) =="
go test ./protocol ./render
echo "== go vet (纯逻辑包，跨平台可跑) =="
go vet ./protocol ./render ./config ./mqtt
echo "== build linux/amd64 (static, CGO off) =="
CGO_ENABLED=0 GOOS=linux GOARCH=amd64 go build -trimpath -ldflags="-s -w" -o inktag-gateway-linux-amd64 .
echo "== build linux/arm64 (static, CGO off) =="
CGO_ENABLED=0 GOOS=linux GOARCH=arm64 go build -trimpath -ldflags="-s -w" -o inktag-gateway-linux-arm64 .
echo "done:"
ls -lh inktag-gateway-linux-amd64 inktag-gateway-linux-arm64
