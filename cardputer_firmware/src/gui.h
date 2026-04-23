/**
 * gui.h - Cardputer Screen UI
 * 
 * 架构：
 *   setState()  → fillScreen + 画完整静态背景（只在状态切换时调用）
 *   update()    → 每帧调用，只更新动画元素（局部重绘，不清屏）
 */

#ifndef GUI_H
#define GUI_H

#include <Arduino.h>
#include <M5Cardputer.h>

enum AgentState {
    AGENT_BOOT,
    AGENT_CONNECTING_WIFI,
    AGENT_PROVISIONING,
    AGENT_CONNECTING_BRIDGE,
    AGENT_IDLE,
    AGENT_LISTENING,
    AGENT_THINKING,
    AGENT_REPLY,
    AGENT_SPEAKING,
    AGENT_INSTALLER,
    AGENT_ERROR
};

class AgentGUI {
public:
    AgentGUI();
    
    void begin();
    void update();   // 每 loop() 调用，驱动动画帧（不清屏）
    
    void setState(AgentState state);
    void setTranscript(const String& text);
    void showReply(const String& text);
    void hideReply();
    void showComposer(const String& text);
    void hideComposer();
    bool isComposerVisible() const;
    void showError(const String& msg);
    bool isReplyVisible() const;

private:
    AgentState currentState = AGENT_BOOT;
    int screenW = 0;
    int screenH = 0;
    uint32_t frameCount = 0;
    String currentReplyText = "";
    bool showReplyText = false;
    bool replyDirty = false;
    String currentComposeText = "";
    bool showComposeBox = false;
    bool composeDirty = false;
    String currentErrorMsg = "";
    
    // --- 状态静态背景（setState 时画一次）---
    void drawIdleStatic();
    void drawListeningStatic();
    void drawThinkingStatic();
    void drawReplyStatic();
    void drawSpeakingStatic();
    void drawConnectingStatic(const char* text, uint16_t color);
    void drawProvisioningStatic();
    
    // --- 动画帧（update 时每帧画，只更新变化部分）---
    void drawIdleAnim();
    void drawListeningAnim();
    void drawThinkingAnim();
    void drawSpeakingAnim();
    void drawConnectingAnim();
    void drawProvisioningAnim();
    void drawErrorAnim();
    
    // --- 基础绘图 ---
    void drawOrionFaceStatic(int cx, int cy, uint16_t color, int size);
    void drawOrionFace(int cx, int cy, uint16_t color, int size);
    void drawWaveformBars(int cx, int cy, int count, uint16_t color);
    void drawExpandingRings(int cx, int cy, uint16_t color);
    void drawReplyOverlay();
    void drawComposeOverlay();
    void clearReply();
    void clearComposer();
    void drawReplyLine(const String& text, int x, int y, bool useCnFont);
    
    // 颜色
    static constexpr uint16_t COLOR_GREEN   = 0x0725;
    static constexpr uint16_t COLOR_YELLOW  = 0x07E0;
    static constexpr uint16_t COLOR_CYAN    = 0x07FF;
    static constexpr uint16_t COLOR_RED     = 0xF800;
    static constexpr uint16_t COLOR_WHITE   = 0xFFFF;
    static constexpr uint16_t COLOR_BLACK   = 0x0000;
    static constexpr uint16_t COLOR_GRAY    = 0x4A49;
    static constexpr uint16_t COLOR_DIM     = 0x2104;
};

extern AgentGUI* gui;

#endif // GUI_H
