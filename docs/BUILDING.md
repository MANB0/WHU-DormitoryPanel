# 构建与刷写

## 环境

- PlatformIO Core 或 VS Code + PlatformIO IDE
- 支持数据传输的 USB‑C 线
- Python 由 PlatformIO 自动管理即可

项目环境名为 `esp32-4848s040`，使用 `espressif32@6.12.0` 和 Arduino-ESP32 2.0.17。

## 本地配置

复制配置模板：

```powershell
Copy-Item include/local_config.example.h include/local_config.h
```

只在 `include/local_config.h` 中填写你获授权使用的接口值。该文件不会被 Git 收录。Wi‑Fi 密码和房间不需要写入源码，均从屏幕配置并保存到 NVS。

没有本地接口配置时固件仍能编译，Wi‑Fi 和红外功能可用，但电费登录会返回“未配置接口凭据”。

## 编译

```powershell
pio run
```

若中国大陆网络环境下依赖下载失败，可先在一台联网电脑执行一次 `pio run` 填充 PlatformIO 缓存，再复制 `.platformio/packages` 和 `.platformio/platforms` 中对应版本；不要把本机绝对路径写回 `platformio.ini`。

## 刷写

1. 断开 220V。
2. 断开 HS-S29A 的 `S` 信号线；GPIO43 同时是 UART0 TX，刷写和启动阶段会产生串口波形。
3. 仅使用 USB 给面板供电。
4. 查找串口并刷写：

   ```powershell
   pio device list
   pio run --target upload --upload-port COM5
   ```

5. 如需核对 ROM 启动记录，请保持红外信号线断开。应用日志默认关闭，不会输出 Wi‑Fi、房间或订单详情。

   ```powershell
   pio device monitor --port COM5 --baud 115200
   ```

刷写成功、面板进入主界面后，再断电恢复红外信号线。

## 首次配置顺序

1. 网络设置 → 扫描 → 选择 SSID → 输入密码 → 连接。
2. 电费 → 房间设置 → 依次选择区域、建筑、楼层/单元和房间。
3. 美的空调 → 红外型号设置 → 逐个试发 Midea/Coolix 候选协议 → 确认有效方案。当前版本不支持其他品牌空调。
4. 使用[离线模拟器](CLEAN.md)验证流程。实际缴费前在学校平台核对房间、金额和历史订单。状态不明确时不要重复支付。
