#pragma once

#include "app_state.h"

void wifiBegin(AppState& app);
bool wifiEnsureConnected(AppState& app, uint32_t timeoutMs = WIFI_CONNECT_TIMEOUT_MS);
bool wifiConnectProfile(AppState& app, int index, uint32_t timeoutMs = WIFI_CONNECT_TIMEOUT_MS);
void wifiDisconnect(AppState& app);
bool wifiIsConnected();
int  wifiRssi();
String wifiIp();
String wifiSsid();

struct WifiScanResult {
    String ssid;
    int rssi = -999;
    bool secure = false;
};

int wifiScan(WifiScanResult* out, int maxOut);
