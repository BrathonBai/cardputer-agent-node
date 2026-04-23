#ifndef NODE_CONFIG_H
#define NODE_CONFIG_H

#include <Arduino.h>
#include <Preferences.h>

struct GatewayProfile {
    String name;
    String host;
    uint16_t port = 0;

    bool isValid() const {
        return host.length() > 0 && port > 0;
    }
};

class NodeConfig {
public:
    static constexpr uint8_t MAX_GATEWAY_PROFILES = 4;
    static constexpr uint32_t MIN_RECORDING_MS = 1500;
    static constexpr uint32_t MAX_RECORDING_MS = 6000;

    NodeConfig() = default;

    bool begin();
    void clearAll();
    void ensureDefaults(const String& defaultHost, uint16_t defaultPort);

    bool hasGatewayProfiles();
    bool getGatewayProfile(int slot, GatewayProfile& profile);
    bool setGatewayProfile(int slot, const GatewayProfile& profile);
    bool clearGatewayProfile(int slot);

    int getActiveGatewaySlot();
    bool setActiveGatewaySlot(int slot);
    bool getActiveGatewayProfile(GatewayProfile& profile, int* slot = nullptr);

    uint32_t getRecordingLimitMs();
    void setRecordingLimitMs(uint32_t ms);

    String getActiveNodePackageId();
    void setActiveNodePackageId(const String& packageId);
    void clearActiveNodePackageId();

    void printGatewayProfiles(Stream& out);

private:
    Preferences prefs;
    bool prefsReady = false;

    bool ensurePrefs();
    int firstValidGatewaySlot();
    String gatewayKey(int slot, const char* suffix) const;
};

#endif  // NODE_CONFIG_H
