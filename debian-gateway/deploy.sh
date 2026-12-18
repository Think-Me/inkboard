#!/bin/sh
# 一键部署 Debian 蓝牙网关到 nas-lcy（改完代码跑这个即可）
# 用法: ./deploy.sh [ssh-host]   默认 nas-lcy
set -e
export PATH=/usr/local/go/bin:$PATH

HOST=${1:-nas-lcy}
REMOTE_DIR=/usr/local/gateway
BIN=inktag-gateway-linux-amd64
HERE=$(cd "$(dirname "$0")" && pwd)
cd "$HERE"

echo "== 1/6 编译 (linux/amd64, static) =="
CGO_ENABLED=0 GOOS=linux GOARCH=amd64 go build -trimpath -ldflags="-s -w" -o "$BIN" .

echo "== 2/6 校验 SSH 连通 =="
ssh -o ConnectTimeout=8 -o BatchMode=yes "$HOST" "echo SSH_OK" >/dev/null

echo "== 3/6 停远程服务（避免 Text file busy）=="
ssh "$HOST" "systemctl stop inktag-gateway" 2>/dev/null || true

echo "== 4/6 上传二进制 =="
if ! scp -o BatchMode=yes "$BIN" "$HOST:$REMOTE_DIR/inktag-gateway"; then
  echo "上传失败！尝试恢复服务..."
  ssh "$HOST" "systemctl start inktag-gateway" 2>/dev/null || true
  exit 1
fi

echo "== 5/6 启动服务 =="
ssh "$HOST" "systemctl start inktag-gateway"

echo "== 6/6 验证（等待 BLE 连接 + 心跳）=="
sleep 14
ssh "$HOST" "
  echo '服务状态: '\$(systemctl is-active inktag-gateway)
  echo '启动日志:'
  journalctl -u inktag-gateway -n 8 --no-pager | grep -E 'gw=|connected|HELLO|screen|registered|ready' | tail -6
"
echo ""
echo "== 完成 =="
echo "实时日志: ssh $HOST 'journalctl -u inktag-gateway -f'"
