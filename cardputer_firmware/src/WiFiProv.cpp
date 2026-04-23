/**
 * WiFiProv.cpp - Serial WiFi Provisioning
 */

#include "WiFiProv.h"
#include "gui.h"

WiFiProv::WiFiProv() {
}

bool WiFiProv::hasCredentials() {
    if (!ensurePrefs()) {
        return false;
    }
    for (int i = 0; i < MAX_WIFI_PROFILES; ++i) {
        String ssid;
        String pass;
        if (getProfile(i, ssid, pass)) {
            return true;
        }
    }
    return false;
}

void WiFiProv::saveCredentials(const String& ssid, const String& pass) {
    if (!ensurePrefs()) {
        Serial.println("WiFi storage unavailable");
        return;
    }

    String normalizedSsid = ssid;
    normalizedSsid.trim();
    String normalizedPass = pass;
    normalizedPass.trim();

    if (normalizedSsid.length() == 0) {
        return;
    }

    int slot = findProfileBySsid(normalizedSsid);
    if (slot < 0) {
        slot = findEmptyProfile();
    }
    if (slot < 0) {
        slot = 0;
    }

    setProfile(slot, normalizedSsid, normalizedPass);
}

void WiFiProv::clearCredentials() {
    if (!ensurePrefs()) {
        return;
    }
    for (int i = 0; i < MAX_WIFI_PROFILES; ++i) {
        prefs.remove(("ssid" + String(i)).c_str());
        prefs.remove(("password" + String(i)).c_str());
    }
    connected = false;
    ip_addr = "";
}

void WiFiProv::importProfiles(const WiFiProfile* profiles, size_t count, bool clearExisting) {
    if (!profiles || count == 0) {
        return;
    }
    if (clearExisting) {
        clearCredentials();
    }
    for (size_t i = 0; i < count; ++i) {
        if (!profiles[i].isValid()) {
            continue;
        }
        saveCredentials(profiles[i].ssid, profiles[i].pass);
        Serial.println("Imported WiFi profile: " + profiles[i].ssid);
    }
}

void WiFiProv::startProvisioning() {
    prov_started = true;
    
    Serial.println();
    Serial.println("=== Cardputer Agent WiFi Setup ===");
    Serial.println("No usable WiFi credentials found. Configure via serial:");
    Serial.println("  scan");
    Serial.println("  wifi_pick,<index>,<password>");
    Serial.println("  wifi,<ssid>,<password>");
    Serial.println("  wifi_saved");
    Serial.println("Example: wifi,MyWiFi,MyPassword123");
    scanNetworks(true);
    Serial.println();
}

void WiFiProv::handleSerial() {
    if (!prov_started) return;
    
    if (Serial.available() > 0) {
        String cmd = Serial.readStringUntil('\n');
        cmd.trim();
        
        if (cmd.startsWith("wifi,")) {
            int first = cmd.indexOf(',', 5);

            if (first > 4) {
                String ssid = cmd.substring(5, first);
                String pass = cmd.substring(first + 1);
                pass.trim();
                
                saveCredentials(ssid, pass);
                Serial.println("WiFi credentials saved! Connecting...");
                prov_started = false;
                
                // Connect immediately
                if (connect()) {
                    Serial.println("Connected! IP: " + ip_addr);
                }
            } else {
                Serial.println("Invalid format. Use: wifi,<ssid>,<password>");
            }
        } else if (cmd.length() > 0) {
            Serial.println("Unknown command. Use: wifi,<ssid>,<password>");
        }
    }
}

bool WiFiProv::connect() {
    if (!hasCredentials()) return false;

    ensureEventHandler();
    WiFi.mode(WIFI_STA);
    connected = false;
    ip_addr = "";

    int visibleCount = scanNetworks(false);
    int bestSlot = -1;
    int32_t bestRssi = -1000;

    if (visibleCount > 0) {
        for (int i = 0; i < MAX_WIFI_PROFILES; ++i) {
            String savedSsid;
            String savedPass;
            if (!getProfile(i, savedSsid, savedPass)) {
                continue;
            }

            for (int scanIndex = 0; scanIndex < scannedCount; ++scanIndex) {
                if (scannedSsids[scanIndex] == savedSsid && scannedRssi[scanIndex] > bestRssi) {
                    bestSlot = i;
                    bestRssi = scannedRssi[scanIndex];
                }
            }
        }
    }

    if (bestSlot >= 0) {
        String savedSsid;
        String savedPass;
        if (getProfile(bestSlot, savedSsid, savedPass)) {
            Serial.println("Auto-connecting saved WiFi: " + savedSsid);
            if (connectToNetwork(savedSsid, savedPass)) {
                return true;
            }
        }
    }

    for (int i = 0; i < MAX_WIFI_PROFILES; ++i) {
        String savedSsid;
        String savedPass;
        if (!getProfile(i, savedSsid, savedPass)) {
            continue;
        }
        if (i == bestSlot) {
            continue;
        }

        Serial.println("Trying saved WiFi: " + savedSsid);
        if (connectToNetwork(savedSsid, savedPass)) {
            return true;
        }
    }

    Serial.println("Saved WiFi not reachable. Nearby networks:");
    printScanResults();
    connected = false;
    return false;
}

bool WiFiProv::isConnected() {
    return connected || WiFi.status() == WL_CONNECTED;
}

String WiFiProv::getIP() {
    if (ip_addr.length() == 0 && WiFi.status() == WL_CONNECTED) {
        ip_addr = WiFi.localIP().toString();
    }
    return ip_addr;
}

bool WiFiProv::getProfile(int slot, String& ssid, String& pass) {
    if (!ensurePrefs()) {
        return false;
    }
    if (slot < 0 || slot >= MAX_WIFI_PROFILES) {
        return false;
    }

    ssid = prefs.getString(("ssid" + String(slot)).c_str(), "");
    pass = prefs.getString(("password" + String(slot)).c_str(), "");
    ssid.trim();
    pass.trim();
    return ssid.length() > 0;
}

void WiFiProv::setProfile(int slot, const String& ssid, const String& pass) {
    if (!ensurePrefs()) {
        return;
    }
    prefs.putString(("ssid" + String(slot)).c_str(), ssid);
    prefs.putString(("password" + String(slot)).c_str(), pass);
}

bool WiFiProv::ensurePrefs() {
    if (prefsReady) {
        return true;
    }

    prefsReady = prefs.begin("wifi-creds", false);
    if (!prefsReady) {
        Serial.println("Failed to open WiFi preferences");
    }
    return prefsReady;
}

int WiFiProv::findProfileBySsid(const String& ssid) {
    for (int i = 0; i < MAX_WIFI_PROFILES; ++i) {
        String savedSsid;
        String savedPass;
        if (getProfile(i, savedSsid, savedPass) && savedSsid == ssid) {
            return i;
        }
    }
    return -1;
}

int WiFiProv::findEmptyProfile() {
    for (int i = 0; i < MAX_WIFI_PROFILES; ++i) {
        String savedSsid;
        String savedPass;
        if (!getProfile(i, savedSsid, savedPass)) {
            return i;
        }
    }
    return -1;
}

bool WiFiProv::connectToNetwork(const String& ssid, const String& pass) {
    WiFi.disconnect(false, true);
    delay(100);
    WiFi.mode(WIFI_STA);
    Serial.println("Connecting WiFi SSID: " + ssid);
    WiFi.begin(ssid.c_str(), pass.c_str());

    int attempts = 0;
    while (WiFi.status() != WL_CONNECTED && attempts < 30) {
        delay(500);
        attempts++;
    }

    if (WiFi.status() == WL_CONNECTED) {
        connected = true;
        ip_addr = WiFi.localIP().toString();
        Serial.println("WiFi connected: " + ssid + " -> " + ip_addr);
        return true;
    }

    connected = false;
    Serial.println("WiFi connect failed: " + ssid + " status=" + String(static_cast<int>(WiFi.status())));
    return false;
}

void WiFiProv::ensureEventHandler() {
    if (eventHandlerRegistered) {
        return;
    }

    WiFi.onEvent([](arduino_event_id_t event, arduino_event_info_t info) {
        (void)info;
        switch (event) {
            case ARDUINO_EVENT_WIFI_STA_GOT_IP:
                Serial.println("[WiFi] GOT_IP: " + WiFi.localIP().toString());
                break;
            case ARDUINO_EVENT_WIFI_STA_DISCONNECTED:
                Serial.println("[WiFi] DISCONNECTED");
                break;
        }
    });
    eventHandlerRegistered = true;
}

int WiFiProv::scanNetworks(bool printResults) {
    WiFi.mode(WIFI_STA);
    if (WiFi.isConnected()) {
        WiFi.disconnect(false, false);
    }
    delay(50);

    int found = WiFi.scanNetworks(/*async=*/false, /*hidden=*/true);
    scannedCount = 0;

    if (found <= 0) {
        if (printResults) {
            Serial.println("No WiFi networks found.");
        }
        return 0;
    }

    for (int i = 0; i < found && scannedCount < MAX_SCAN_RESULTS; ++i) {
        String ssid = WiFi.SSID(i);
        ssid.trim();
        if (ssid.length() == 0) {
            continue;
        }
        scannedSsids[scannedCount] = ssid;
        scannedRssi[scannedCount] = WiFi.RSSI(i);
        scannedOpen[scannedCount] = (WiFi.encryptionType(i) == WIFI_AUTH_OPEN);
        ++scannedCount;
    }

    if (printResults) {
        printScanResults();
    }

    WiFi.scanDelete();
    return scannedCount;
}

void WiFiProv::printScanResults() {
    Serial.println("Nearby WiFi:");
    for (int i = 0; i < scannedCount; ++i) {
        bool saved = findProfileBySsid(scannedSsids[i]) >= 0;
        Serial.printf("  [%d] %s  RSSI=%d  %s%s\n",
                      i,
                      scannedSsids[i].c_str(),
                      static_cast<int>(scannedRssi[i]),
                      scannedOpen[i] ? "open" : "secured",
                      saved ? "  (saved)" : "");
    }
}

void WiFiProv::printSavedNetworks() {
    Serial.println("Saved WiFi profiles:");
    bool any = false;
    for (int i = 0; i < MAX_WIFI_PROFILES; ++i) {
        String ssid;
        String pass;
        if (!getProfile(i, ssid, pass)) {
            continue;
        }
        any = true;
        Serial.printf("  slot %d: %s\n", i, ssid.c_str());
    }
    if (!any) {
        Serial.println("  (none)");
    }
}

bool WiFiProv::saveScannedNetwork(int index, const String& pass) {
    if (index < 0 || index >= scannedCount) {
        return false;
    }
    Serial.println("Saving scanned WiFi: " + scannedSsids[index]);
    saveCredentials(scannedSsids[index], pass);
    return true;
}

bool WiFiProv::connectSavedSsid(const String& ssid) {
    for (int i = 0; i < MAX_WIFI_PROFILES; ++i) {
        String savedSsid;
        String savedPass;
        if (!getProfile(i, savedSsid, savedPass)) {
            continue;
        }
        if (savedSsid == ssid) {
            return connectToNetwork(savedSsid, savedPass);
        }
    }
    return false;
}

bool WiFiProv::connectWithCredentials(const String& ssid, const String& pass, bool persist) {
    if (persist) {
        saveCredentials(ssid, pass);
    }
    return connectToNetwork(ssid, pass);
}

uint8_t WiFiProv::getScannedCount() const {
    return scannedCount;
}

bool WiFiProv::getScannedNetwork(uint8_t index, String& ssid, int32_t& rssi, bool& open, bool& saved) {
    if (index >= scannedCount) {
        return false;
    }
    ssid = scannedSsids[index];
    rssi = scannedRssi[index];
    open = scannedOpen[index];
    saved = findProfileBySsid(ssid) >= 0;
    return true;
}

bool WiFiProv::hasSavedProfileForSsid(const String& ssid) {
    return findProfileBySsid(ssid) >= 0;
}
