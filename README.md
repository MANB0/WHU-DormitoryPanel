# 武汉大学学生宿舍 ESP32-4848S040 控制面板

**Clean 版**基于 `ae6eab7`。查看[本次改动、测试和使用限制](docs/CLEAN.md)、[联网和选房说明](docs/RELIABILITY.md)。此源码包不含学校接口配置。缺少配置时请保留面板上的原固件。

面向武汉大学学生宿舍场景和 4 英寸 `ESP32-4848S040`（ESP32-S3、480×480、GT911）的独立触控固件。固件不依赖 Home Assistant、NAS 或常驻浏览器，主界面保留美的空调红外遥控和宿舍电费两个模块。

> 当前电费接口适配武汉大学水电服务平台。平台接口、字段或支付流程变化后，相关功能可能需要同步维护。
>
> **空调兼容性：当前仅支持美的空调。** 固件内置的 Midea 标准协议和 Coolix 兼容协议只用于适配不同型号的美的空调，尚未实现格力、海尔、奥克斯等其他品牌的红外控制。

## 实物与接线

| 面板外观参考 | HS-S29A 红外模块实拍 |
|---|---|
| ![ESP32-4848S040 面板外观参考](docs/images/panel-reference.jpg) | ![HS-S29A 红外发射模块实拍](docs/images/ir-module-real.jpg) |

![ESP32-4848S040 与 HS-S29A 接线示意图](docs/images/wiring-ir.svg)

详细引脚、安全注意事项和上电顺序见 [红外模块接线说明](docs/WIRING.md)。

## 已实现功能

- 全局深色触控界面，开机进入空调/电费双模块主页。
- Wi‑Fi 扫描、SSID 选择、屏幕键盘输入密码、自动重连和 NVS 保存。
- 美的空调红外控制：可试发 Midea 标准协议和 Coolix 兼容协议，保存有效方案并控制开关、温度和模式；当前不支持其他品牌空调。
- 直接从学校平台读取区域、建筑、楼层和房间级联选项，房间选择保存在 NVS。
- 查询剩余电费、昨日用量和历史欠费，每 30 分钟自动刷新。“刷新时间”显示本次余额查询成功时的北京时间。
- 缴费前确认房间、金额和渠道。微信与支付宝的渠道确认和电费到账分开显示。重启后保留未完成订单，不自动重新下单。
- 网络结果缓存；临时离线时仍能展示最近一次成功查询值。

## 硬件基线

- ESP32-S3，16 MB Flash，8 MB OPI PSRAM
- ST7701 480×480 RGB 显示屏
- GT911 电容触摸：SDA GPIO19、SCL GPIO45
- 背光 PWM：GPIO38
- 红外发送：GPIO43 / U0TXD
- 红外模块：Hello STEM HS-S29A（`S / V / G`）

## 快速开始

1. 安装 [PlatformIO](https://platformio.org/) 与 Git。
2. 克隆仓库并进入项目目录。
3. 将 `include/local_config.example.h` 复制为 `include/local_config.h`，仅填写你获授权使用的学校接口配置。该文件已被 Git 忽略。
4. 编译：

   ```bash
   pio run
   ```

5. 断开 220V 和红外模块信号线，只通过 USB 连接面板，然后刷写：

   ```bash
   pio run --target upload --upload-port COM5
   ```

   Linux/macOS 请将 `COM5` 替换为实际串口。

6. 首次启动后先进入“网络设置”，联网后在电费页面选择房间；使用美的空调时，可在空调页面逐个试发候选协议并保存有效方案。

更完整的环境说明见 [构建与刷写](docs/BUILDING.md)。

## 目录

```text
├─ src/                 主程序、校园电费客户端、SM3 与中文字体
├─ include/             LVGL、触摸、电费接口与本地配置模板
├─ lib/                 已验证的 Arduino_GFX、LVGL、micro-ecc 本地版本
├─ docs/                构建、接线和图片资料
├─ tools/               字体生成与串口监听辅助工具
├─ tests/               离线单元测试、接口模拟和 480×480 LVGL 模拟器
├─ platformio.ini       PlatformIO 环境
└─ partitions.csv       16 MB Flash 分区表
```

## 隐私与安全

- 仓库不包含 Wi‑Fi 密码、实际房间、订单、支付会话或学校接口凭据。
- Wi‑Fi 和房间选择保存在设备 NVS；未启用 Flash Encryption 时不应视为加密存储。
- 学校查询入口目前使用明文 HTTP，数据在传输途中缺少服务器身份验证与防篡改保护。
- 缴费涉及真实资金。面板不会保存支付 Cookie 或二维码。遇到中断或状态不明，先核对学校记录和付款渠道账单，避免重复缴费。
- 不要把 220V 接到 ESP32、红外模块或低压排针。市电接线应由具备资质的人员完成。

漏洞与敏感信息报告方式见 [SECURITY.md](SECURITY.md)。

## 第三方组件

本项目包含或依赖 Arduino_GFX、LVGL、micro-ecc 与 IRremoteESP8266。各组件仍受其原许可证约束，详见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。仓库当前未对原创部分授予额外的统一开源许可证。

## 免责声明

本项目为个人学习与设备适配成果，与武汉大学、支付渠道、乐鑫、面板厂商及红外模块厂商均无隶属或官方合作关系。使用者应确保自己有权访问所选房间和支付接口，并自行承担接线、设备损坏、支付与接口变更风险。
