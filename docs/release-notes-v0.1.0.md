# Release Notes v0.1.0

首个公开发布版本。

## 概述

`Cardputer Agent Node` 是一个基于 M5Stack Cardputer ADV 的便携式 Agent 节点原型。

这个版本验证了一条轻量链路：

```text
Cardputer voice input
-> local Python bridge
-> OpenClaw transcription + session messaging
-> Cardputer text reply
```

## 本版本包含

- Cardputer 端录音与 Wi‑Fi 连接
- Python bridge 中转服务
- OpenClaw 音频转写接入
- 独立的 `cardputer` session
- 屏幕状态与文本回复显示
- 基础重连逻辑
- 适合公开仓库的通用默认配置

## 公开发布清理项

本版本已经移除或泛化：
- 私有品牌名称
- 个人 Wi‑Fi 信息
- 个人局域网 IP
- 本地缓存与构建产物
- 仓库内显式 token / 私有默认值

## 适用场景

- 便携 Agent 节点方向验证
- 可穿戴 Agent 终端原型
- 设备端最小交互方案验证
- 更完整硬件节点之前的过渡实现

## 已知限制

- 依赖宿主机 OpenClaw 环境
- 长回复在小屏幕上会做截断显示
- 当前主流程是语音输入、文本输出
- 不是最终产品级固件

## 建议的 GitHub Release 标题

```text
v0.1.0 - First public release of Cardputer Agent Node
```

## 建议的 GitHub Release 简介

```text
First public release of a lightweight Cardputer-based agent node.
This version captures voice on-device, relays audio to a local bridge,
uses OpenClaw for transcription and session messaging, and displays text replies on screen.
```

## 发布前最后检查

- 确认 git 历史中没有旧敏感信息
- 确认不上传 `.pio/`、`.venv/`、`__pycache__/`
- 确认 README 与文档都使用通用命名
- 确认默认 bridge host 不指向个人内网地址
- 确认仓库截图或录屏里没有私人信息
