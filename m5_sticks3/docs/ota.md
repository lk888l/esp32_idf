# StickS3 无线固件升级

Wi-Fi 网页和 BLE 客户端都安装同一份 `m5_sticks3.bin`。设备只接收项目名为 `m5_sticks3`、版本高于当前版本且由本机信任的 RSA-3072 密钥签名的应用。版本格式为三段十进制数，例如 `1.1.1`。两种传输共用一个写入器，同一时间只允许一个升级任务。

## Wi-Fi 升级

1. 电脑或手机与设备连同一个可信局域网，在 SYSTEM 页读取设备 IP，打开 `http://设备IP/ota`。也可以进入 **WIFI → Local hotspot**，连接屏上给出的热点，打开 `http://192.168.4.1/ota`。
2. 在 **WIFI → Local hotspot** 查看六位 Web code，在网页的“连接设备”区域输入。配对码两分钟有效，可兑换一次。网页使用本地 HTTP，直连热点也可以完成升级。
3. 在“固件升级”区域选择已签名的应用文件，核对目标版本，点击“安装并重启”。网页显示设备已确认写入的进度。完成后设备重启，网页核对作业号、运行版本和首启确认结果。直连热点的主机可能需要重新连回热点。

原生客户端可用 `POST /api/v1/session` 和 JSON `{"code":123456}` 换取临时会话。所有升级 POST 请求使用 `Authorization: Bearer <session>`。发起上传的会话拥有该作业。

| 请求 | 内容 |
| --- | --- |
| `GET /api/v1/ota/status` | 查询 `running`、`slot`、`job`、`state`、`received`、`size` 和 `error` |
| `POST /api/v1/ota/begin` | JSON 包含 `version`、签名文件的字节数 `size`、64 个十六进制字符的 `sha256`。返回 `job` |
| `POST /api/v1/ota/chunk?job=J&offset=N` | 按顺序发送 1–32768 字节，类型为 `application/octet-stream`。返回累计接收字节数 |
| `POST /api/v1/ota/finish?job=J` | 空请求体。验证镜像并安排重启 |
| `POST /api/v1/ota/cancel?job=J` | 空请求体。取消尚在接收的作业 |

## 蓝牙升级

电脑需要 BLE 适配器、Python 3.10+ 和 Bleak。进入设备 **BLE** 页面，打开蓝牙，扫描并选中设备。配对时在电脑输入 StickS3 屏幕显示的六位蓝牙配对码。此前用 Just Works 绑定过的电脑若遇到“认证不足”，在系统蓝牙设置中移除这台 StickS3 后重新配对。无桌面的 Linux 主机可先用 `bluetoothctl --agent KeyboardOnly` 完成配对。

```sh
python -m pip install 'bleak>=1.0,<4'
python tools/ble_ota.py
python tools/ble_ota.py --device <扫描到的地址>
python tools/ble_ota.py --device <扫描到的地址> --image build/ota/m5_sticks3.bin
```

BLE 使用参考工程的 GATT v1 协议。连接设备后发现主服务 `7f510010-1b15-4c63-9e37-7bd1c340c300`，控制、数据、状态特征首段分别为 `7f510011`、`7f510012`、`7f510013`。设备要求经过认证、已绑定、使用 128 位加密的连接。客户端根据 ATT 载荷分片，每写完 1024 字节等候设备确认。最后一块可以更短。设备重启后，客户端重连并核对本次作业的结果。整个流程可在设备 Wi-Fi 关闭时运行。

取得作业后，设备会为该连接请求 7.5–15 ms 的连接间隔，实际值由主机决定。主机拒绝时仍可按原间隔传输。速度受协商间隔及 ATT 载荷大小影响。需要同时调试 USB 时，在传输开始前打开并保持串口监听，部分主机在打开端口时会触发复位。

## 构建下一版

容器名为 `esp-dev`，项目目录为 `/workspace/esp32_idf/m5_sticks3`。默认签名密钥路径为工程内的 `.ota-private/release.pem`，该目录已加入 Git 忽略列表。已迁移的设备需要使用**首次 USB 安装时的同一把发布密钥**。另存一份受保护的密钥备份，换工作区时从备份恢复。丢失密钥后需要通过 USB 重新建立信任。

```sh
docker exec -it -w /workspace/esp32_idf/m5_sticks3 esp-dev bash
source /opt/esp-idf/export.sh
# 仅为全新的一组设备建立发布密钥时执行
(
  umask 077
  mkdir -p .ota-private
  test -e .ota-private/release.pem || python -m espsecure generate_signing_key \
    --version 2 --scheme rsa3072 .ota-private/release.pem
)

# 示例：设备运行 1.1.2，构建并验证下一版应用
idf.py -B build/ota -DM5_RELEASE_VERSION=1.1.3 build
python -m espsecure verify_signature --version 2 \
  --keyfile .ota-private/release.pem build/ota/m5_sticks3.bin
```

分发文件是 `build/ota/m5_sticks3.bin`。带 `-unsigned` 后缀的中间文件、C3 固件、bootloader、分区表以及整板备份均不能作为 OTA 安装包。签名由 ESP-IDF 在构建时完成，USB 烧录使用同一个签名应用。本工程使用软件签名验证，保留 USB 恢复能力。[ESP-IDF 软件签名验证](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32s3/security/secure-boot-v2.html#signed-app-verification-without-hardware-secure-boot)

## 首次 USB 迁移与恢复

从旧版单 factory 分区升级，需要一次完整的 USB 安装。下列命令在已加载 ESP-IDF 且完成上述构建的容器内执行。以当前设备端口替换示例，先核对设备和备份文件。整片备份含本机网络配置和蓝牙绑定，按私有文件保存。

```sh
umask 077
backup=.ota-private/sticks3-before-ota.bin
test ! -e "$backup" && python -m esptool --chip esp32s3 -p /dev/ttyACM1 \
  -b 921600 read_flash 0 0x800000 "$backup"
stat -c %s "$backup"  # 8388608
sha256sum "$backup"
idf.py -B build/ota -p /dev/ttyACM1 flash
```

新分区保留 NVS（`0x9000`，24 KiB）和 PHY（`0xf000`，4 KiB）。`ota_0` 从 `0x10000` 开始，`ota_1` 从 `0x400000` 开始，每槽可容纳 `0x3f0000` 字节（4032 KiB，含签名）。启动选择记录位于 `0x7f0000`。迁移使用正常的 `flash` 目标，整片擦除会丢失设备配置。需要还原旧固件及其原配置时，确认备份来自同一台设备且 SHA-256 与备份记录一致，再用 esptool 通过 USB 将完整备份写回 `0x0`。

传输中断后仍可启动原应用。BLE 断开后会取消未提交作业。Wi-Fi 上传中断时可查询进度、取消作业，或等两分钟接收超时后重新开始。设备核对完整长度、SHA-256、签名及镜像描述后才切换启动槽。

新应用首次启动时会检查板级模块、界面、连接服务和 OTA 初始化。启用 BLE 的构建还会等待广播成功或收到入站连接，最多五秒。自检通过后标记 `confirmed`。初始化阻塞超过三十秒会复位，首启失败或确认前复位会触发引导回滚。[ESP-IDF 应用回滚](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32s3/api-reference/system/ota.html#app-rollback)

## 复测

有串口和设备 IP 路由的主机可用以下命令执行 Wi-Fi 真机升级。测试包括会话隔离、错位分块、部分写入后取消、完整重传以及重启确认。测试会安装传入的高版本固件。

```sh
python tests/wifi_ota_hardware_test.py --port /dev/ttyACM1 --image build/ota/m5_sticks3.bin
```

主机 CTest 中的 `ota_backend_tests` 和 `ble_ota_tests` 分别覆盖写入状态机、跨重启结果，以及 GATT 分片、断开与并发。OTA 核心及 BLE 协议来自 `espc3-integrated` 的 `0a2b3fa`，各组件附原 MIT 许可。

### 2026-12-04 实机记录

- ESP-IDF 5.5.4 在 8 MiB StickS3 上完成 USB 基线迁移。Wi-Fi API 和 Chrome 的 `/ota` 页面均完成整包上传、重启和首启确认。
- 摘要正确但签名损坏的镜像被拒绝。另一份签名测试镜像在首启确认前主动复位，设备自动回到 `ota_0` 上的 `1.1.1`，报告 `rolled_back`。
- 关闭 Wi-Fi，从 `1.1.1` 通过 BLE 安装正式 `1.1.2`。Linux 主机协商到 11.25 ms 连接间隔，2,101,248 字节写入用时约 393 秒。从开始上传到重连并确认 `ota_1` 新版本共约 400 秒。重启后设备用原配置重新接入 Wi-Fi。
