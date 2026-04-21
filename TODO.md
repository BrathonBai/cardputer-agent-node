# Cardputer Agent - 待办

## 已完成

- [x] 项目架构设计
- [x] 中转服务 v2 (Python) — MP3→PCM 转换、sessions_send、Whisper、TTS
- [x] PlatformIO platformio.ini
- [x] PDM 麦克风驱动 (I2S0 PDM 模式)
- [x] AudioPlayer 驱动 (I2S1 TX 模式)
- [x] BLE WiFi 配网模块 (WiFiProv)
- [x] 屏幕 UI (gui) — 双层绘制防闪烁架构
- [x] GUI 架构文档（见 docs/gui-architecture.md）

## 待完成 / 待确认

- [ ] WiFi 配网页面（首次配网）
  - 需要一个简单 HTML 配网页面，或用 BLE App 配网
  - 确认 ESP BLE Prov 配网流程

- [ ] PDM CLK ↔ I2S1 WS 引脚复用
  - 理论上录音和播放不同时进行，可以分时复用
  - 需要在 firmware 里正确切换引脚模式
  - **风险**: 可能存在时钟冲突，需实测

- [ ] ESP32 ffmpeg 替代方案
  - 如果 TTS 用 PCM 而非 MP3，设备端不需要解码
  - 当前方案：中转服务已转 PCM 发过来
  - **结论**: 设备端不需要 MP3 解码库 ✅

- [ ] 中转服务 sessions_send 实现
  - Gateway WebSocket 认证需要正确处理
  - 需要实际测试 `OPENCLAW_GATEWAY_TOKEN` 是否能正常调用 sessions.send

- [ ] Firmware 中 proto 简化
  - 当前 JSON + base64 效率低
  - 改为二进制帧协议（hex 或 raw PCM）

## 待测试

- [ ] 在 PC 上运行 `python bridge_service/bridge.py`
- [ ] 用 PlatformIO 编译固件
- [ ] 烧录到 Cardputer ADV
- [ ] BLE 配网流程
- [ ] 端到端语音对话测试

## 踩坑记录

### GUI 系统已知 Bug（已修复）

详见 `docs/gui-architecture.md`，核心修复：
- ✅ 动画不工作（update 未在 loop 中调用）
- ✅ 每帧 fillScreen 闪烁（拆分为 static/anim 双层）
- ✅ 文字回复被 IDLE 覆盖（overlay + timeout 机制）
- ✅ gui 指针未初始化（new AgentGUI()）
- ✅ TCP 音频帧未 flush

### ⚠️ Bridge IP 写死（待修复）
- 默认 bridge host 应保持通用，不应写入个人局域网地址

### ⚠️ SPM1423 是 PDM 麦克风**：固件已用 I2S_PDM 模式采集
⚠️ **G43 引脚复用**：I2S0 PDM CLK 和 I2S1 WS 共用，录音/播放不同时进行即可
⚠️ **MP3 解码**：中转服务已转 PCM，设备端无需解码库
⚠️ **WiFi 配网**：BLE Prov 需要手机 App 配合，或另写配网页面

## 文件列表

```
cardputer-agent/
├── README.md
├── TODO.md
├── bridge_service/
│   ├── bridge.py        ← 中转服务 v2
│   └── requirements.txt
└── cardputer_firmware/
    ├── platformio.ini
    ├── bridge_firmware.cpp ← 主程序
    ├── PDM Mic.h / .cpp   ← 麦克风
    ├── AudioPlayer.h / .cpp ← 扬声器
    ├── WiFiProv.h / .cpp  ← 配网
    └── gui.h / .cpp       ← UI
```
