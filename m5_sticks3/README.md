# M5-StickS3 Menu Firmware

这是一个基于 ESP-IDF 5.5、LVGL 9 和 VQF 的 M5-StickS3 工程。工程沿用
`esp_idf_template` 的 `AppModule` / `AppManager` / `AppTask` 分层方式，并参考
`esp-idf-icm42688` 的 VQF 6D 姿态解算流程，BMI270 现通过 200 Hz FIFO 采样。

> StickS3 板载 IMU 是 **BMI270**，不是 ICM42688。工程使用 Espressif 官方
> `espressif/bmi270` 驱动，并复用参考工程中的 VQF 实现。

姿态跟手与回零修复、采样验证和独立诊断固件用法见 [运动解算说明](docs/motion.md)。

## 已实现

- ST7789P3 135×240 彩屏，使用原生 135×240 竖屏扫描方向
- 40 MHz SPI、RGB565、双 DMA 行缓冲
- M5PM1 L3B 屏幕电源控制和 PWM 背光渐亮
- M5PM1 电池电压与充电状态检测，主菜单常驻电量图标，SYSTEM 页显示百分比和电压
- LVGL 卡片式菜单，包含缓动、缩放、透明度、呼吸光和分层页面转场
- `MOTION` 页面：BMI270 原始加速度、VQF 四元数派生的 Roll/Pitch/Yaw、动态姿态仪
- `AURA` 页面：低速多层环形/粒子动画，用于展示偏重质量的动画风格
- `SYSTEM` 页面：Wi-Fi IP、BLE 状态、堆内存、PSRAM 和运行时间
- `CLOCK` 页面：北京时间、日期/星期、联网自动校时、每小时刷新、断网继续走时
- `SLEEP` 页面：L2 深度休眠、保持 RTC 计时、按键或定时唤醒
- `PC MON` 页面：通过 Wi-Fi 接收电脑 CPU、内存、GPU、显存和 GPU 温度，兼容 wl1-studio
- `WIFI` / `BLE` 页面：附近设备扫描、RSSI / 链路分析、运行时连接与开关、应用流量与 echo 回显
- 双按键 Wi-Fi 密码编辑、设备热点密码查看、BLE 主动连接与主服务 UUID 分析
- `ARCADE` 页面：三款针对 135×240 小屏和双按键设计的小游戏
- `TILT QUEST`：倾斜设备控制小球绕过障碍，45 秒内收集 5 个信标
- `METEOR DODGE`：倾斜左右闪避陨石，KEY2 启动带冷却时间的护盾
- `TAP RUNNER`：不依赖 IMU，按 KEY2 跳过随机高度的障碍
- 受保护 Wi-Fi 热点、STA 配网与重试，提供统一 HTTP JSON API
- BLE 加密 GATT、持久配对、长响应读取和通知，与 HTTP 共用查询、回显、遥测和配网协议
- Wi-Fi / 蓝牙固件升级，共用 RSA 签名应用、A/B 分区和首启回滚。网页入口为 `http://设备IP/ota`，蓝牙客户端为 `tools/ble_ota.py`。[签名、首次 USB 迁移与升级步骤](docs/ota.md)
- KEY1（GPIO11）：下一项 / 返回；KEY2（GPIO12）：打开 / 页面动作
- MOTION 页面按 KEY2 可把当前航向设为相对零点

游戏规则位于独立的 `mini_games` 组件，不依赖 LVGL 或 ESP-IDF，主机测试可直接
覆盖物理边界、计时、护盾冷却和跳跃周期。需要姿态的游戏按需启动 BMI270，离开
游戏后释放传感器；纯按键游戏不会额外开启 IMU。

## CMSIS-DAP v2 / SWD / JTAG 烧录与调试

新增 **USB DAP / W-DAP / B-DAP** 菜单：进入页面才启用 USB、Wi-Fi TCP 或 BLE 调试传输，
退出释放调试引脚。三种传输均支持由主机选择 SWD 或 JTAG，默认仍为 SWD。
SWD 接线为 G6=SWCLK、G7=SWDIO、G8=开漏 NRST；
JTAG 接线为 G6=TCK、G7=TMS、G1=TDI、G2=TDO、G8=开漏 NRST。
目标板自行供电并共地，仅支持 3.3 V 信号。页面显示当前 SWD/JTAG 状态、速率上限、统计和接线。

通过 OpenOCD 烧录/调试 STM32；BLE 使用附带的电脑桥接脚本。
这是 CMSIS-DAP 协议，IDE 中应选择 CMSIS-DAP/OpenOCD。
接线、使用命令、USB 下载口恢复、构建和验证边界见 [调试器说明](docs/debug-probe.md)。
2026-09-29 Docker 构建、15 项主机测试、2 项界面测试及 USB/Wi-Fi/BLE JTAG 实机链路验证通过。
本轮仅连接 StickS3，外部目标板烧录、断点和电气时序仍需接板验收。

W-DAP 现在还提供只在页面打开时运行的 UDP 4442 局域网发现应答，
供后续上位机按设备序列号搜索，再连接 TCP 4441。当前 `wl1-studio` 未修改，
协议字段及发现范围见 [调试器说明](docs/debug-probe.md#局域网自动发现固件接口)。

## 喇叭、麦克风与红外

新增 **SPEAKER / MICROPHONE / INFRARED** 三张菜单卡片：I2S 全双工 DMA、
16/24 位 PCM、8–48 kHz 采样、音量和增益控制、实时电平、PSRAM 录音回放、
RMT 收发 DMA、NEC/扩展 NEC、原始信号学习回放及四个 NVS 存储槽。

底层使用异步有界队列，支持可靠停止、错误恢复、功放与红外接收互斥及按需供电。
音频 PCM source/sink 与红外 raw-frame API 可供应用复用。

本轮没有连接设备，新增功能通过 Docker 编译及主机测试；实机验收尚未进行。
详细操作、架构、限制和验收表见 [音频与红外说明](docs/audio-infrared.md)。
在已加载 IDF 环境的容器工程目录运行 `bash tools/verify_peripherals.sh` 可复现无设备检查。

## 无线界面快速操作

新增 **BLE 网关**：通过 USB 串口 / Wi-Fi HTTP / 加密 BLE 控制外部 BLE 设备，
支持服务、特征与描述符发现、长读取、确认写入、订阅通知/指示、MTU 协商和配对。
USB 沿用原生 CDC-ACM 串口；提供统一电脑客户端、连接代次保护、有界结果/事件缓存。
入口为串口的 `help gatt` 或 `python tools/ble_gateway.py --port /dev/ttyACM0 status`。
见 [BLE 网关说明](docs/ble-gateway.md)。本轮固件构建与 15 项主机测试通过，
新增网关尚未烧录和实机验收。

正式固件也支持通过 USB 串口操作无线：`help`、`wifi scan`、`ble scan`、
`wifi connect "SSID" "password"`、`wifi saved`、`wifi use 0`、`wifi forget 0`。
Wi-Fi/BLE 各有四个连接记忆槽，支持临时连接、成功后记住、切换与取消记忆；
BLE 配对密钥可单独查询和删除。串口同时接受 API v1 JSON，后续 USB 上位机可直接
复用，异步请求通过 `ticket` 查询。命令、USB 分帧、迁移和验证说明见
[本地无线命令与 USB 协议](docs/radio-console.md)。已通过 Docker 编译、12 项主机测试
（含新增协议/服务的 ASan/UBSan）及 2026-09-22 实机验收：USB 命令/扫描/开关、
Wi-Fi 热点与电脑 BLE 主动连接、成功后记忆、复位恢复及取消记忆。
双目标切换、私有地址、安全取消配对和 USB DAP 切换仍需专项实测，详见该文档。

主菜单用 **KEY1** 找到 **WIFI** 或 **BLE**，**KEY2** 打开。分析主页底部是当前动作：
**KEY1 切换，KEY2 执行，长按 KEY2 返回**。进入 Scan nearby 后用 KEY1 选择结果、
KEY2 查看详情；Wi-Fi 可输入密码连接，BLE 可连接可连接的广播设备并查看主服务。

完整操作与边界见 [图形界面说明](docs/radio-ui.md)，实机结果见
[2026-09-08 验收记录](docs/radio-ui.md#本轮验收记录2026-09-08)。

## 时钟操作

主界面左上角显示当前 `HH:MM:SS`，每秒刷新；尚未校时时显示 `--:--:--`。

主菜单新增第 14 张 **CLOCK** 卡片，KEY2 打开。默认显示北京时间（UTC+8），
联网取得 STA 地址后立即启动 SNTP，使用 `ntp.aliyun.com` 和 `pool.ntp.org`，
之后每小时自动刷新。KEY1 返回；短按 KEY2 请求校时，长按 KEY2 返回。
断网后时间继续走动，恢复网络自动重新校时。未成功校时前显示 `--:--`。

USB 串口支持 `clock` / `clock status` 查询、`clock sync` / `ntp` 手动校时、
`help clock` 查看帮助。时区、接口、复现测试和无电池 RTC 的限制见
[时钟说明](docs/clock.md)。

## 深度休眠

主菜单第 15 张 **SLEEP** 卡片：短按 KEY2 选择按键唤醒或 5 分钟/30 分钟/1 小时
定时唤醒，长按 KEY2 后松开进入 3 秒倒计时，KEY1 可取消。休眠时屏幕和外设关闭，
ESP32 的 RTC 继续计时；KEY1/KEY2 可随时唤醒，回到主菜单。已经校准的时间在
离线唤醒后仍可显示。电源键关机或完全断电后需重新联网校时。详见
[深度休眠说明](docs/deep-sleep.md)。

## 无线电脑资源监控

主菜单第 16 张 **PC MON** 卡片，KEY2 打开。总览显示 CPU / RAM / GPU 百分比，
短按 KEY2 查看 RAM / VRAM 容量及 GPU 温度，KEY1 或长按 KEY2 返回。
底部显示设备当前 IP；离开页面继续接收，3 秒断流后标记过期并显示 N/A。

在 `wl1-studio` 桌面版的 **ESP32-C3 像素桌宠 → 电脑监控** 填写本 S3 的 IP，
即可复用原有采集、GPU 开关和轻量托盘后台。两种设备使用相同 UDP 4443 v1 协议。
也可直接运行上位机的 `pc-monitor-core` 发送例程验证，无需启动完整界面。
串口支持 `pc` / `pc status` / `pc sample` / `help pc`。
详见 [监控配置、协议与验收](docs/pc-monitor.md)。

## 小游戏操作

| 位置 | KEY1 | KEY2 | 长按 KEY2 |
| --- | --- | --- | --- |
| 主菜单 | 下一项 | 打开 | - |
| ARCADE 选择页 | 下一款游戏 | 开始 | 返回主菜单 |
| 游戏内 | 返回 ARCADE | 校准 / 护盾 / 跳跃 | 重新开始 |

`TILT QUEST` 和 `METEOR DODGE` 进入时会把当前手持角度作为中立姿态。建议先自然
握平设备，再开始游戏；`TILT QUEST` 中可随时短按 KEY2 重新校准。

## 硬件映射

| 功能 | GPIO / 地址 |
| --- | --- |
| LCD MOSI / SCLK | GPIO39 / GPIO40 |
| LCD CS / DC / RST / BL | GPIO41 / GPIO45 / GPIO21 / GPIO38 |
| 内部 I2C SDA / SCL | GPIO47 / GPIO48 |
| BMI270 | `0x68`（同时兼容检测 `0x69`） |
| M5PM1 | `0x6E` |
| KEY1 / KEY2 | GPIO11 / GPIO12 |

## 构建与烧录

当前开发容器名为 `esp-dev`，宿主机项目路径在容器中映射为
`/workspace/esp32_idf/m5_sticks3`：

构建使用本机的 `.ota-private/release.pem` 为应用签名。新工作区需先配置签名密钥，旧 factory 固件首次迁移前需备份设备。[签名与迁移步骤](docs/ota.md)

```bash
docker exec -it -w /workspace/esp32_idf/m5_sticks3 esp-dev bash
source /opt/esp-idf/export.sh
idf.py -B build/codex-idf build
idf.py -B build/codex-idf -p /dev/ttyACM0 flash monitor
```

Windows 上的 ESP32-S3 原生 USB Serial/JTAG 需要先挂入 WSL。BUSID 以
`usbipd list` 的实际输出为准：

```powershell
usbipd list
usbipd attach --wsl --busid <BUSID>
```

WSL 中出现 `/dev/ttyACM0` 后，重启以 `--privileged` 运行的开发容器即可让设备
节点进入容器；也可以在容器中按 WSL 端显示的主、次设备号创建同名节点。

`CMakeLists.txt` 通过 `EXTRA_COMPONENT_DIRS` 直接复用相邻参考工程
`esp-idf-icm42688/components/third_party/vqf`。因此两个工程应保持当前同级目录关系。

## 任务与刷新策略

- BMI270 + VQF：200 Hz FIFO，按真实帧以固定 5 ms 步长积分，CPU1 每 2 ms 轮询；空 FIFO 不更新
- Roll/Pitch 加速度校正时间常数 0.5 秒，MOTION 显示直接使用融合角度，不叠加输出低通
- LVGL 数据与游戏呈现：16 ms 周期（最高约 60 Hz），从线程安全的最新快照读取
- 电池状态：主任务每 1 秒读取 M5PM1 并做低通平滑，不在 LVGL 回调中阻塞 I2C
- LVGL tick：5 ms；默认刷新周期：10 ms
- 显存传输：2×60 行 RGB565 DMA 缓冲；PSRAM 中的 LVGL 内存池 256 KiB（预留卡片缩放、透明图层和内存碎片余量），阴影缓存 40 px
- MOTION 页面只更新肉眼可见的数值/像素变化，设备静止时不做无效重绘
- UI 过渡：约 430–460 ms 的 ease/overshoot 组合，持续动效使用较慢的往复节奏

本次实机冒烟测试中，三款游戏页面约为 47–55 FPS，返回菜单后约为 68–70 FPS；
具体数值会随当前页面、动画阶段和脏区面积变化。

## 模块与按键事件

- `create_*_module()` 只负责启动期构造；`AppManager` 使用固定 8 槽注册表，按注册顺序初始化并按反序回滚、停止。
- 按键扫描是独立模块，保持 10 ms 轮询和 30 ms 去抖；稳定的按下、释放边沿通过静态 `ButtonEventBus` 发布。
- 事件总线包含 8 个队列槽和 4 个订阅槽，事件发布、排队与分发过程不申请堆内存。
- UI 订阅按键事件；常规页面在释放边沿执行动作，游戏内 KEY2 在按下边沿立即响应，
  以降低跳跃和护盾延迟。运动数据仍采用最新快照，避免 200 Hz 数据在 UI 队列中积压。

## 主机单元测试

模块回滚、停止顺序、按键去抖、事件队列以及小游戏规则可在不连接开发板时验证：

```bash
cmake -S tests -B build/host-tests -G Ninja
cmake --build build/host-tests
ctest --test-dir build/host-tests --output-on-failure
```

## 实机冒烟测试

默认关闭的 `M5_STICKS3_HW_SMOKE_TEST` 会自动依次运行三款游戏，并验证 BMI270 的
启动、200 Hz FIFO 采样和释放流程；结束后自动回到主菜单。请同时使用独立构建目录与独立 SDKCONFIG，避免
测试配置写回正式 sdkconfig；以下命令在已加载 IDF 环境的容器工程目录执行：

```bash
mkdir -p build
cp sdkconfig build/hw-smoke.sdkconfig
idf.py -B build/hw-smoke \
  -D SDKCONFIG="$PWD/build/hw-smoke.sdkconfig" \
  -D M5_STICKS3_HW_SMOKE_TEST=ON -D M5_STICKS3_RADIO_SMOKE_TEST=OFF build
idf.py -B build/hw-smoke -p /dev/ttyACM0 flash monitor
```

验证完成后重新烧录 `build/codex-idf` 中的正式固件。

菜单动画回归使用 `M5_STICKS3_DAP_SMOKE_TEST=ON` 的串口测试入口。它会循环全部
16 张卡片、快速连按验证排队切换，并进入/返回 AURA、SYSTEM、CLOCK、SLEEP 和 PC MON；默认固件不含此入口。
在已加载 IDF 的容器中构建并烧录：

```bash
cp sdkconfig build/menu-smoke.sdkconfig
idf.py -B build/menu-smoke -D SDKCONFIG="$PWD/build/menu-smoke.sdkconfig" \
  -D M5_STICKS3_DAP_SMOKE_TEST=ON -D M5_STICKS3_HW_SMOKE_TEST=OFF \
  -D M5_STICKS3_RADIO_SMOKE_TEST=OFF build
idf.py -B build/menu-smoke -p /dev/ttyACM0 flash
```

在能访问串口且安装了 `pyserial` 的主机上执行
`python tests/menu_navigation_test.py --port /dev/ttyACM0`；测试期间保持主菜单空闲，
由脚本自动操作。脚本将界面失去响应、锁超时、看门狗和意外启用 SWD 判为失败。
测试结束后重新烧录关闭所有 `M5_STICKS3_*_SMOKE_TEST` 选项的正式固件。

原 96 KiB 图形池在卡片切换时可能因连续空间不足，卡在 LVGL 临时 ARGB 图层的
分配重试中；现使用 PSRAM 中的 256 KiB 固定池。增加的是图形池预算，不占用 LCD
DMA、Wi-Fi/BLE 控制器所需的内部 RAM。主机 UI 测试使用系统堆，不能代替此实机回归。
2026-09-22 的 StickS3 实测通过 104 次普通切换、80 次快速切换请求及 AURA/SYSTEM
往返，图形池分配峰值 94,780 字节；原 96 KiB 配置在连续切换时已复现卡死。

## Wi-Fi / BLE 通信框架

Wi-Fi STA + 独立密码备用热点、NimBLE GATT 加密收发、公共 API v1、NVS 配置与有界异步命令队列继续沿用原有架构。WIFI / BLE 卡片提供图形分析与运行时操作，SYSTEM 保留 IP 和 BLE 概览。

设备操作见 [Wi-Fi / BLE 图形界面说明](docs/radio-ui.md)，包含扫描连接、双按键密码输入、BLE 双角色、流量统计口径和已实现边界。完整架构、接口协议、客户端用法与验证方式见 [通信框架文档](docs/connectivity.md)。

新增 [设备本地网页与 100 Hz 实时姿态流](docs/web-connectivity.md)：浏览器访问设备 IP，通过 WIFI → Local hotspot 屏幕上的一次性码授权；支持双客户端、命令去重与断线重订阅。PC/手机网页无需外部服务器。

## 无线接口回归

连接设备热点或所在局域网后，可从电脑执行：

~~~bash
python tests/connectivity_api_test.py --url http://192.168.4.1
python tests/radio_api_test.py --url http://192.168.4.1
python tests/radio_api_test.py --url http://192.168.4.1 --scan
python tests/connectivity_ble_test.py --ble <设备BLE地址>
~~~

前两项默认只查询或验证拒绝路径；--scan 会对两种已启用无线各发起一次真实扫描，
需要预先设置 M5_API_TOKEN，不会连接扫描到的陌生设备或更改已保存 Wi-Fi 凭据。
BLE 回归需要主机开启蓝牙并安装 Bleak。运行时保持设备操作空闲，避免其他命令覆盖
最近完成状态。无线开关和主动连接的验收范围见
[本轮验收记录](docs/radio-ui.md#本轮验收记录2026-09-08)。

图形页面巡检使用独立 M5_STICKS3_RADIO_SMOKE_TEST 构建；截图需
CONFIG_LV_USE_SNAPSHOT=y。它与游戏 M5_STICKS3_HW_SMOKE_TEST 互斥，
只扫描和展示，不自动连接陌生设备；验证后重新烧录正式固件。
