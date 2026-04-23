/**
 * gui.cpp - Cardputer Screen UI (修复闪烁版)
 * 
 * 策略：
 *   - setState() 时 fillScreen + 画完整静态背景（只调一次）
 *   - update() 只在动画帧重绘变化的元素（不清屏）
 *   - 用 dirty flag 区分"刚进状态"和"动画中"
 */

#include "gui.h"

AgentGUI* gui = nullptr;

namespace {

constexpr int REPLY_BOX_X = 4;
constexpr int REPLY_BOX_Y_OFFSET = 44;
constexpr int REPLY_BOX_HEIGHT = 40;
int _prevHeights[7] = {0};
int _prevPx = 0;
int _prevPy = 0;
int _prevRings[4] = {0};
int _prevDotR[3] = {0, 0, 0};

bool containsNonAsciiUtf8(const String& text) {
    for (size_t i = 0; i < text.length(); ++i) {
        if (static_cast<uint8_t>(text[i]) & 0x80) {
            return true;
        }
    }
    return false;
}

size_t utf8CharLen(uint8_t lead) {
    if ((lead & 0x80) == 0x00) return 1;
    if ((lead & 0xE0) == 0xC0) return 2;
    if ((lead & 0xF0) == 0xE0) return 3;
    if ((lead & 0xF8) == 0xF0) return 4;
    return 1;
}

String trimAsciiSpacesCopy(String value) {
    value.trim();
    return value;
}

String normalizeReplyTextForDisplay(const String& input, size_t maxChars) {
    String text = input;
    text.replace("\r", " ");
    text.replace("\n", " ");
    text.trim();

    String normalized;
    normalized.reserve(text.length());
    bool previousWasSpace = false;

    for (size_t idx = 0; idx < text.length();) {
        const uint8_t lead = static_cast<uint8_t>(text[idx]);
        const size_t charLen = std::min(utf8CharLen(lead), text.length() - idx);
        const String glyph = text.substring(idx, idx + charLen);
        idx += charLen;

        const bool isAsciiSpace = (glyph == " ");
        if (charLen >= 4) {
            if (!previousWasSpace && normalized.length() > 0) {
                normalized += " ";
                previousWasSpace = true;
            }
            continue;
        }

        if (isAsciiSpace) {
            if (previousWasSpace || normalized.length() == 0) {
                continue;
            }
            normalized += " ";
            previousWasSpace = true;
        } else {
            normalized += glyph;
            previousWasSpace = false;
        }

        if (normalized.length() >= maxChars) {
            break;
        }
    }

    normalized.trim();
    return normalized;
}

std::vector<String> wrapUtf8Text(lgfx::LGFX_Device& display, const String& text, int maxWidth, int maxLines) {
    std::vector<String> lines;
    String remaining = text;
    remaining.trim();

    while (remaining.length() > 0 && static_cast<int>(lines.size()) < maxLines) {
        String line;
        String lastBreakCandidate;
        size_t lastBreakRemainingIndex = 0;
        size_t idx = 0;

        while (idx < remaining.length()) {
            const uint8_t lead = static_cast<uint8_t>(remaining[idx]);
            const size_t charLen = std::min(utf8CharLen(lead), remaining.length() - idx);
            const String glyph = remaining.substring(idx, idx + charLen);
            const String candidate = line + glyph;

            if (!line.isEmpty() && display.textWidth(candidate) > maxWidth) {
                if (!lastBreakCandidate.isEmpty()) {
                    line = lastBreakCandidate;
                    idx = lastBreakRemainingIndex;
                }
                break;
            }

            line = candidate;
            idx += charLen;

            if (glyph == " ") {
                lastBreakCandidate = line;
                lastBreakRemainingIndex = idx;
            }
        }

        if (line.isEmpty()) {
            line = remaining.substring(0, std::min<size_t>(remaining.length(), 1));
            idx = line.length();
        }

        line = trimAsciiSpacesCopy(line);
        if (line.isEmpty()) {
            remaining = trimAsciiSpacesCopy(remaining.substring(idx));
            continue;
        }

        lines.push_back(line);
        remaining = trimAsciiSpacesCopy(remaining.substring(idx));
    }

    if (remaining.length() > 0 && !lines.empty()) {
        String& last = lines.back();
        while (last.length() > 0 && display.textWidth(last + "..") > maxWidth) {
            size_t newLen = last.length() - 1;
            while (newLen > 0 && (static_cast<uint8_t>(last[newLen]) & 0xC0) == 0x80) {
                --newLen;
            }
            last = last.substring(0, newLen);
            last = trimAsciiSpacesCopy(last);
        }
        last += "..";
    }

    return lines;
}

void resetAnimationCaches() {
    _prevHeights[0] = 0;
    _prevHeights[1] = 0;
    _prevHeights[2] = 0;
    _prevHeights[3] = 0;
    _prevHeights[4] = 0;
    _prevHeights[5] = 0;
    _prevHeights[6] = 0;
    _prevPx = 0;
    _prevPy = 0;
    _prevRings[0] = 0;
    _prevRings[1] = 0;
    _prevRings[2] = 0;
    _prevRings[3] = 0;
    _prevDotR[0] = 0;
    _prevDotR[1] = 0;
    _prevDotR[2] = 0;
}

}  // namespace

// ==================== 构造函数 ====================
AgentGUI::AgentGUI()
    : screenW(0), screenH(0), frameCount(0),
      showReplyText(false), replyDirty(false), currentState(AGENT_BOOT)
{
}

// ==================== 初始化 ====================
void AgentGUI::begin() {
    M5Cardputer.Display.setRotation(1);
    M5Cardputer.Display.setBrightness(255);
    M5Cardputer.Display.fillScreen(COLOR_BLACK);
    screenW = M5Cardputer.Display.width();
    screenH = M5Cardputer.Display.height();
    gui = this;
    frameCount = 0;
    
    Serial.printf("GUI: screen=%dx%d\n", screenW, screenH);
}

// ==================== 每帧更新（只更新动画，不清屏）====================
void AgentGUI::update() {
    frameCount++;
    
    switch (currentState) {
        case AGENT_IDLE:
            drawIdleAnim();       // 只画会动的部分（呼吸效果）
            break;
        case AGENT_LISTENING:
            drawListeningAnim();  // 只画波形，不清屏
            break;
        case AGENT_THINKING:
            drawThinkingAnim();   // 只画旋转指针，不清屏
            break;
        case AGENT_REPLY:
            drawIdleAnim();
            break;
        case AGENT_SPEAKING:
            drawSpeakingAnim();   // 只画扩散环，不清屏
            break;
        case AGENT_INSTALLER:
            break;
        case AGENT_CONNECTING_WIFI:
        case AGENT_CONNECTING_BRIDGE:
            drawConnectingAnim(); // 跳动圆点
            break;
        case AGENT_PROVISIONING:
            drawProvisioningAnim();
            break;
        case AGENT_ERROR:
            drawErrorAnim();
            break;
        case AGENT_BOOT:
        default:
            break;
    }
    
    // 回复对话框覆盖层
    if (replyDirty && showReplyText && currentReplyText.length() > 0 && !showComposeBox) {
        drawReplyOverlay();
        replyDirty = false;
    }
    if (composeDirty && showComposeBox) {
        drawComposeOverlay();
        composeDirty = false;
    }
}

// ==================== 状态切换（清屏 + 画完整背景）====================
void AgentGUI::setState(AgentState state) {
    currentState = state;
    frameCount = 0;
    resetAnimationCaches();
    if (state == AGENT_BOOT || state == AGENT_PROVISIONING || state == AGENT_LISTENING || state == AGENT_ERROR) {
        clearReply();
        clearComposer();
    }
    
    // 每个状态都是全新的干净画面
    M5Cardputer.Display.fillScreen(COLOR_BLACK);
    
    switch (state) {
        case AGENT_BOOT:
            drawOrionFace(screenW / 2, screenH / 2, COLOR_GREEN, 30);
            M5Cardputer.Display.setTextColor(COLOR_WHITE);
            M5Cardputer.Display.setTextSize(1);
            M5Cardputer.Display.drawString("AGENT v0.2", screenW / 2 - 25, screenH - 18);
            break;
            
        case AGENT_CONNECTING_WIFI:
            drawConnectingStatic("WiFi", COLOR_WHITE);
            break;
            
        case AGENT_PROVISIONING:
            drawProvisioningStatic();
            break;
            
        case AGENT_CONNECTING_BRIDGE:
            drawConnectingStatic("Bridge", COLOR_WHITE);
            break;
            
        case AGENT_IDLE:
            drawIdleStatic();
            break;
            
        case AGENT_LISTENING:
            drawListeningStatic();
            break;
            
        case AGENT_THINKING:
            drawThinkingStatic();
            break;

        case AGENT_REPLY:
            drawReplyStatic();
            break;
            
        case AGENT_SPEAKING:
            drawSpeakingStatic();
            break;

        case AGENT_INSTALLER:
            M5Cardputer.Display.setTextColor(COLOR_GREEN);
            M5Cardputer.Display.setTextSize(2);
            M5Cardputer.Display.drawString("Installer", 5, 4);
            break;
            
        case AGENT_ERROR:
            M5Cardputer.Display.setTextColor(COLOR_RED);
            M5Cardputer.Display.setTextSize(2);
            M5Cardputer.Display.drawString("ERROR", screenW / 2 - 30, 4);
            break;
    }

    if (showReplyText && currentReplyText.length() > 0 && !showComposeBox) {
        replyDirty = true;
    }
    if (showComposeBox) {
        composeDirty = true;
    }
}

void AgentGUI::setTranscript(const String& text) {
    (void)text;
}

void AgentGUI::showReply(const String& text) {
    currentReplyText = text;
    showReplyText = true;
    replyDirty = true;
}

void AgentGUI::hideReply() {
    if (!showReplyText && currentReplyText.length() == 0) {
        return;
    }
    const int boxX = REPLY_BOX_X;
    const int boxY = screenH - REPLY_BOX_Y_OFFSET;
    const int boxW = screenW - 8;
    const int boxH = REPLY_BOX_HEIGHT;
    clearReply();
    M5Cardputer.Display.fillRect(boxX, boxY, boxW, boxH, COLOR_BLACK);
    if (currentState == AGENT_IDLE) {
        M5Cardputer.Display.setTextColor(COLOR_GRAY);
        M5Cardputer.Display.setTextSize(1);
        M5Cardputer.Display.drawString("BtnA talk / Fn+I flash", screenW / 2 - 58, screenH - 18);
    } else if (currentState == AGENT_THINKING) {
        M5Cardputer.Display.setTextColor(COLOR_GRAY);
        M5Cardputer.Display.setTextSize(1);
        M5Cardputer.Display.drawString("Processing...", screenW / 2 - 35, screenH - 18);
    } else if (currentState == AGENT_LISTENING) {
        M5Cardputer.Display.setTextColor(COLOR_GRAY);
        M5Cardputer.Display.setTextSize(1);
        M5Cardputer.Display.drawString("Release to send", screenW / 2 - 35, screenH - 18);
    }
}

void AgentGUI::showComposer(const String& text) {
    currentComposeText = text;
    showComposeBox = true;
    composeDirty = true;
}

void AgentGUI::hideComposer() {
    if (!showComposeBox && currentComposeText.length() == 0) {
        return;
    }
    const int boxX = REPLY_BOX_X;
    const int boxY = screenH - REPLY_BOX_Y_OFFSET;
    const int boxW = screenW - 8;
    const int boxH = REPLY_BOX_HEIGHT;
    clearComposer();
    M5Cardputer.Display.fillRect(boxX, boxY, boxW, boxH, COLOR_BLACK);
    if (showReplyText && currentReplyText.length() > 0) {
        replyDirty = true;
        drawReplyOverlay();
        replyDirty = false;
        return;
    }
    if (currentState == AGENT_IDLE || currentState == AGENT_REPLY) {
        M5Cardputer.Display.setTextColor(COLOR_GRAY);
        M5Cardputer.Display.setTextSize(1);
        M5Cardputer.Display.drawString("BtnA talk / Fn+I flash", screenW / 2 - 58, screenH - 18);
    }
}

bool AgentGUI::isComposerVisible() const {
    return showComposeBox;
}

void AgentGUI::showError(const String& msg) {
    currentErrorMsg = msg;
    clearReply();
    setState(AGENT_ERROR);
    M5Cardputer.Display.setTextColor(COLOR_WHITE);
    M5Cardputer.Display.setTextSize(1);
    M5Cardputer.Display.drawString(msg.c_str(), 5, 30);
    M5Cardputer.Display.setTextColor(COLOR_GRAY);
    M5Cardputer.Display.drawString("Check WiFi & Bridge", screenW / 2 - 50, screenH - 18);
}

bool AgentGUI::isReplyVisible() const {
    return showReplyText && currentReplyText.length() > 0;
}

void AgentGUI::clearReply() {
    currentReplyText = "";
    showReplyText = false;
    replyDirty = false;
}

void AgentGUI::clearComposer() {
    currentComposeText = "";
    showComposeBox = false;
    composeDirty = false;
}

void AgentGUI::drawReplyOverlay() {
    const int boxX = REPLY_BOX_X;
    const int boxY = screenH - REPLY_BOX_Y_OFFSET;
    const int boxW = screenW - 8;
    const int boxH = REPLY_BOX_HEIGHT;

    M5Cardputer.Display.fillRoundRect(boxX, boxY, boxW, boxH, 5, COLOR_BLACK);
    M5Cardputer.Display.drawRoundRect(boxX, boxY, boxW, boxH, 5, COLOR_CYAN);
    M5Cardputer.Display.fillRect(boxX + 6, boxY + 3, 30, 10, COLOR_BLACK);
    M5Cardputer.Display.setTextColor(COLOR_CYAN);
    M5Cardputer.Display.setTextSize(1);
    M5Cardputer.Display.drawString("AGENT", boxX + 8, boxY + 4);

    const String text = normalizeReplyTextForDisplay(currentReplyText, 120);

    const bool useCnFont = containsNonAsciiUtf8(text);
    const int maxLines = 3;
    const int textWidth = boxW - 18;
    const int lineHeight = useCnFont ? 10 : 9;
    const int textClipX = boxX + 7;
    const int textClipY = boxY + 14;
    const int textClipW = boxW - 14;
    const int textClipH = boxH - 16;

    if (useCnFont) {
        M5Cardputer.Display.setFont(&fonts::efontCN_10);
    } else {
        M5Cardputer.Display.setFont(nullptr);
        M5Cardputer.Display.setTextSize(1);
    }

    const std::vector<String> lines = wrapUtf8Text(M5Cardputer.Display, text, textWidth, maxLines);
    M5Cardputer.Display.setClipRect(textClipX, textClipY, textClipW, textClipH);
    for (size_t i = 0; i < lines.size(); ++i) {
        drawReplyLine(lines[i], boxX + 8, boxY + 14 + static_cast<int>(i) * lineHeight, useCnFont);
    }
    M5Cardputer.Display.clearClipRect();

    if (useCnFont) {
        M5Cardputer.Display.setFont(nullptr);
        M5Cardputer.Display.setTextSize(1);
    }
}

void AgentGUI::drawComposeOverlay() {
    const int boxX = REPLY_BOX_X;
    const int boxY = screenH - REPLY_BOX_Y_OFFSET;
    const int boxW = screenW - 8;
    const int boxH = REPLY_BOX_HEIGHT;

    M5Cardputer.Display.fillRoundRect(boxX, boxY, boxW, boxH, 5, COLOR_BLACK);
    M5Cardputer.Display.drawRoundRect(boxX, boxY, boxW, boxH, 5, COLOR_GREEN);
    M5Cardputer.Display.fillRect(boxX + 6, boxY + 3, 30, 10, COLOR_BLACK);
    M5Cardputer.Display.setTextColor(COLOR_GREEN);
    M5Cardputer.Display.setTextSize(1);
    M5Cardputer.Display.drawString("INPUT", boxX + 7, boxY + 4);

    String text = currentComposeText;
    if (text.length() == 0) {
        text = "Type and press Enter";
    } else {
        text = "> " + text + "_";
    }

    const bool useCnFont = containsNonAsciiUtf8(text);
    const int maxLines = 3;
    const int textWidth = boxW - 18;
    const int lineHeight = useCnFont ? 10 : 9;
    const int textClipX = boxX + 7;
    const int textClipY = boxY + 14;
    const int textClipW = boxW - 14;
    const int textClipH = boxH - 16;

    if (useCnFont) {
        M5Cardputer.Display.setFont(&fonts::efontCN_10);
    } else {
        M5Cardputer.Display.setFont(nullptr);
        M5Cardputer.Display.setTextSize(1);
    }

    const std::vector<String> lines = wrapUtf8Text(M5Cardputer.Display, text, textWidth, maxLines);
    M5Cardputer.Display.setClipRect(textClipX, textClipY, textClipW, textClipH);
    for (size_t i = 0; i < lines.size(); ++i) {
        drawReplyLine(lines[i], boxX + 8, boxY + 14 + static_cast<int>(i) * lineHeight, useCnFont);
    }
    M5Cardputer.Display.clearClipRect();

    if (useCnFont) {
        M5Cardputer.Display.setFont(nullptr);
        M5Cardputer.Display.setTextSize(1);
    }
}

void AgentGUI::drawReplyLine(const String& text, int x, int y, bool useCnFont) {
    M5Cardputer.Display.setTextColor(COLOR_WHITE);
    if (useCnFont) {
        M5Cardputer.Display.setFont(&fonts::efontCN_10);
    } else {
        M5Cardputer.Display.setFont(nullptr);
        M5Cardputer.Display.setTextSize(1);
    }
    M5Cardputer.Display.drawString(text.c_str(), x, y);
}

// ==================== IDLE ====================
void AgentGUI::drawIdleStatic() {
    M5Cardputer.Display.setTextColor(COLOR_GREEN);
    M5Cardputer.Display.setTextSize(2);
    M5Cardputer.Display.drawString("AGENT", screenW / 2 - 25, 4);
    drawOrionFaceStatic(screenW / 2, screenH / 2 - 2, COLOR_GREEN, 30);
    M5Cardputer.Display.setTextColor(COLOR_GRAY);
    M5Cardputer.Display.setTextSize(1);
    M5Cardputer.Display.drawString("BtnA talk / Fn+I flash", screenW / 2 - 58, screenH - 18);
}

void AgentGUI::drawIdleAnim() {
    // 呼吸效果：每 16 帧擦掉旧圈再画新圈
    if (frameCount % 16 != 0) return;
    
    int cx = screenW / 2;
    int cy = screenH / 2 - 2;
    int pulse = (int)(sin(frameCount * 0.05) * 3);
    
    // 擦掉上次的呼吸圈（用背景色重画）
    static int prevPulse = 0;
    M5Cardputer.Display.drawCircle(cx, cy, 33 + prevPulse, COLOR_BLACK);
    M5Cardputer.Display.drawCircle(cx, cy, 30 + prevPulse, COLOR_BLACK);
    
    // 画新圈
    M5Cardputer.Display.drawCircle(cx, cy, 33 + pulse, COLOR_GREEN);
    M5Cardputer.Display.drawCircle(cx, cy, 30 + pulse, COLOR_GREEN);
    
    prevPulse = pulse;
}

// ==================== LISTENING ====================
void AgentGUI::drawListeningStatic() {
    M5Cardputer.Display.setTextColor(COLOR_YELLOW);
    M5Cardputer.Display.setTextSize(2);
    M5Cardputer.Display.drawString("Listening", 5, 4);
    M5Cardputer.Display.setTextColor(COLOR_GRAY);
    M5Cardputer.Display.setTextSize(1);
    M5Cardputer.Display.drawString("Release to send", screenW / 2 - 35, screenH - 18);
    // 画波形区域背景
    M5Cardputer.Display.fillRect(screenW / 2 - 60, screenH / 2 - 5, 120, 50, COLOR_BLACK);
}

void AgentGUI::drawListeningAnim() {
    // 每 4 帧更新一次波形
    if (frameCount % 4 != 0) return;
    
    int cx = screenW / 2;
    int cy = screenH / 2 + 15;
    int barW = 6;
    int gap = 5;
    int startX = cx - (7 * barW + 6 * gap) / 2;
    
    for (int i = 0; i < 7; i++) {
        int dist = abs(i - 3);
        int base = (dist == 0) ? 35 : (dist == 1) ? 25 : 12;
        int offset = (int)(sin((frameCount * 0.15) + i * 0.8) * 12);
        int h = max(6, base + offset);
        
        if (h != _prevHeights[i]) {
            // 覆盖旧的（黑）
            M5Cardputer.Display.fillRect(startX + i * (barW + gap), cy - _prevHeights[i] / 2,
                                        barW, _prevHeights[i], COLOR_BLACK);
            // 画新的
            uint16_t barColor = (i == 3) ? COLOR_YELLOW : 
                                (i == 2 || i == 4) ? 0x0640 : COLOR_DIM;
            M5Cardputer.Display.fillRect(startX + i * (barW + gap), cy - h / 2,
                                        barW, h, barColor);
            _prevHeights[i] = h;
        }
    }
}

// ==================== THINKING ====================

void AgentGUI::drawThinkingStatic() {
    M5Cardputer.Display.setTextColor(COLOR_CYAN);
    M5Cardputer.Display.setTextSize(2);
    M5Cardputer.Display.drawString("Thinking", 5, 4);
    M5Cardputer.Display.setTextColor(COLOR_GRAY);
    M5Cardputer.Display.setTextSize(1);
    M5Cardputer.Display.drawString("Processing...", screenW / 2 - 35, screenH - 18);
    // 画同心圆骨架（静态）
    M5Cardputer.Display.drawCircle(screenW / 2, screenH / 2 + 10, 18, COLOR_DIM);
    M5Cardputer.Display.drawCircle(screenW / 2, screenH / 2 + 10, 28, COLOR_DIM);
    M5Cardputer.Display.drawCircle(screenW / 2, screenH / 2 + 10, 38, COLOR_DIM);
}

void AgentGUI::drawReplyStatic() {
    M5Cardputer.Display.setTextColor(COLOR_CYAN);
    M5Cardputer.Display.setTextSize(2);
    M5Cardputer.Display.drawString("Reply", 5, 4);
    drawOrionFaceStatic(screenW / 2, screenH / 2 - 2, COLOR_GREEN, 30);
    M5Cardputer.Display.setTextColor(COLOR_GRAY);
    M5Cardputer.Display.setTextSize(1);
    M5Cardputer.Display.drawString("BtnA talk / Fn+I flash", screenW / 2 - 58, screenH - 18);
}

void AgentGUI::drawThinkingAnim() {
    if (frameCount % 4 != 0) return;
    
    int cx = screenW / 2;
    int cy = screenH / 2 + 10;
    int angle = (frameCount * 5) % 360;
    float rad = angle * (3.14159265f / 180.0f);
    int r = 33;
    int px = cx + (int)(r * cos(rad));
    int py = cy + (int)(r * sin(rad));
    
    // 擦除上一帧的点和连线（用背景色）
    if (_prevPx != 0 || _prevPy != 0) {
        // 画细圆环覆盖旧点
        M5Cardputer.Display.drawCircle(_prevPx, _prevPy, 6, COLOR_BLACK);
        M5Cardputer.Display.drawCircle(cx, cy, 6, COLOR_BLACK);  // 中心也要清
    }
    
    // 画新位置的点（亮点）
    M5Cardputer.Display.fillCircle(px, py, 4, COLOR_CYAN);
    // 中心点
    M5Cardputer.Display.fillCircle(cx, cy, 4, COLOR_CYAN);
    
    _prevPx = px;
    _prevPy = py;
}

// ==================== SPEAKING ====================

void AgentGUI::drawSpeakingStatic() {
    M5Cardputer.Display.setTextColor(COLOR_GREEN);
    M5Cardputer.Display.setTextSize(2);
    M5Cardputer.Display.drawString("Speaking", 5, 4);
    M5Cardputer.Display.setTextColor(COLOR_GRAY);
    M5Cardputer.Display.setTextSize(1);
    M5Cardputer.Display.drawString("Playing audio", screenW / 2 - 35, screenH - 18);
}

void AgentGUI::drawSpeakingAnim() {
    if (frameCount % 3 != 0) return;
    
    int cx = screenW / 2;
    int cy = screenH / 2 + 10;
    
    for (int i = 0; i < 4; i++) {
        int phase = (frameCount * 2 + i * 40) % 120;
        int radius = 10 + phase;
        
        if (radius != _prevRings[i] && _prevRings[i] > 0 && _prevRings[i] < 60) {
            // 擦除上一帧
            M5Cardputer.Display.drawCircle(cx, cy, _prevRings[i], COLOR_BLACK);
        }
        
        if (radius < 60) {
            uint16_t ringColor = (i % 2 == 0) ? COLOR_GREEN : 0x03A0;
            M5Cardputer.Display.drawCircle(cx, cy, radius, ringColor);
        }
        _prevRings[i] = radius;
    }
    
    // 中心心跳圆
    int pulse = (int)(sin(frameCount * 0.2) * 3);
    int centerR = 8 + pulse;
    M5Cardputer.Display.fillCircle(cx, cy, centerR, COLOR_GREEN);
}

// ==================== CONNECTING ====================

void AgentGUI::drawConnectingStatic(const char* text, uint16_t titleColor) {
    M5Cardputer.Display.setTextColor(titleColor);
    M5Cardputer.Display.setTextSize(2);
    M5Cardputer.Display.drawString(text, 5, 4);
}

void AgentGUI::drawConnectingAnim() {
    if (frameCount % 10 != 0) return;
    
    int dotX = screenW / 2 - 20;
    int dotY = screenH / 2 + 10;
    
    for (int i = 0; i < 3; i++) {
        int offset = ((frameCount / 10) + i) % 4;
        int dotR = (offset == 0) ? 5 : (offset == 1) ? 3 : (offset == 2) ? 1 : 3;
        uint16_t dotColor = (i == 0) ? COLOR_GREEN : (i == 1) ? COLOR_YELLOW : COLOR_CYAN;
        
        if (dotR != _prevDotR[i]) {
            // 擦旧
            M5Cardputer.Display.fillCircle(dotX + i * 18, dotY, _prevDotR[i], COLOR_BLACK);
            // 画新
            M5Cardputer.Display.fillCircle(dotX + i * 18, dotY, dotR, dotColor);
            _prevDotR[i] = dotR;
        }
    }
}

// ==================== PROVISIONING ====================
void AgentGUI::drawProvisioningStatic() {
    M5Cardputer.Display.setTextColor(COLOR_YELLOW);
    M5Cardputer.Display.setTextSize(2);
    M5Cardputer.Display.drawString("WiFi SETUP", 5, 4);
    M5Cardputer.Display.setTextColor(COLOR_WHITE);
    M5Cardputer.Display.setTextSize(1);
    M5Cardputer.Display.drawString("Serial: 115200", 5, 28);
    M5Cardputer.Display.setTextColor(COLOR_CYAN);
    M5Cardputer.Display.drawString("wifi,<ssid>,<pass>", 5, 44);
    M5Cardputer.Display.setTextColor(COLOR_GRAY);
    M5Cardputer.Display.drawString("Waiting...", 5, 60);
}

void AgentGUI::drawProvisioningAnim() {
    // 每 30 帧闪烁一次 "..."
    if (frameCount % 30 == 0) {
        M5Cardputer.Display.setTextColor(COLOR_GRAY);
        M5Cardputer.Display.setTextSize(1);
        M5Cardputer.Display.drawString("...", 5, 60);
    }
}

// ==================== ERROR ====================
void AgentGUI::drawErrorAnim() {
    // 红灯闪烁（每 20 帧切换）
    static bool ledOn = false;
    if (frameCount % 20 == 0) {
        ledOn = !ledOn;
        M5Cardputer.Display.fillCircle(screenW - 15, 10, 5, ledOn ? COLOR_RED : COLOR_BLACK);
    }
}

// ==================== 基础绘图 ====================
void AgentGUI::drawOrionFaceStatic(int cx, int cy, uint16_t color, int size) {
    M5Cardputer.Display.drawCircle(cx, cy, size, color);
    M5Cardputer.Display.drawCircle(cx, cy, size * 0.7f, color);
    M5Cardputer.Display.fillCircle(cx - size * 0.28f, cy - size * 0.15f, size * 0.1f, color);
    M5Cardputer.Display.fillCircle(cx + size * 0.28f, cy - size * 0.15f, size * 0.1f, color);
    int mouthY = cy + size * 0.25f;
    M5Cardputer.Display.drawCircle(cx, mouthY - 2, size * 0.2f, color);
    M5Cardputer.Display.fillRect(cx - size * 0.2f, mouthY - 3, size * 0.4f, 3, COLOR_BLACK);
}

void AgentGUI::drawOrionFace(int cx, int cy, uint16_t color, int size) {
    drawOrionFaceStatic(cx, cy, color, size);
}

void AgentGUI::drawWaveformBars(int cx, int cy, int count, uint16_t color) {
    (void)cx; (void)cy; (void)count; (void)color;
}

void AgentGUI::drawExpandingRings(int cx, int cy, uint16_t color) {
    (void)cx; (void)cy; (void)color;
}
