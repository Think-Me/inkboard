# InkTag Debian 蓝牙网关（Go）

把原 ESP32(BL618) 固件移植成 Go 实现，**运行在 Debian/Linux 上当 BLE 网关**。用 `github.com/go-ble/ble` 的原生 HCI 后端（纯 Go、静态编译，无 CGO）。

架构 = MQTT→BLE 桥：连同一个 MQTT broker，订阅 `gw/{id}/cmd`，把服务端渲染好的 2bpp 画布经 BLE 刷到 ink-tag 墨水屏，回报 `status`/`resp`。`server/`（Go 服务端）保持不变。支持同时连接 2 块屏（2.13寸 250×122 + 4.2寸 400×300），命令按 `dev` 路由。

协议层逐字节对齐原固件 `ink_protocol.c`：HELLO 协商、CRC32、BEGIN/WRITE/COMMIT 分片、2bpp 位序、旋转/镜像。把 FreeRTOS 换成 goroutine、博流私有 BLE 换成 go-ble、Flash 配置换成 `.env`。

## 平台

| 平台 | BLE 后端 | 编译 | 产物 |
|---|---|---|---|
| Linux amd64 / arm64 | go-ble 原生 HCI | 任意机器交叉编译（`CGO_ENABLED=0`） | 纯静态 ELF |

> 仅支持 Debian/Linux。原生 HCI 会独占 hci0，需停掉 bluetoothd（见下）。

## 编译

```sh
chmod +x build.sh && ./build.sh
```

产出 `inktag-gateway-linux-amd64` / `inktag-gateway-linux-arm64`（静态 ELF）。

单独编译：
```sh
CGO_ENABLED=0 GOOS=linux GOARCH=amd64 go build -ldflags="-s -w" -o inktag-gateway-linux-amd64 .
```

## 部署到 Debian

前置：
```sh
sudo apt install bluez
# go-ble 走原生 HCI，需独占适配器：停掉 bluetoothd
sudo systemctl stop bluetooth
sudo systemctl disable bluetooth
```
插好 BLE 4.0+ USB dongle，`hci0` 应存在（`hciconfig` 或 `bluetoothctl list`）。

```sh
sudo mkdir -p /opt/inktag-gw
sudo cp inktag-gateway-linux-amd64 /opt/inktag-gw/inktag-gateway   # ARM 用 arm64 版
sudo chmod +x /opt/inktag-gw/inktag-gateway
sudo cp .env.example /opt/inktag-gw/.env
sudo nano /opt/inktag-gw/.env       # 确认 broker / 账号密码 / GW_ID / BLE 前缀
sudo cp inktag-gateway.service /etc/systemd/system/
sudo systemctl daemon-reload
sudo systemctl enable --now inktag-gateway
sudo journalctl -u inktag-gateway -f
```
> 若不用 systemd 而直接运行，需 `sudo`（原生 HCI 需要 root 权限）。

日志出现 `HELLO frame_size=... write_payload=...` 和 `screen ...` 即握手成功。

## 配置（.env）

```ini
MQTT_BROKER=tcp://your.broker:1883
MQTT_USERNAME=...
MQTT_PASSWORD=...
MQTT_CLIENT_ID=inktag-gw001     # 必须与服务端的 inktag-server 不同
GW_ID=gw001
HEARTBEAT_SEC=5
BLE_NAME_PREFIX=IKT_
MAX_SCREENS=4                    # 多屏上限
RESCAN_SEC=30                    # 周期重扫（发现新屏/断线重连）
```

## 多屏

- 网关扫描并同时连接所有广播名匹配前缀的屏幕（最多 `MAX_SCREENS`），每屏独立协议实例，断线自动重扫。
- 下发命令带 `dev` 字段（屏幕 mac/name）；不带则刷默认屏（第一块），兼容旧客户端。WebUI 顶部下拉选择目标屏，每屏独立画布草稿。
- 网关 HELLO 时读取每屏画布尺寸并上报（status `devices[].w/h`）；服务端按目标屏尺寸渲染（250×122 / 400×300）。

## 验证

```sh
mosquitto_sub -h <broker> -p <port> -u <user> -P <pass> -t 'gw/gw001/#' -v
```
在 `server/` WebUI 触发刷新/天气/画布/清屏，对照原 ESP32 网关确认刷屏效果。

## 关键约束

- **client id 唯一**：必须与 server 的 `inktag-server` 不同（默认 `inktag-gw001`）。
- **BLE 单适配器多连接**：go-ble 独占 hci0 并维持多条连接，需 root、停 bluetoothd。
- **画布尺寸**：服务端生成的 2bpp 宽高须等于屏幕可见区域（250×122 / 400×300）。
- **set_hb**：心跳 2–55 秒（小于 keepalive 60s），写回 `.env` 持久化。

## 测试

```sh
go test ./...   # render 位操作/旋转、protocol CRC32/HELLO/传输状态机/超时、多屏路由
```
