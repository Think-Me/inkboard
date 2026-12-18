# InkBoard 固件

ESP32 墨水屏的固件，在 InkSight 固件的基础上改的。它做的事情很简单：醒来，连 WiFi，从后端取一张画面显示，然后深度睡眠，到点再醒。

使用说明在 [docs/使用说明.md](../docs/使用说明.md)，后端在 [server/](../server/README.md)。

## 我自己用的硬件

开发板都是 ESP32-C3 promini，屏有两块：

| 屏幕 | 编译环境 |
|---|---|
| 3.98 寸 SE0398NZ07 A0，768×552，黑白黄红 | `epd_398_se0398nz07a0_c3_promini` |
| 4.2 寸 HINK SSD1683，400×300，黑白红 | `epd_42_hink_ssd1683_c3_promini` |

3.98 寸还有一个 A1 版（驱动芯片是 JD79661，排线上印着 A1），对应 `epd_398_se0398nz07a1_c3_promini`，也实测过。

### 7.5 寸屏：网页 OTA + 蓝牙网关（可选）

7.5 寸 GDEY075Z08（盒马 AESL0750C，800×480）的 ESP32-C3 固件有两个新环境：

| 环境 | 用途 |
|---|---|
| `epd_75_uc8179_c3_promini` | 普通显示固件（不变） |
| `epd_75_uc8179_c3_promini_gateway` | 显示 + 网页 OTA + 蓝牙网关（省掉 Ai-M61 网关板） |

编译：`pio run -e epd_75_uc8179_c3_promini_gateway`，烧录用 `-t upload`。两个固件都能经 OTA 互刷、互相回退。

- **网页 OTA**：STA 模式（设备连着家里 WiFi 时）在浏览器打开 `http://<设备IP>:8080/`，选 `firmware.bin` 上传。上传期间设备保持唤醒、直接写入另一个 OTA 分区，完成后自动重启。页面里也能直接修改服务器地址、开关「蓝牙网关模式」（开关后设备自动重启生效），以及选择「唤醒时不刷新屏幕」（只开 8080 网页、不刷图）。**短按按键（GPIO3→GND）唤醒设备后会自动保持联网约 10 分钟**（即使刷图失败也保持），设备刷完后打开 `http://<IP>:8080/` 即可；醒着时再短按一次会重新延长 10 分钟。长按（或上电按住）进配网热点 AP；网关模式常驻，随时可访问。
- **蓝牙网关模式**：在配网页（按住 BOOT 上电进 AP）里打开「启用网关模式」，重启后生效。该模式下 ESP32-C3 常驻扫描蓝牙价签（IKT_/InkTag_）、连 MQTT（topic `gw/{id}/cmd|status|resp`），**不休眠，需插 USB 常电**（电池供电不适用）。关闭则恢复普通刷屏深睡。网关模式下 7.5 寸主屏也通过 MQTT 接收画面，短按按键请求主屏更新。首次注册和配对可能需要在 BLE 启动前访问服务器，之后不再通过 HTTPS 轮询、拉图或发心跳。MQTT 的 host/端口/ID/账号不再把真实值写进代码：本地新建 `src/gateway/mqtt_local.h`（已 gitignore）填入凭据，编译网关固件时会自动包含；也可用 `-D` build flag 覆盖。新机器不建这个文件时会连占位地址，需要补建后才能连上 broker。
- **2.13 寸像素排列**：新网关复刻了 Ai-M61 网关的打包方式，配合服务端默认的「B · 旧网关兼容」排列。若某块 2.13 寸价签显示错乱，在设备页把它切回默认 B 排列；「A 标准」排列需要用修正版 render，当前网关固件不支持。
- **7.5 寸内存优化**：彩屏帧走 LittleFS 分页（`/color.raw`）显示，不再常驻 48KB 颜色平面；`imgBuf` 改为按需分配，仅配网/诊断等旧 1bpp 界面临时使用；网关价签画布也按实际尺寸临时 malloc。主屏逐片写入临时文件，验证完整后才替换原文件。运行时内存余量以串口的 heap 和 max 为准。

### 三屏 MQTT 升级与检查

1. 先升级 InkBoard 服务端，配置 MQTT_BROKER，确认服务端和 C3 使用同一个代理、网关 ID 唯一。旧服务端不识别主屏消息，会导致新版网关的主屏停留在原画面。
2. 已有下方 1.5 MiB 双 OTA 分区的设备可在 8080 上传网关版 firmware.bin。合并镜像 firmware_merged.bin 只用于 USB 整包烧录。开启网关模式后，7.5 寸屏沿用现有 Wi-Fi 设备和账号，不需要再绑定一块价签。更换服务端后重启，让设备重新注册。
3. 概览应显示「MQTT 主屏」。三块屏各自配置播放列表和日夜间隔。依次检查三屏的「立即显示」、定时下发和断线重连。串口出现 7.5 frame verified and saved 表示已收齐，7.5 display cycle returned 表示已执行刷屏流程，仍需用实物确认。关闭网关模式并重启后，恢复 Wi-Fi 拉图。
4. MQTT 状态中的 p75 字段带设备身份验证。主屏 lcd 命令包含一包控制信息和 200 包各 480 字节的图像，每包使用 AES-256-GCM 并校验回执。20 秒没有新分片会丢弃临时文件。相同的定时画面跳过传输，手动请求仍会发送。主屏与价签按网关排队，传图耗时取决于网络往返延迟。
5. 主屏的加密不覆盖原有 BLE 命令、代理登录或状态元数据。请使用可信网络或 VPN 并限制 MQTT 主题权限，首次注册建议使用 HTTPS。不要公开含有代理账号的自编译固件。

#### 从 8080 排查网关主屏

网关版固件可在 `http://<设备IP>:8080/` 展开「网关串口日志」，或直接读取 `http://<设备IP>:8080/logs`。仅在可信局域网使用。网页展示最近 24 条关键串口事件，重启清空，时间从开机算起。展开后每 3 秒更新，刷屏时网页可能暂停响应。日志不会转发完整串口输出、设备令牌、签名或 MQTT 消息正文。

在 InkBoard 对 7.5 寸点一次「立即显示」，再按以下顺序检查。

- `gateway=on`、`MQTT=connected` 与 `subscription confirmed` 表示网关已连接并订阅命令。检查 `p75` 是否递增，它是本机生成的主屏心跳序号，服务端是否认可还要看设备页是否显示「MQTT 主屏」。
- `lcd=none` 表示本次开机后还没有解码出主屏数据包。只看到 `status` 或蓝牙价签的 `img_b/img_c/img_e` 不能确认主屏已下发。检查服务端版本、设备绑定和网关主题。
- `lcd=N/200` 是最近收到的包号，0 为控制包，括号内是距收包的秒数。停在中途时检查校验、文件写入、断线和超时日志。收到第 200 包后应看到 `frame verified and saved`。
- 有 `SPI refresh starting` 时已进入显示流程。检查 `UC8179 BUSY` 的电平、等待时长和是否超时。驱动返回不能证明屏幕画面已改变。

> 注意：网关固件约 1.45MB。`partitions/custom_wroom32e.csv` 已把 app0/app1 扩到 0x180000（1.5MB）、spiffs 缩到 0xE0000，给网关留了 ~116KB 余量。**改过分区表，务必用 USB 重新烧录整包**（`pio run -e epd_75_uc8179_c3_promini_gateway -t upload`，会一并写入新分区表）；OTA 只换 app 槽、不改分区表。后续加功能前先看实际 `firmware.bin` 是否 ≤ 0x180000。
>
> 上传报 `No serial data received` / `Unable to verify flash chip connection`：这块板走 ESP32-C3 原生 USB 串口，环境里已固定 `upload_speed = 115200`，并由 `upload_no_stub.py` 给 esptool 加 `--no-stub`（走 ROM loader，不用 stub）。若仍失败，按住 BOOT 点一下 RESET、松开 BOOT 进入下载模式后再上传。

每个环境还有几个变体：`_led5` 是给 LED 接在 GPIO5 上的旧板子用的（新板子的 LED 在 GPIO3）；`_test` 每分钟醒一次，配合 `tools/mock_server.py` 测功能；`_selftest` 不联网，直接显示一张 1 像素线条、小字和四色色块的测试图，用来看屏幕本身的显示效果。

## 支持的屏幕

上游支持的面板、后来加的面板和开发板都在 `boards/other_panels.ini` 里，C3 的环境都带 `_led5` 变体。`_yd_s3_n16r8` 是 YD-ESP32-S3 N16R8 开发板（引脚见 `src/config.h`，串口日志走板上的 USB 转串口口），还没在真机上试过。除了 2.9 寸，每种屏都能显示后端的画面，也都有离线日历，日历和服务器画的一个像素都不差（用 `tools/calendar_test` 对比过）。

| 屏幕 | 颜色 | 编译环境 | 画面怎么写进屏幕 | 实测 |
|---|---|---|---|---|
| 3.98 寸 SE0398NZ07 A0 | 黑白黄红 | `epd_398_se0398nz07a0_c3_promini`、`_wroom32e`、`_yd_s3_n16r8` | 收一行写一行，不占整帧内存 | 是 |
| 3.98 寸 SE0398NZ07 A1 | 黑白黄红 | `epd_398_se0398nz07a1_c3_promini`、`_yd_s3_n16r8` | 同上 | 是（C3 promini） |
| 4.2 寸 HINK SSD1683 | 黑白红 | `epd_42_hink_ssd1683_c3_promini`、`_wroom32e`、`_yd_s3_n16r8` | 收一行写一行 | 是 |
| 5.83 寸 UC8179（微雪 V2） | 黑白红 | `epd_583_uc8179_bwr_c3_promini`、`_bwr_wroom32e` | 黑白部分逐行写，红色部分先放内存（39 KB） | 是（WROOM-32E） |
| 7.5 寸 GDEY075Z08 | 黑白红 | `epd_75_uc8179_c3_promini`、`_wroom32e` | 同上，红色部分 48 KB | 否 |
| 4.2 寸 GDEM042F52 | 黑白黄红 | `epd_42_gdem042f52_jd79668_c3_promini`、`_c3_std`、`_wroom32e` | 整帧放内存，30 KB | 否 |
| 4.2 寸 DKE DEPG0420RY683 | 黑白黄红 | `epd_42_depg0420ry683_ssd1683_c3_promini` | 整帧放内存，30 KB | 否 |
| 4.2 寸 WFT0420CZ15 | 黑白红 | `epd_42_wft0cz15_bwr_c3_promini`、`_c3_std`、`_c3_wroom02`、`_wroom32e` | 30 KB，刷新时再临时用 30 KB | 否 |
| 4.2 寸黑白屏 | 黑白 | 微雪 V2（`epd_42_wsv2_ssd1683_*`）、中景园（`epd_42_zhongjingyuan_bw_*`）、GDEY042T81 / GDEW042T2 / GDEW042M01（`epd_42_gxepd2_*`）、WFT0420CZ15 黑白（`epd_42_wft0cz15_bw_*`） | 用固件本来就有的 15 KB 黑白缓冲 | 否 |
| 5.83 寸黑白屏 | 黑白 | `epd_583_c3_promini`、`epd_583_wroom32e`，以及把 UC8179 三色屏当黑白用的 `epd_583_uc8179_*` | 38 KB 黑白缓冲 | 否 |
| 7.5 寸黑白屏 | 黑白 | `epd_75_c3_promini`、`epd_75_wroom32e` | 48 KB 黑白缓冲 | 否 |
| 5.65 寸七色 ACeP（UC8159C，微雪 5.65inch F、GDEP0565D90） | 黑白黄红（七色里的四种） | `epd_565_uc8159_c3_promini`、`_wroom32e` | 收一行写一行，不占整帧内存 | 否 |
| 7.3 寸七色 ACeP（微雪 7.3inch F、GDEY073D46） | 黑白黄红（七色里的四种） | `epd_73_acep_c3_promini`、`_wroom32e` | 同上 | 否 |
| 7.3 寸六色 Spectra 6（微雪 7.3inch E、GDEP073E01） | 黑白黄红（六色里的四种） | `epd_73_spectra6_c3_promini`、`_wroom32e` | 同上 | 否 |
| 7.5 寸 V1 三色（UC8159，640×384，微雪 7.5inch B V1、GDEW075Z09） | 黑白红 | `epd_75_uc8159_bwr_c3_promini`、`_wroom32e` | 同上 | 否 |
| 7.5 寸 V1 黑白（UC8159，640×384，微雪 7.5inch V1、GDEW075T8） | 黑白 | `epd_75_uc8159_bw_c3_promini`、`_wroom32e` | 30 KB 黑白缓冲 | 否 |
| 5.83 寸 V1 三色（UC8159，600×448，微雪 5.83inch B V1、GDEW0583Z21） | 黑白红 | `epd_583_uc8159_bwr_c3_promini`、`_wroom32e` | 收一行写一行 | 否 |
| 5.83 寸 V1 黑白（UC8159，600×448，微雪 5.83inch V1、GDEW0583T7） | 黑白 | `epd_583_uc8159_bw_c3_promini`、`_wroom32e` | 33 KB 黑白缓冲 | 否 |
| 4.2 寸 UC8176（微雪 4.2inch B V1、GDEW042Z15） | 黑白红 | `epd_42_uc8176_bwr_c3_promini`、`_wroom32e` | 黑白部分逐行写，红色部分先放内存（15 KB） | 是 |
| 7.5 寸 JD79665（GDEM075F52） | 黑白黄红 | `epd_75_jd79665_c3_promini`、`_wroom32e` | 收一行写一行 | 否 |
| 5.83 寸 JD79665（648×480） | 黑白黄红 | `epd_583_jd79665_c3_promini`、`_wroom32e` | 收一行写一行 | 否 |
| 7.5 寸 HD SSD1677（880×528，微雪 7.5inch HD B、GDEH075Z90） | 黑白红 | `epd_75hd_ssd1677_bwr_c3_promini`、`_wroom32e` | 收一行写一行 | 否 |
| 7.5 寸 HD SSD1677 黑白（880×528） | 黑白 | `epd_75hd_ssd1677_bw_c3_promini`、`_wroom32e` | 58 KB 黑白缓冲 | 否 |
| 9.7 寸三色电子价签屏（Solum，960×672） | 黑白红 | `epd_97_ssd_bwr_c3_promini`、`_wroom32e`、`_yd_s3_n16r8` | 收一行写一行；但 imgBuf 要 80 KB，建议用 S3 | 否 |
| 4.2 寸 SSD1680 黑白红屏（400×300，DKE DEPG0420RWS830F0） | 黑白红 | `epd_42_ssd1680_bwr_c3_promini`、`_wroom32e` | 收一行写一行 | 否 |
| 同一块屏当黑白屏用（固件自带 LUT，刷得快，不显示红色） | 黑白 | `epd_42_ssd1680_bw_c3_promini`、`_wroom32e` | 15 KB 黑白缓冲 | 否 |
| GxEPD2 的其它黑白屏：3.97 寸 GDEM0397T81、4.26 寸 GDEQ0426T82、4.2 寸 SE0420NQ04、5.83 寸 GDEW0583T8、7.5 寸 GDEY075T7（800×480 等） | 黑白 | `epd_397_gdem0397t81_*`、`epd_426_gdeq0426t82_*`、`epd_42_se0420nq04_*`、`epd_583_gdew0583t8_*`、`epd_75_gdey075t7_*`（`_c3_promini`、`_wroom32e`） | 黑白缓冲（15–48 KB），驱动是 GxEPD2 库 | 否 |
| GxEPD2 的大尺寸黑白屏：5.76 寸 GDEH0576T81（920×680，没有局刷）、10.2 寸 GDEM102T91、11.6 寸 GDEH116T91（960×640）、13.3 寸 GDEM133T91（960×680） | 黑白 | `epd_576_gdeh0576t81_*`、`epd_102_gdem102t91_*`、`epd_116_gdeh116t91_*`、`epd_133_gdem133t91_*`（另有 `_yd_s3_n16r8`） | 黑白缓冲 75–80 KB，建议用 S3 | 否 |
| 2.9 寸 | 黑白 | `epd_29_c3_promini`、`_wroom32e` | 没有适配：后端的版面放不下，也没有离线日历 | — |

5.65 寸七色屏和 7.5 寸、5.83 寸 V1 的驱动是 `src/epd_driver_uc8159.cpp`（芯片都是 UC8159）；7.3 寸七色和六色屏是 `src/epd_driver_73_color.cpp`，屏厂没公开这两块屏的驱动芯片型号，初始化命令和 3.98 寸 A1 的 JD79661 几乎一样。这些屏的控制器每个像素存 4 位，整帧按顺序写进去，所以收到一行 2bpp 就换算成屏幕自己的颜色编号直接写，不用整帧内存。七色和六色屏目前只用其中的黑白黄红四种（后端的画面就是这四种颜色），照片也按这四种颜色抖动。注意 5.83 寸分两代：V1 是 600×448 的 UC8159，V2（背面贴着 V2）是 648×480 的 UC8179，用上面的 `epd_583_uc8179_*`。V1 三色屏如果灰蒙蒙或者对比度不对，可以在编译参数里加 `-DUC8159_VCOM=0x..` 调 VCOM（默认 0x28）。

UC8176、JD79665、SSD1677 和 UC8159 V1 的初始化参数是从 [EPD-nRF5](https://github.com/tsl0922/EPD-nRF5) 移植的（离线日历也出自这个项目，同样是 GPL-3.0）；9.7 寸价签屏的寄存器值来自 [atc1441/Tag_FW_nRF52811](https://github.com/atc1441/Tag_FW_nRF52811)。这些面板是参照 [MiaooAim](https://github.com/bluseliu50/MiaooAim_fork) 支持的屏挑的，代码按这里的驱动结构重写，没有直接搬它的文件。

黑白屏除了上面这些，[GxEPD2](https://github.com/ZinggJM/GxEPD2) 库（固件本来就用它，GPL-3.0）里横版、尺寸放得下版面的黑白屏也都接上了，在 `src/epd_driver.cpp` 里一屏一行。要再加 GxEPD2 的黑白屏，照着那几行加一个宏和编译环境就行，屏的原生分辨率要和 `EPD_WIDTH`/`EPD_HEIGHT` 一致（编译时会检查）。

4.2 寸 SSD1680 屏（DKE DEPG0420RWS830F0，黑白红）的驱动在 `src/epd_driver_ssd1680.cpp`，有两种用法：
- `epd_42_ssd1680_bwr_*`：三色。按 DKE 规格书的"LUT from OTP"流程：用屏里 OTP 存的三色波形（按板载温度传感器选），红色层写进 RAM 0x26（1 = 红），能显示红色；规格书给的刷新时间是 17 秒左右（23 °C）。黑白画面（配网、报错）也走这套波形，免得留下上一帧的红色。
- `epd_42_ssd1680_bw_*`：当黑白屏用。不用 OTP 波形，由固件写入两套 LUT（DKE DEPG0213RH 参考序列）：每隔几次的全刷用 FAST（完整的黑白翻转，清残影），平时用 SOFT（更轻更短，闪得少）。这两套 LUT 只用 VSH1/VSL，从不用驱动红色的 VSH2，所以红色显示不出来，但刷得快。

这块屏不做局部刷新，需要局刷的地方改成一次全刷。

微雪 4.2inch B V2 有两种控制器：新版和 HINK 一样是 SSD1683 类（用 `epd_42_hink_ssd1683_*`），旧版是 UC8176（用 `epd_42_uc8176_bwr_*`）。JD79665 的屏直接收后端的 2bpp 数据，不用换算；SSD1677 的 HD 屏分辨率大，C3 上黑白版光黑白缓冲就要 58 KB，内存比 7.5 寸紧一些。

逐行写入的好处是下载画面时不用留整帧的内存，走 HTTPS 时余量最足（一条 HTTPS 连接本身就要 45 到 50 KB）。颜色由后端按面板换算好：三色屏上黄色显示成红色，黑白屏上红和黄都显示成黑色。

## 编译和上传

需要装 [PlatformIO](https://platformio.org/)，VS Code 插件或者命令行版都行。USB 线连上板子，在 `firmware` 目录下：

```powershell
$pio = "$env:USERPROFILE\.platformio\penv\Scripts\pio.exe"
& $pio run -e epd_398_se0398nz07a0_c3_promini -t upload   # 3.98 寸
& $pio run -e epd_42_hink_ssd1683_c3_promini -t upload    # 4.2 寸
```

`$pio` 就是 PlatformIO 自带的命令行，装了 VS Code 插件就有。其它常用的：

| 命令 | 作用 |
|---|---|
| `& $pio run` | 只编译，不上传 |
| `& $pio device monitor -b 115200` | 看串口日志，Ctrl+C 退出 |
| 命令后面加 `--upload-port COM5` | 同时插着几块板子时指定串口，串口号在设备管理器的"端口"里 |
| `& $pio run -e <环境> -t erase` | 把 Flash 整个擦掉（保存的 WiFi 和服务器地址也没了），之后重新上传 |

如果连不上串口，按住 BOOT，按一下 RESET，再松开 BOOT，这样就进了下载模式，然后再上传，传完按一下 RESET。

编译出来的文件在 `.pio/build/<环境>/` 下。`firmware_merged.bin` 已经把引导程序和分区表合在一起了，没装开发环境的电脑可以用 [ESP 网页刷机工具](https://espressif.github.io/esptool-js/) 从地址 `0x0` 直接烧。

## 按键和指示灯

板子上只有 RESET 和 BOOT 两个键。按一下 RESET 会马上醒来刷新。想进配网模式，可以在醒着时按住 BOOT 两秒，或者按完 RESET 立刻按住 BOOT，直到 LED 常亮。配网模式下短按一下 BOOT，就跳过配网直接显示日历。

LED 常亮表示在配网模式，等手机连热点 `InkBoard-XXXX`；慢闪是在连 WiFi；亮一秒后熄灭表示刷新成功，接着就睡了；快闪五下是失败了，WiFi 或服务器连不上，过一会儿会自己再试。

配网模式没人管的话，10 分钟后自动转成显示日历；如果是因为连不上 WiFi 才进的配网模式，3 分钟就转。

## 离线日历

固件里有一份和服务器完全一样的月历，代码在 `src/calendar_render.cpp`，数据和字形在 `src/calendar_data.h`，能用到 2074 年。

连不上 WiFi 或者后端的时候，屏幕就显示这份日历；如果之前收到过留言，会和留言板轮流显示。重试的间隔从 15 分钟开始慢慢拉长，最长 3 小时，但每天零点过后一定会醒来翻到新的一天。

屏幕竖着放的时候（后台"设备"里选了纵向），离线日历也是竖版，和服务器的竖版月历一样；方向是后端在每次回应里告诉板子的（`X-Orientation`），板子记在 Flash 里。配网画面只有横版，屏幕怎么放都一样。

也可以干脆不联网，只当日历用：在配网页上点"只当日历用"，或者配网时短按 BOOT，又或者配网超时而且没有能用的 WiFi，都会进这个模式。之后每天只在零点后醒一次。

几个细节：

- 时间按中国时区。联网时用服务器回应头里的 `Date` 对时，没有的话再用 NTP（阿里云、腾讯和 pool.ntp.org），打开配网页时也会用手机的时间对一次。板子没有时钟晶振，深度睡眠时会走偏，每次对时都会测出偏差，下次睡眠时补回来。
- 节假日：编译时把已经公布的年份打进去，以后每年联网时从后端的 `/api/holidays/<年份>` 取一次新的。
- Flash 只存留言板那一帧，而且只在内容变了的时候写。联网取到的画面直接写进屏幕，不经过 Flash。
- 时钟对准以后，醒来的时间会对齐到整点：后端在回应头 `X-Next-Wake` 里给出下一次该醒的时刻（白天每 15 分钟、夜里每 2 小时，早上到点开始），板子睡到那个时刻再晚 30 秒。比如每 15 分钟一次，就在每小时的 0、15、30、45 分过半分钟醒，这样课程表、日程到点就已经换好了。下载和刷屏花的时间不影响醒来的时刻。连的是不带这个头的后端时，按刷新间隔自己对齐。

后端的日历版式或者节假日数据改了以后，在 `server` 里运行 `npx tsx scripts/export-firmware-calendar.ts` 重新生成 `calendar_data.h`，然后照 `tools/calendar_test/README.md` 逐像素对比一遍。

## 内存、Flash 和 HTTPS

一条 HTTPS 连接大约要 45 到 50 KB 内存，是框架里固定的 16 KB 收和 16 KB 发缓冲，调不小。所以画面不整帧存着，每收到一行就写进屏幕控制器自己的显存：3.98 寸一行 192 字节，4.2 寸一行 100 字节（拆成黑白和红两层写）。5.83 寸和 7.5 寸的 UC8179 是黑白层逐行写进去，红色层先在内存里攒着，收完再写。离线日历和缓存的留言是在关掉 WiFi 以后才画的，那时候才会用到整帧的缓冲。

请求画面时会带上 `If-None-Match`（屏幕上当前那一帧的 `ETag`）。画面没变，服务器就回 304，屏幕不下载、不刷新，也不写 Flash。只有刚下载并显示出来的画面才会记下 `ETag`；如果屏幕显示的是别的东西（日历、缓存的留言、配网画面），就把它清掉，下次照常下载。

证书方面，固件带了 38 个常用的根证书，大约 17 KB，用 ESP-IDF 的证书包格式存在 `src/cert_bundle.cpp` 里。握手时按服务器证书链的签发者只查一个根，所以证书多了也不额外占内存。这些根证书放在 `tools/certs/`，是从 Windows 的受信任根证书里按名单挑出来的；要加一个，把它的文件放进去，再运行 `python tools/make_cert_bundle.py`。`python tools/check_cert_bundle.py <中间证书目录>` 会按设备的查找方式逐个验一遍签名。这个框架不检查证书有效期，所以断电后时钟不准也不影响 HTTPS。

## 配网页

热点名是 `InkBoard-XXXX`，XXXX 是 MAC 地址的最后两段。连上以后打开 `http://192.168.4.1`。

页面在 `data/portal_html.h`，接口在 `src/portal.cpp`：`/scan`、`/info`、`/save_wifi`、`/connect_saved`、`/add_wifi`、`/delete_wifi`、`/wifi_list`、`/restart`、`/reset_portal`、`/settime`（用手机时间对时）和 `/calendar_only`。最多存 5 个 WiFi，开机按顺序挨个试。

## 代码结构

| 文件 | 内容 |
|---|---|
| `src/main.cpp` | 启动流程、状态机、按键、深度睡眠 |
| `src/network.cpp` | WiFi 和跟后端打交道：注册、心跳、取画面 |
| `src/portal.cpp`、`data/portal_html.h` | 配网热点和网页 |
| `src/display.cpp`、`src/epd_driver*.cpp` | 显示和各种屏的驱动。3.98 寸（A0 和 A1）、4.2 寸 HINK、UC8179、UC8159、7.3 寸彩色屏、JD79665、SSD1677、SSD1680 各有单独的文件（UC8176 三色和 UC8179 共用一个），其它上游的屏在 `epd_driver.cpp` 里 |
| `src/storage.cpp` | 存 WiFi、服务器地址和配对码 |
| `src/offline_calendar.cpp` | 时钟、离线日历、只当日历用、留言缓存、节假日更新 |
| `src/calendar_render.cpp`、`src/calendar_data.h` | 本地月历，是服务器日历的 C++ 移植版，以及它要用的数据 |
| `src/offline_cache.cpp` | 文件缓存 |
| `src/selftest.cpp` | `_selftest` 环境显示的测试图 |
| `src/config.h` | 引脚、超时之类的常量 |
| `src/cert_bundle.*`、`tools/certs/`、`tools/make_cert_bundle.py` | HTTPS 信任的根证书 |
| `tools/make_setup_screen.py`、`src/setup_screen_data.h` | 配网时屏幕上那张画面（热点名、网址和提示），生成后压缩存放 |
| `tools/mock_server.py` | 测试用的假后端 |
