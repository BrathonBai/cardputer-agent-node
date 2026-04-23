#include "NodeConfig.h"

namespace {

constexpr const char* PREFS_NAMESPACE = "nodecfg";
constexpr const char* ACTIVE_GATEWAY_KEY = "active_gw";
constexpr const char* RECORDING_MS_KEY = "record_ms";
constexpr const char* ACTIVE_NODE_PACKAGE_KEY = "node_pkg";
constexpr const char* DEFAULT_GATEWAY_NAME = "default";
constexpr uint16_t DEFAULT_GATEWAY_PORT = 8766;
constexpr uint32_t DEFAULT_RECORDING_MS = 6000;

}  // namespace

bool NodeConfig::begin() {
    return ensurePrefs();
}

bool NodeConfig::ensurePrefs() {
    if (prefsReady) {
        return true;
    }
    prefsReady = prefs.begin(PREFS_NAMESPACE, false);
    return prefsReady;
}

String NodeConfig::gatewayKey(int slot, const char* suffix) const {
    return "gw" + String(slot) + "_" + suffix;
}

int NodeConfig::firstValidGatewaySlot() {
    GatewayProfile profile;
    for (int slot = 0; slot < MAX_GATEWAY_PROFILES; ++slot) {
        if (getGatewayProfile(slot, profile)) {
            return slot;
        }
    }
    return -1;
}

void NodeConfig::clearAll() {
    if (!ensurePrefs()) {
        return;
    }
    prefs.clear();
}

bool NodeConfig::hasGatewayProfiles() {
    return firstValidGatewaySlot() >= 0;
}

bool NodeConfig::getGatewayProfile(int slot, GatewayProfile& profile) {
    if (!ensurePrefs() || slot < 0 || slot >= MAX_GATEWAY_PROFILES) {
        return false;
    }

    profile.name = prefs.getString(gatewayKey(slot, "name").c_str(), "");
    profile.host = prefs.getString(gatewayKey(slot, "host").c_str(), "");
    profile.port = prefs.getUShort(gatewayKey(slot, "port").c_str(), 0);
    profile.name.trim();
    profile.host.trim();

    if (!profile.isValid()) {
        profile = GatewayProfile{};
        return false;
    }

    if (profile.name.length() == 0) {
        profile.name = "gateway-" + String(slot + 1);
    }
    return true;
}

bool NodeConfig::setGatewayProfile(int slot, const GatewayProfile& profile) {
    if (!ensurePrefs() || slot < 0 || slot >= MAX_GATEWAY_PROFILES) {
        return false;
    }
    if (!profile.isValid()) {
        return false;
    }

    String name = profile.name;
    String host = profile.host;
    name.trim();
    host.trim();

    if (name.length() == 0) {
        name = "gateway-" + String(slot + 1);
    }

    prefs.putString(gatewayKey(slot, "name").c_str(), name);
    prefs.putString(gatewayKey(slot, "host").c_str(), host);
    prefs.putUShort(gatewayKey(slot, "port").c_str(), profile.port);
    return true;
}

bool NodeConfig::clearGatewayProfile(int slot) {
    if (!ensurePrefs() || slot < 0 || slot >= MAX_GATEWAY_PROFILES) {
        return false;
    }

    prefs.remove(gatewayKey(slot, "name").c_str());
    prefs.remove(gatewayKey(slot, "host").c_str());
    prefs.remove(gatewayKey(slot, "port").c_str());

    if (getActiveGatewaySlot() == slot) {
        int fallback = firstValidGatewaySlot();
        prefs.putChar(ACTIVE_GATEWAY_KEY, fallback >= 0 ? fallback : 0);
    }
    return true;
}

int NodeConfig::getActiveGatewaySlot() {
    if (!ensurePrefs()) {
        return 0;
    }

    int slot = prefs.getChar(ACTIVE_GATEWAY_KEY, 0);
    if (slot < 0 || slot >= MAX_GATEWAY_PROFILES) {
        slot = 0;
    }
    return slot;
}

bool NodeConfig::setActiveGatewaySlot(int slot) {
    if (!ensurePrefs() || slot < 0 || slot >= MAX_GATEWAY_PROFILES) {
        return false;
    }

    GatewayProfile profile;
    if (!getGatewayProfile(slot, profile)) {
        return false;
    }

    prefs.putChar(ACTIVE_GATEWAY_KEY, slot);
    return true;
}

bool NodeConfig::getActiveGatewayProfile(GatewayProfile& profile, int* slotOut) {
    int slot = getActiveGatewaySlot();
    if (getGatewayProfile(slot, profile)) {
        if (slotOut) {
            *slotOut = slot;
        }
        return true;
    }

    slot = firstValidGatewaySlot();
    if (slot < 0 || !getGatewayProfile(slot, profile)) {
        return false;
    }

    prefs.putChar(ACTIVE_GATEWAY_KEY, slot);
    if (slotOut) {
        *slotOut = slot;
    }
    return true;
}

void NodeConfig::ensureDefaults(const String& defaultHost, uint16_t defaultPort) {
    if (!ensurePrefs()) {
        return;
    }

    if (!hasGatewayProfiles()) {
        GatewayProfile profile;
        profile.name = DEFAULT_GATEWAY_NAME;
        profile.host = defaultHost;
        profile.port = defaultPort > 0 ? defaultPort : DEFAULT_GATEWAY_PORT;
        setGatewayProfile(0, profile);
        prefs.putChar(ACTIVE_GATEWAY_KEY, 0);
    }

    uint32_t recordingMs = prefs.getULong(RECORDING_MS_KEY, 0);
    if (recordingMs == 0) {
        prefs.putULong(RECORDING_MS_KEY, DEFAULT_RECORDING_MS);
    }
}

uint32_t NodeConfig::getRecordingLimitMs() {
    if (!ensurePrefs()) {
        return DEFAULT_RECORDING_MS;
    }

    uint32_t ms = prefs.getULong(RECORDING_MS_KEY, DEFAULT_RECORDING_MS);
    if (ms < MIN_RECORDING_MS) {
        ms = MIN_RECORDING_MS;
    } else if (ms > MAX_RECORDING_MS) {
        ms = MAX_RECORDING_MS;
    }
    return ms;
}

void NodeConfig::setRecordingLimitMs(uint32_t ms) {
    if (!ensurePrefs()) {
        return;
    }

    if (ms < MIN_RECORDING_MS) {
        ms = MIN_RECORDING_MS;
    } else if (ms > MAX_RECORDING_MS) {
        ms = MAX_RECORDING_MS;
    }

    prefs.putULong(RECORDING_MS_KEY, ms);
}

String NodeConfig::getActiveNodePackageId() {
    if (!ensurePrefs()) {
        return "";
    }

    String packageId = prefs.getString(ACTIVE_NODE_PACKAGE_KEY, "");
    packageId.trim();
    return packageId;
}

void NodeConfig::setActiveNodePackageId(const String& packageId) {
    if (!ensurePrefs()) {
        return;
    }

    String trimmed = packageId;
    trimmed.trim();
    prefs.putString(ACTIVE_NODE_PACKAGE_KEY, trimmed);
}

void NodeConfig::clearActiveNodePackageId() {
    if (!ensurePrefs()) {
        return;
    }

    prefs.remove(ACTIVE_NODE_PACKAGE_KEY);
}

void NodeConfig::printGatewayProfiles(Stream& out) {
    out.println("Gateway profiles:");
    GatewayProfile profile;
    const int activeSlot = getActiveGatewaySlot();
    bool any = false;

    for (int slot = 0; slot < MAX_GATEWAY_PROFILES; ++slot) {
        if (!getGatewayProfile(slot, profile)) {
            continue;
        }
        any = true;
        out.printf("  slot %d: %s -> %s:%u%s\n",
                   slot,
                   profile.name.c_str(),
                   profile.host.c_str(),
                   static_cast<unsigned>(profile.port),
                   slot == activeSlot ? "  (active)" : "");
    }

    if (!any) {
        out.println("  (none)");
    }
    out.printf("Recording limit: %lu ms\n", static_cast<unsigned long>(getRecordingLimitMs()));
}
