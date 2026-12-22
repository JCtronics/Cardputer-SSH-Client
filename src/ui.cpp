#include "ui.h"
#include "wifi_mgr.h"
#include "host_store.h"
#include <M5Cardputer.h>

static uint16_t batteryColor(int pct) {
    if (pct < 0) return COL_DIM;
    if (pct < 20) return COL_ERR;
    if (pct < 40) return COL_WARN;
    return COL_ACCENT;
}

static void drawHeader(const char* title, const AppState* app = nullptr) {
    M5Cardputer.Display.fillRect(0, 0, SCREEN_W, STATUS_BAR_H, COL_BAR_BG);
    M5Cardputer.Display.setTextColor(COL_ACCENT, COL_BAR_BG);
    M5Cardputer.Display.setTextSize(1);
    M5Cardputer.Display.setCursor(2, 3);
    M5Cardputer.Display.print(title ? title : APP_NAME);

    // Right side: WiFi + battery
    String right;
    if (wifiIsConnected()) {
        right = String("W") + wifiRssi() + "dBm";
    } else {
        right = "W off";
    }

    int battPct = -1;
    bool charging = false;
    if (app && app->settings.showBattery) {
        // M5Unified power API
        battPct = M5Cardputer.Power.getBatteryLevel();
        charging = M5Cardputer.Power.isCharging();
    }

    char buf[48];
    if (battPct >= 0) {
        snprintf(buf, sizeof(buf), "%s %d%%%s", right.c_str(), battPct, charging ? "+" : "");
    } else {
        snprintf(buf, sizeof(buf), "%s", right.c_str());
    }
    String s(buf);
    int16_t x = SCREEN_W - (int16_t)s.length() * 6 - 2;
    M5Cardputer.Display.setTextColor(wifiIsConnected() ? COL_ACCENT : COL_WARN, COL_BAR_BG);
    M5Cardputer.Display.setCursor(x, 3);
    M5Cardputer.Display.print(s);
}

static void drawHint(const char* hint) {
    M5Cardputer.Display.fillRect(0, SCREEN_H - 12, SCREEN_W, 12, COL_BG);
    M5Cardputer.Display.setTextColor(COL_DIM, COL_BG);
    M5Cardputer.Display.setCursor(4, SCREEN_H - 10);
    M5Cardputer.Display.print(hint ? hint : "");
}

void uiInit() {
    // 90 degrees counter-clockwise from the previous rotation(1) = rotation(0)
    // (M5GFX: 0=0°, 1=90°CW, 2=180°, 3=270°CW; CCW from 1 => 0)
    M5Cardputer.Display.setRotation(0);
    M5Cardputer.Display.setTextSize(1);
    M5Cardputer.Display.setTextColor(COL_FG, COL_BG);
    M5Cardputer.Display.fillScreen(COL_BG);
}

void uiSetStatus(const AppState& app) {
    drawHeader("SSH", &app);
}

void uiDrawBoot(const char* msg) {
    M5Cardputer.Display.fillScreen(COL_BG);
    drawHeader(APP_NAME, nullptr);
    M5Cardputer.Display.setTextColor(COL_WHITE, COL_BG);
    M5Cardputer.Display.setCursor(6, 28);
    M5Cardputer.Display.println(APP_NAME);
    M5Cardputer.Display.setTextColor(COL_DIM, COL_BG);
    M5Cardputer.Display.setCursor(6, 42);
    M5Cardputer.Display.printf("v%s\n", APP_VERSION);
    M5Cardputer.Display.setCursor(6, 70);
    M5Cardputer.Display.setTextColor(COL_ACCENT, COL_BG);
    M5Cardputer.Display.println(msg ? msg : "");
}

void uiDrawMainMenu(AppState& app) {
    M5Cardputer.Display.fillScreen(COL_BG);
    drawHeader(APP_NAME, &app);

    const char* items[] = {"Connect to host", "Manage hosts", "WiFi setup", "Settings", "About"};
    const int n = 5;
    if (app.menuIndex < 0) app.menuIndex = 0;
    if (app.menuIndex >= n) app.menuIndex = n - 1;

    M5Cardputer.Display.setTextSize(1);
    int y = 22;
    for (int i = 0; i < n; ++i) {
        bool sel = (i == app.menuIndex);
        M5Cardputer.Display.fillRect(4, y - 2, SCREEN_W - 8, 12, sel ? COL_SEL_BG : COL_BG);
        M5Cardputer.Display.setCursor(8, y);
        M5Cardputer.Display.setTextColor(sel ? COL_WHITE : COL_DIM, sel ? COL_SEL_BG : COL_BG);
        M5Cardputer.Display.printf("%s%s", sel ? "> " : "  ", items[i]);
        y += 13;
    }

    M5Cardputer.Display.setCursor(6, SCREEN_H - 28);
    if (app.selectedHost >= 0 && app.selectedHost < (int)app.hostCount) {
        const HostProfile& h = app.hosts[app.selectedHost];
        M5Cardputer.Display.setTextColor(COL_ACCENT, COL_BG);
        M5Cardputer.Display.printf("Host: %s@%s:%u", h.username, h.host, (unsigned)h.port);
    } else {
        M5Cardputer.Display.setTextColor(COL_WARN, COL_BG);
        M5Cardputer.Display.print("Host: (none configured)");
    }

    drawHint(";/. nav  Enter select");
}

void uiDrawHostList(AppState& app) {
    M5Cardputer.Display.fillScreen(COL_BG);
    drawHeader("Hosts", &app);

    M5Cardputer.Display.setTextSize(1);
    if (app.hostCount == 0) {
        M5Cardputer.Display.setTextColor(COL_DIM, COL_BG);
        M5Cardputer.Display.setCursor(8, 30);
        M5Cardputer.Display.println("No saved hosts.");
        M5Cardputer.Display.setCursor(8, 44);
        M5Cardputer.Display.println("Press 'a' to add one.");
    } else {
        if (app.menuIndex < 0) app.menuIndex = 0;
        if (app.menuIndex >= (int)app.hostCount) app.menuIndex = (int)app.hostCount - 1;

        int y = 20;
        for (int i = 0; i < (int)app.hostCount && y < SCREEN_H - 26; ++i) {
            bool sel = (i == app.menuIndex);
            const HostProfile& h = app.hosts[i];
            M5Cardputer.Display.fillRect(2, y - 1, SCREEN_W - 4, 11, sel ? COL_SEL_BG : COL_BG);
            M5Cardputer.Display.setCursor(4, y);
            M5Cardputer.Display.setTextColor(sel ? COL_WHITE : COL_DIM, sel ? COL_SEL_BG : COL_BG);
            char line[64];
            const char* mode = (h.authMode == AuthMode::Key) ? "K" : (h.authMode == AuthMode::KeyOrPassword ? "K+P" : "P");
            snprintf(line, sizeof(line), "%s %s [%s] %s@%s", sel ? ">" : " ", h.label, mode, h.username, h.host);
            M5Cardputer.Display.print(line);
            y += 11;
        }
    }

    drawHint("a add e edit d del f forget-key Enter sel ` back");
}

void uiDrawWifiSetup(AppState& app, int field) {
    M5Cardputer.Display.fillScreen(COL_BG);
    drawHeader("WiFi", &app);

    M5Cardputer.Display.setTextSize(1);
    M5Cardputer.Display.setTextColor(COL_DIM, COL_BG);
    M5Cardputer.Display.setCursor(6, 18);
    M5Cardputer.Display.print("Saved networks (max 6):");

    int y = 30;
    int total = (int)app.wifiCount + 3; // + Scan/Add + Connect selected + Back
    if (field < 0) field = 0;
    if (field >= total) field = total - 1;

    for (int i = 0; i < (int)app.wifiCount; ++i) {
        bool sel = (field == i);
        WifiProfile& w = app.wifiNetworks[i];
        M5Cardputer.Display.fillRect(2, y - 1, SCREEN_W - 4, 11, sel ? COL_SEL_BG : COL_BG);
        M5Cardputer.Display.setCursor(4, y);
        M5Cardputer.Display.setTextColor(sel ? COL_WHITE : (i == app.activeWifiIndex ? COL_ACCENT : COL_DIM), sel ? COL_SEL_BG : COL_BG);
        char line[64];
        snprintf(line, sizeof(line), "%s %s%s", sel ? ">" : " ", w.ssid, (i == app.activeWifiIndex ? " *" : ""));
        M5Cardputer.Display.print(line);
        y += 11;
    }

    const char* actions[] = {"Scan / Add network", "Connect selected", "Back"};
    for (int j = 0; j < 3; ++j) {
        int idx = (int)app.wifiCount + j;
        bool sel = (field == idx);
        M5Cardputer.Display.fillRect(2, y - 1, SCREEN_W - 4, 11, sel ? COL_SEL_BG : COL_BG);
        M5Cardputer.Display.setCursor(4, y);
        M5Cardputer.Display.setTextColor(sel ? COL_WHITE : COL_CYAN, sel ? COL_SEL_BG : COL_BG);
        M5Cardputer.Display.printf("%s %s", sel ? ">" : " ", actions[j]);
        y += 11;
    }

    M5Cardputer.Display.setTextColor(COL_DIM, COL_BG);
    M5Cardputer.Display.setCursor(6, SCREEN_H - 24);
    if (wifiIsConnected()) M5Cardputer.Display.printf("Connected: %s %s", wifiSsid().c_str(), wifiIp().c_str());
    else M5Cardputer.Display.print("Not connected");
    drawHint(";/. nav Enter select Del=remove ` back");
}

void uiDrawWifiScan(AppState& app, const WifiScanResult* results, int count, int selected, bool scanning) {
    M5Cardputer.Display.fillScreen(COL_BG);
    drawHeader("WiFi Scan", &app);
    M5Cardputer.Display.setTextSize(1);

    if (scanning) {
        M5Cardputer.Display.setTextColor(COL_ACCENT, COL_BG);
        M5Cardputer.Display.setCursor(8, 40);
        M5Cardputer.Display.print("Scanning networks...");
        return;
    }

    if (count <= 0) {
        M5Cardputer.Display.setTextColor(COL_WARN, COL_BG);
        M5Cardputer.Display.setCursor(8, 30);
        M5Cardputer.Display.print("No networks found.");
        drawHint("r rescan  ` back");
        return;
    }

    int y = 20;
    for (int i = 0; i < count && y < SCREEN_H - 24; ++i) {
        bool sel = (i == selected);
        M5Cardputer.Display.fillRect(2, y - 1, SCREEN_W - 4, 11, sel ? COL_SEL_BG : COL_BG);
        M5Cardputer.Display.setCursor(4, y);
        M5Cardputer.Display.setTextColor(sel ? COL_WHITE : COL_DIM, sel ? COL_SEL_BG : COL_BG);
        char line[64];
        snprintf(line, sizeof(line), "%s %s (%d)%s", sel ? ">" : " ", results[i].ssid.c_str(), results[i].rssi, results[i].secure ? "*" : "");
        M5Cardputer.Display.print(line);
        y += 11;
    }
    drawHint("Enter select  r rescan  ` back");
}

void uiDrawHostEdit(AppState& app, HostProfile& draft, int field, bool newHost) {
    M5Cardputer.Display.fillScreen(COL_BG);
    drawHeader(newHost ? "Add Host" : "Edit Host", &app);

    const char* labels[] = {"Label", "Host/IP", "Port", "Username", "Auth", "Password", "Save pass", "Key path", "Save", "Cancel"};
    String vals[10];
    vals[0] = draft.label;
    vals[1] = draft.host;
    vals[2] = String(draft.port);
    vals[3] = draft.username;
    vals[4] = (draft.authMode == AuthMode::Password) ? "Password" : (draft.authMode == AuthMode::Key ? "Key" : "Key+Pass");
    vals[5] = draft.savePassword ? (strlen(draft.password) ? "(saved)" : "(set)") : "(not saved)";
    vals[6] = draft.savePassword ? "YES" : "NO";
    vals[7] = (draft.keyPath[0] ? draft.keyPath : "(none)");
    vals[8] = "";
    vals[9] = "";

    M5Cardputer.Display.setTextSize(1);
    int y = 16;
    for (int i = 0; i < 10; ++i) {
        bool sel = (i == field);
        M5Cardputer.Display.fillRect(2, y - 1, SCREEN_W - 4, 10, sel ? COL_SEL_BG : COL_BG);
        M5Cardputer.Display.setCursor(4, y);
        M5Cardputer.Display.setTextColor(sel ? COL_WHITE : COL_DIM, sel ? COL_SEL_BG : COL_BG);
        if (i < 8) M5Cardputer.Display.printf("%s%-9s %s", sel ? ">" : " ", labels[i], vals[i].c_str());
        else M5Cardputer.Display.printf("%s%s", sel ? ">" : " ", labels[i]);
        y += 10;
        if (y > SCREEN_H - 14) break;
    }

    drawHint(";/. nav  Enter edit  ` back");
}

void uiDrawConnecting(const AppState& app, const char* phase) {
    M5Cardputer.Display.fillScreen(COL_BG);
    drawHeader("Connecting", &app);

    M5Cardputer.Display.setTextSize(1);
    M5Cardputer.Display.setTextColor(COL_WHITE, COL_BG);
    M5Cardputer.Display.setCursor(6, 24);
    M5Cardputer.Display.printf("%s@%s:%u", app.activeHost.username, app.activeHost.host, (unsigned)app.activeHost.port);

    M5Cardputer.Display.setTextColor(COL_ACCENT, COL_BG);
    M5Cardputer.Display.setCursor(6, 40);
    M5Cardputer.Display.println(phase ? phase : "...");

    M5Cardputer.Display.setTextColor(COL_DIM, COL_BG);
    M5Cardputer.Display.setCursor(6, 62);
    M5Cardputer.Display.printf("WiFi: %s", wifiIsConnected() ? wifiIp().c_str() : "disconnected");

    M5Cardputer.Display.setCursor(6, 76);
    M5Cardputer.Display.printf("Auth: %s", app.activeHost.authMode == AuthMode::Password ? "password" : (app.activeHost.authMode == AuthMode::Key ? "key" : "key+password"));

    if (app.activeHost.keyPath[0] && app.activeHost.authMode != AuthMode::Password) {
        M5Cardputer.Display.setCursor(6, 90);
        M5Cardputer.Display.printf("Key: %s", app.activeHost.keyPath);
    }

    drawHint("` cancel  R retry");
}

void uiDrawTerminal(AppState& app) {
    // Terminal renderer draws content area; status bar is drawn separately.
    drawHeader("SSH", &app);
}

void uiDrawHostKeyVerify(const AppState& app) {
    M5Cardputer.Display.fillScreen(COL_BG);
    drawHeader(app.pendingHostKeyIsChanged ? "HOST KEY CHANGED" : "New Host Key", &app);

    M5Cardputer.Display.setTextSize(1);
    M5Cardputer.Display.setTextColor(app.pendingHostKeyIsChanged ? COL_ERR : COL_WARN, COL_BG);
    M5Cardputer.Display.setCursor(6, 20);
    M5Cardputer.Display.println(app.pendingHostKeyIsChanged
        ? "WARNING: host key changed!"
        : "Untrusted host key (TOFU).");

    M5Cardputer.Display.setTextColor(COL_DIM, COL_BG);
    M5Cardputer.Display.setCursor(6, 36);
    M5Cardputer.Display.println("Host:");
    M5Cardputer.Display.setTextColor(COL_WHITE, COL_BG);
    M5Cardputer.Display.setCursor(6, 48);
    M5Cardputer.Display.println(app.pendingHostKeyHost);

    M5Cardputer.Display.setTextColor(COL_DIM, COL_BG);
    M5Cardputer.Display.setCursor(6, 64);
    M5Cardputer.Display.println("SHA256 fingerprint:");
    M5Cardputer.Display.setTextColor(COL_ACCENT, COL_BG);
    M5Cardputer.Display.setCursor(6, 76);
    // Print fingerprint possibly wrapped
    String fp = app.pendingHostKeyFingerprint;
    for (int i = 0; i < (int)fp.length(); i += 38) {
        M5Cardputer.Display.println(fp.substring(i, i + 38));
    }

    M5Cardputer.Display.setTextColor(COL_WHITE, COL_BG);
    M5Cardputer.Display.setCursor(6, SCREEN_H - 24);
    M5Cardputer.Display.print("Enter=Accept+Save   `=Reject");
    drawHint(app.pendingHostKeyIsChanged ? "Only accept if expected" : "First connection (TOFU)");
}

void uiDrawPinPrompt(const char* title, const String& masked, const char* hint) {
    M5Cardputer.Display.fillScreen(COL_BG);
    drawHeader("Security", nullptr);
    M5Cardputer.Display.setTextSize(1);
    M5Cardputer.Display.setTextColor(COL_WHITE, COL_BG);
    M5Cardputer.Display.setCursor(8, 28);
    M5Cardputer.Display.println(title ? title : "Enter PIN");

    M5Cardputer.Display.fillRect(8, 52, SCREEN_W - 16, 18, COL_SEL_BG);
    M5Cardputer.Display.setCursor(10, 57);
    M5Cardputer.Display.setTextColor(COL_WHITE, COL_SEL_BG);
    M5Cardputer.Display.print(masked);
    M5Cardputer.Display.print("_");

    M5Cardputer.Display.setTextColor(COL_DIM, COL_BG);
    M5Cardputer.Display.setCursor(8, 82);
    M5Cardputer.Display.println(hint ? hint : "");
    drawHint("Enter=OK  ` cancel");
}

void uiDrawSettings(AppState& app) {
    M5Cardputer.Display.fillScreen(COL_BG);
    drawHeader("Settings", &app);

    const char* items[] = {
        "Terminal font",
        "Keepalive",
        "Auto reconnect",
        "Show battery",
        "Set/Clear PIN",
        "Forget passwords",
        "Back"
    };
    const int n = 7;
    if (app.menuIndex < 0) app.menuIndex = 0;
    if (app.menuIndex >= n) app.menuIndex = n - 1;

    int y = 20;
    M5Cardputer.Display.setTextSize(1);
    for (int i = 0; i < n; ++i) {
        bool sel = (i == app.menuIndex);
        M5Cardputer.Display.fillRect(2, y - 1, SCREEN_W - 4, 11, sel ? COL_SEL_BG : COL_BG);
        M5Cardputer.Display.setCursor(4, y);
        M5Cardputer.Display.setTextColor(sel ? COL_WHITE : COL_DIM, sel ? COL_SEL_BG : COL_BG);
        String val;
        switch (i) {
            case 0: val = (app.settings.termFontSize == 2) ? "Large (20 cols)" : "Small (40 cols)"; break;
            case 1: val = app.settings.keepaliveEnabled ? (String(app.settings.keepaliveSec) + "s") : "OFF"; break;
            case 2: val = app.settings.autoReconnect ? "ON" : "OFF"; break;
            case 3: val = app.settings.showBattery ? "ON" : "OFF"; break;
            case 4: val = hostStoreHasPin() ? "PIN set" : "No PIN"; break;
            case 5: val = "Clear saved"; break;
            default: val = ""; break;
        }
        if (val.length()) M5Cardputer.Display.printf("%s%-16s %s", sel ? ">" : " ", items[i], val.c_str());
        else M5Cardputer.Display.printf("%s%s", sel ? ">" : " ", items[i]);
        y += 12;
    }

    M5Cardputer.Display.setTextColor(COL_DIM, COL_BG);
    M5Cardputer.Display.setCursor(6, SCREEN_H - 24);
    M5Cardputer.Display.print("PIN protects saved passwords.");
    drawHint(";/. nav  Enter change  ` back");
}

void uiDrawError(const char* title, const char* msg) {
    M5Cardputer.Display.fillScreen(COL_BG);
    drawHeader(title ? title : "Error", nullptr);
    M5Cardputer.Display.setTextColor(COL_ERR, COL_BG);
    M5Cardputer.Display.setCursor(8, 24);
    M5Cardputer.Display.println(title ? title : "Error");
    M5Cardputer.Display.setTextColor(COL_FG, COL_BG);
    M5Cardputer.Display.setCursor(8, 42);
    String m = msg ? msg : "";
    int col = 0;
    for (size_t i = 0; i < m.length(); ++i) {
        char c = m[i];
        M5Cardputer.Display.print(c);
        col++;
        if (c == '\n' || col >= 38) { col = 0; M5Cardputer.Display.print('\n'); M5Cardputer.Display.setCursor(8, M5Cardputer.Display.getCursorY()); }
    }
    drawHint("Press any key");
}

void uiToast(const char* msg, uint16_t color) {
    M5Cardputer.Display.fillRect(0, SCREEN_H - 12, SCREEN_W, 12, COL_BAR_BG);
    M5Cardputer.Display.setTextColor(color, COL_BAR_BG);
    M5Cardputer.Display.setCursor(4, SCREEN_H - 10);
    M5Cardputer.Display.print(msg ? msg : "");
}
