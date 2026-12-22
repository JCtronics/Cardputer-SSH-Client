#include "wifi_mgr.h"

#include <WiFi.h>

static void applyActive(const AppState& app) {
    // copy active profile into runtime fields (already done by callers, but safe)
}

void wifiBegin(AppState& app) {
    WiFi.mode(WIFI_STA);
    WiFi.setAutoReconnect(true);
    WiFi.persistent(false);

    if (app.activeWifiIndex >= 0 && app.activeWifiIndex < (int)app.wifiCount) {
        strncpy(app.wifiSsid, app.wifiNetworks[app.activeWifiIndex].ssid, sizeof(app.wifiSsid) - 1);
        strncpy(app.wifiPass, app.wifiNetworks[app.activeWifiIndex].pass, sizeof(app.wifiPass) - 1);
    }

    if (app.wifiSsid[0] != '\0') {
        Serial.printf("[wifi] connecting to %s\n", app.wifiSsid);
        WiFi.begin(app.wifiSsid, app.wifiPass);
    } else {
        Serial.println("[wifi] no saved SSID");
    }
}

bool wifiConnectProfile(AppState& app, int index, uint32_t timeoutMs) {
    if (index < 0 || index >= (int)app.wifiCount) return false;
    app.activeWifiIndex = index;
    strncpy(app.wifiSsid, app.wifiNetworks[index].ssid, sizeof(app.wifiSsid) - 1);
    strncpy(app.wifiPass, app.wifiNetworks[index].pass, sizeof(app.wifiPass) - 1);

    WiFi.disconnect(false, false);
    delay(100);
    WiFi.begin(app.wifiSsid, app.wifiPass);

    uint32_t start = millis();
    while (WiFi.status() != WL_CONNECTED && (millis() - start) < timeoutMs) {
        delay(250);
    }
    app.wifiConnected = (WiFi.status() == WL_CONNECTED);
    if (app.wifiConnected) {
        app.wifiNetworks[index].lastRssi = WiFi.RSSI();
        Serial.printf("[wifi] connected: %s ip=%s rssi=%d\n", app.wifiSsid, WiFi.localIP().toString().c_str(), WiFi.RSSI());
    } else {
        Serial.printf("[wifi] connect failed ssid=%s status=%d\n", app.wifiSsid, (int)WiFi.status());
    }
    return app.wifiConnected;
}

bool wifiEnsureConnected(AppState& app, uint32_t timeoutMs) {
    if (WiFi.status() == WL_CONNECTED) {
        app.wifiConnected = true;
        return true;
    }

    // Try active first, then any enabled saved network
    if (app.activeWifiIndex >= 0 && app.activeWifiIndex < (int)app.wifiCount) {
        if (wifiConnectProfile(app, app.activeWifiIndex, timeoutMs)) return true;
    }
    for (size_t i = 0; i < app.wifiCount; ++i) {
        if ((int)i == app.activeWifiIndex) continue;
        if (!app.wifiNetworks[i].enabled) continue;
        if (app.wifiNetworks[i].ssid[0] == '\0') continue;
        if (wifiConnectProfile(app, (int)i, timeoutMs)) return true;
    }
    app.wifiConnected = false;
    return false;
}

void wifiDisconnect(AppState& app) {
    WiFi.disconnect(true, false);
    app.wifiConnected = false;
}

bool wifiIsConnected() { return WiFi.status() == WL_CONNECTED; }
int wifiRssi() { return WiFi.status() == WL_CONNECTED ? WiFi.RSSI() : 0; }
String wifiIp() { return WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString() : String("0.0.0.0"); }
String wifiSsid() { return WiFi.status() == WL_CONNECTED ? WiFi.SSID() : String(""); }

int wifiScan(WifiScanResult* out, int maxOut) {
    int n = WiFi.scanNetworks(/*async=*/false, /*hidden=*/true);
    if (n <= 0) return 0;
    int count = n < maxOut ? n : maxOut;
    // collect top maxOut by RSSI (small n)
    bool used[64];
    for (int i = 0; i < n && i < 64; ++i) used[i] = false;
    int written = 0;
    for (int k = 0; k < count; ++k) {
        int best = -1;
        for (int i = 0; i < n && i < 64; ++i) {
            if (used[i]) continue;
            if (best < 0 || WiFi.RSSI(i) > WiFi.RSSI(best)) best = i;
        }
        if (best < 0) break;
        used[best] = true;
        out[written].ssid = WiFi.SSID(best);
        out[written].rssi = WiFi.RSSI(best);
        out[written].secure = (WiFi.encryptionType(best) != WIFI_AUTH_OPEN);
        written++;
    }
    WiFi.scanDelete();
    return written;
}
