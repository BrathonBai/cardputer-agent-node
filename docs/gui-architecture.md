# Cardputer GUI 系统文档

> 本文档记录 GUI 架构设计、Bug 分析与修复详情。
> 维护者参考用。

---

## 屏幕规格

- 型号：ST7789V2
- 分辨率：240 × 135 px
- 总像素：32,400 px

---

## 核心架构：双层绘制

GUI 系统采用**状态静态背景 + 动画帧分离**的双层绘制策略：

### 原则

| 操作 | 时机 | 说明 |
|------|------|------|
| `fillScreen(BLACK)` + 画完整背景 | **状态切换时** `setState()` | 只调一次 |
| 局部重绘动画元素 | **每帧** `update()` | 不清屏，擦旧+画新 |

### 为什么不能每帧 fillScreen

ESP32 上的 GFX 库（ LovyanGFX / M5GFX）是单缓冲的。
每帧 `fillScreen` + 重绘会导致：
- 明显闪烁（LCD 清屏 ~黑 → 重绘 → 可见撕裂）
- 刷新率下降
- 部分像素状态残留

### 局部重绘技术

动画元素在 `update()` 中用**上一帧坐标**先画 `COLOR_BLACK` 覆盖旧图形，再画新位置，实现"隐形更新"：

```cpp
// 擦除上一帧
M5Cardputer.Display.drawLine(cx, cy, _prevPx, _prevPy, COLOR_BLACK);
M5Cardputer.Display.fillCircle(_prevPx, _prevPy, 5, COLOR_BLACK);
// 画新位置
M5Cardputer.Display.drawLine(cx, cy, px, py, COLOR_CYAN);
M5Cardputer.Display.fillCircle(px, py, 4, COLOR_CYAN);
_prevPx = px; _prevPy = py;
```

需要 `_prevXXX` 静态变量追踪上一帧状态。

### 动画帧节流

不是每帧都刷新动画，减小 GFX 压力：

```cpp
if (frameCount % 3 != 0) return;  // 每 3 帧刷新一次（约 16fps）
```

---

## 文件结构

```
gui.h      — 类定义、枚举、公开接口
gui.cpp    — 所有实现
```

---

## GUI 类设计

### 枚举：AgentState

```cpp
enum AgentState {
    AGENT_BOOT,             // 启动中
    AGENT_CONNECTING_WIFI,  // 连接 WiFi
    AGENT_PROVISIONING,     // 配网模式（等待 wifi,<ssid>,<pass>）
    AGENT_CONNECTING_SERVER,// 连接 Bridge 中转服务
    AGENT_IDLE,             // 空闲，等待按键
    AGENT_LISTENING,        // 按住 KEY 录音中
    AGENT_THINKING,         // 等待 host agent 回复
    AGENT_SPEAKING,         // 播放 TTS 音频
    AGENT_ERROR             // 出错
};
```

### 公开接口

```cpp
AgentGUI();           // 构造函数
void begin();         // 初始化（从 setup() 调用）
void update();        // 每 loop() 调用一次，驱动动画
void setState(AgentState state);  // 状态切换（清屏 + 画背景）
void showReply(const String& text);   // 显示 agent 文字回复（overlay）
void showError(const String& msg);    // 显示错误
```

### 私有成员

```cpp
AgentState currentState;    // 当前状态
int screenW, screenH;        // 屏幕尺寸（begin 时获取：240×135）
uint32_t frameCount;         // 帧计数（每 update() ++）
String currentReplyText;    // 回复文字（用于底部 overlay）
bool showReplyText;         // 是否显示回复
String currentErrorMsg;     // 错误消息
```

---

## 各状态 UI 详解

### IDLE（空闲）
- **静态背景**：`fillScreen(BLACK)` → AGENT 标题 → 笑脸 → "KEY to talk"
- **动画**：外圆半径每 8 帧呼吸一次（±2px），无清屏

### LISTENING（按住 KEY 录音中）
- **静态背景**：标题 "Listening" + "Release to send"
- **动画**：7 根波形柱，sin 函数驱动高度，局部刷新（擦旧→画新）
- **触发**：按键按下（`keyJustPressed && state == IDLE`）
- **退出**：按键松开（`!keyDown && state == LISTENING`）

### THINKING（等待 host agent 回复）
- **静态背景**：标题 "Thinking" + 三个同心圆骨架 + "Processing..."
- **动画**：旋转指针（角度 = `frameCount × 4 % 360`），局部刷新
- **进入**：TCP 收到 `{"type":"thinking"}` 或 `{"type":"status","thinking":true}`

### SPEAKING（播放 TTS 音频）
- **静态背景**：标题 "Speaking" + "Playing audio"
- **动画**：4 个扩散脉冲环 + 中心心跳圆
- **进入**：收到 `{"type":"pcm",...}` 音频帧
- **退出**：收到 `{"type":"done"}` 或 20 秒超时

### CONNECTING_WIFI / CONNECTING_SERVER
- **静态背景**：标题 + "Connecting..."
- **动画**：三个不同颜色跳动圆点（相位错开）

### PROVISIONING（配网模式）
- **静态背景**：WiFi SETUP 标题 + 串口命令提示
- **动画**：`...` 每 30 帧闪烁一次

### ERROR
- **静态背景**：红色 ERROR 标题 + 错误信息 + "Check WiFi & Bridge"
- **动画**：右上角红色指示灯每 20 帧切换亮/灭

---

## Bug 修复历史

### Bug 1: 每帧 fillScreen 导致闪烁（严重）

**发现版本**：初版 gui.cpp
**症状**：所有状态切换时屏幕明显闪烁撕裂
**根因**：`drawListeningUI()` 等函数在 `setState()` 里调完之后，`update()` 里又被每帧调用，每次都 `fillScreen(BLACK)`
**修复**：拆分为 `drawXxxStatic()`（setState时调用）和 `drawXxxAnim()`（update时调用），后者不清屏只局部重绘

### Bug 2: 动画根本不工作（严重）

**发现版本**：初版 gui.cpp
**症状**：Thinking/Speaking/Listening 进入后屏幕完全静止
**根因**：`update()` 里根本没调用任何 draw 方法，loop 里也没有调用 `gui->update()`
**修复**：在 `bridge_firmware.cpp` 的 `loop()` 中添加 `gui->update()`，动画函数重写为逐帧驱动

### Bug 3: 文字回复被 IDLE 覆盖（中等）

**发现版本**：初版 gui.cpp
**症状**：agent 回复文字闪一下就消失了
**根因**：
```cpp
else if (strcmp(type, "text") == 0) {
    gui->showReply(text);     // 显示
    updateState(AGENT_IDLE);  // 立即切走 → fillScreen(BLACK) → 文字没了
}
```
**修复**：收到 `text` 只调用 `showReply()`，不切换状态；另加 `replyShowMs` 超时机制，4 秒后自动清除 overlay

### Bug 4: static dots 变量跨函数污染（中等）

**发现版本**：初版 gui.cpp
**症状**：Provisioning 的 loading 点动画和 Connecting 的点动画相互干扰
**根因**：`showProvisioningInfo()` 和 `drawConnectingUI()` 共用同一个 `static int dots`
**修复**：每个函数有独立的 `_prevDotR[]` 数组，不再共享

### Bug 5: 颜色值写错（轻微）

**发现版本**：初版 gui.cpp
**症状**：`DARK_GRAY` 用的是 `0x4208`（实际是橄榄绿）
**根因**：误填了 RGB565 表里相近的值
**修复**：定义为 `COLOR_GRAY = 0x4A49`

### Bug 6: 构造函数未初始化 gui 指针（严重）

**发现版本**：初版 gui.cpp
**症状**：`WiFiProv::handleSerial()` 里 `gui->showProvisioningInfo()` crash
**根因**：
```cpp
AgentGUI* gui = nullptr;  // 全局空指针
// setup() 里只调用了 gui->begin()
// 没有 new AgentGUI() → gui 永远是 nullptr
```
**修复**：
```cpp
// setup() 里
gui = new AgentGUI();
gui->begin();
```

### Bug 7: TCP 音频帧发送未 flush（中等）

**发现版本**：bridge_firmware.cpp
**症状**：音频帧发到 TCP buffer 但没真正发出去，bridge 收不到
**根因**：`tcp_client.print(json)` 是异步的，不等发送完成就 return
**修复**：在 `sendAudio()` 和发 played 确认帧后加 `tcp_client.flush()`

### Bug 8: Bridge IP 写死（严重，运行时问题）

**发现版本**：bridge_firmware.cpp
**症状**：Cardputer TCP 连接永远失败
**根因**：默认 bridge host 曾被硬编码为固定局域网地址
**修复**：配网时通过串口命令 `bridge,<host>,<port>` 动态配置，写入 Preferences 持久化。示例：`bridge,192.168.1.200,8766`
**状态**：✅ 已完成

---

## bridge_firmware.cpp 中 GUI 的调用约定

```cpp
void setup() {
    gui = new AgentGUI();
    gui->begin();          // 初始化屏幕
    gui->setState(AGENT_BOOT);
    // ...
    gui->setState(AGENT_IDLE);
}

void loop() {
    M5Cardputer.update();
    gui->update();         // 每帧驱动动画（约 50fps，delay 20ms）
    
    // 状态切换用 setState()
    if (something) updateState(AGENT_LISTENING);
    
    // 错误用 showError()
    if (error) gui->showError("Bridge failed");
    
    // 文字回复用 showReply()（不切状态）
    if (type == "text") gui->showReply(text);
}
```

---

## 颜色常量表

| 常量名 | 值 | 实际颜色 |
|--------|-----|---------|
| `COLOR_GREEN` | `0x0725` | 绿色 |
| `COLOR_YELLOW` | `0x07E0` | 黄色 |
| `COLOR_CYAN` | `0x07FF` | 青色 |
| `COLOR_RED` | `0xF800` | 红色 |
| `COLOR_WHITE` | `0xFFFF` | 白色 |
| `COLOR_BLACK` | `0x0000` | 黑色 |
| `COLOR_GRAY` | `0x4A49` | 深灰 |
| `COLOR_DIM` | `0x2104` | 暗绿（装饰用）|

---

## 性能数据

- 固件 RAM 占用：50.8 KB / 328 KB（15.5%）
- 固件 Flash 占用：931 KB / 6.5 MB（14.2%）
- 帧率：~50fps（delay 20ms / loop）
- 动画更新频率：每 3~10 帧刷新一次（减轻 GFX 负担）
