/**
 * WiFiProv.h - WiFi Provisioning for Cardputer (Serial版)
 * 
 * 配网流程：
 * 1. 上电检测 flash 是否有保存的 WiFi 凭据
 * 2. 无凭据 → 进入配网等待，屏幕 + 串口提示
 * 3. 通过串口发送: wifi,<ssid>,<password>
 * 4. 配网成功 → 保存到 flash → 自动连接
 */

#ifndef WIFI_PROV_H
#define WIFI_PROV_H

#include <Arduino.h>
#include <WiFi.h>
#include <nvs_flash.h>
#include <Preferences.h>

struct WiFiProfile {
    String ssid;
    String pass;

    bool isValid() const {
        return ssid.length() > 0;
    }
};

class WiFiProv {
public:
    static constexpr uint8_t MAX_WIFI_PROFILES = 4;

    WiFiProv();
    
    // 检查是否已有 WiFi 凭据
    bool hasCredentials();
    
    // 开始配网（等待串口输入）
    void startProvisioning();
    
    // 处理串口配网命令
    void handleSerial();
    
    // 连接已有 WiFi
    bool connect();
    
    // 获取配网状态
    bool isConnected();
    String getIP();

    // 保存/清除 WiFi 凭据（供外部串口命令调用）
    void saveCredentials(const String& ssid, const String& pass);
    void clearCredentials();
    void printSavedNetworks();
    int scanNetworks(bool printResults = true);
    bool saveScannedNetwork(int index, const String& pass);
    void importProfiles(const WiFiProfile* profiles, size_t count, bool clearExisting = false);
    bool connectSavedSsid(const String& ssid);
    bool connectWithCredentials(const String& ssid, const String& pass, bool persist = false);
    uint8_t getScannedCount() const;
    bool getScannedNetwork(uint8_t index, String& ssid, int32_t& rssi, bool& open, bool& saved);
    bool hasSavedProfileForSsid(const String& ssid);

private:
    static constexpr uint8_t MAX_SCAN_RESULTS = 12;

    Preferences prefs;
    bool prefsReady = false;
    bool connected = false;
    bool prov_started = false;
    bool eventHandlerRegistered = false;
    String ip_addr = "";
    String scannedSsids[MAX_SCAN_RESULTS];
    int32_t scannedRssi[MAX_SCAN_RESULTS] = {0};
    bool scannedOpen[MAX_SCAN_RESULTS] = {false};
    uint8_t scannedCount = 0;

    bool getProfile(int slot, String& ssid, String& pass);
    void setProfile(int slot, const String& ssid, const String& pass);
    bool ensurePrefs();
    int findProfileBySsid(const String& ssid);
    int findEmptyProfile();
    bool connectToNetwork(const String& ssid, const String& pass);
    void ensureEventHandler();
    void printScanResults();

};

#endif // WIFI_PROV_H
