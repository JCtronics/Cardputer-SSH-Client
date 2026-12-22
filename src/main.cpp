#include <Arduino.h>
#include <M5Cardputer.h>
#include <WiFi.h>
#include <SD.h>
#include <SPI.h>

#include "app_config.h"
#include "app_state.h"
#include "host_store.h"
#include "input.h"
#include "ssh_session.h"
#include "terminal.h"
#include "ui.h"
#include "wifi_mgr.h"

static AppState app;

// UI state for host editor
static HostProfile g_editDraft;
static int g_editField = 0;
static bool g_editIsNew = false;
static int g_editIndex = -1;

// WiFi UI
static int g_wifiField = 0;
static WifiScanResult g_scanResults[12];
static int g_scanCount = 0;
static int g_scanSelected = 0;
static bool g_scanScanning = false;

// Error display
static String g_errTitle;
static String g_errMsg;
static Screen g_errReturn = Screen::MainMenu;

// Connect/reconnect state
static bool g_pendingConnectAfterUnlock = false;
static String g_reconnectReason;
static HostProfile g_lastConnectedHost;
static bool g_hasLastHost = false;
static bool g_reconnectOffer = false;
static uint32_t g_lastReconnectAttemptMs = 0;
static uint8_t g_reconnectAttempts = 0;

// Passphrase prompt state
static bool g_waitingPassphrase = false;
static String g_passphraseValue;

// Status
static uint32_t g_lastStatusDraw = 0;

static void setStatus(const char* s) {
    strncpy(app.statusLine, s, sizeof(app.statusLine) - 1);
    app.statusLine[sizeof(app.statusLine) - 1] = '\0';
    Serial.printf("[status] %s\n", s);
}

static void showError(const String& title, const String& msg, Screen ret = Screen::MainMenu) {
    g_errTitle = title;
    g_errMsg = msg;
    g_errReturn = ret;
    app.prevScreen = app.screen;
    app.screen = Screen::Error;
    uiDrawError(g_errTitle.c_str(), g_errMsg.c_str());
}

static bool hostValid(const HostProfile& h) {
    return strlen(h.host) > 0 && strlen(h.username) > 0 && h.port > 0;
}

static const char* authModeName(AuthMode m) {
    switch (m) {
        case AuthMode::Password: return "Password";
        case AuthMode::Key: return "Key";
        case AuthMode::KeyOrPassword: return "Key+Pass";
    }
    return "?";
}

static void persistActiveHostFingerprintIfNeeded() {
    // If a host key was accepted, store fingerprint in the matching profile.
    if (app.pendingHostKeyFingerprint[0] == '\0') return;
    auto sameHost = [](const HostProfile& a, const HostProfile& b) {
        return strcmp(a.host, b.host) == 0 && a.port == b.port && strcmp(a.username, b.username) == 0;
    };
    int idx = -1;
    for (size_t i = 0; i < app.hostCount; ++i) {
        if (sameHost(app.hosts[i], app.activeHost)) { idx = (int)i; break; }
    }
    if (idx < 0 && app.selectedHost >= 0 && app.selectedHost < (int)app.hostCount) idx = app.selectedHost;
    if (idx < 0) return;
    HostProfile& h = app.hosts[idx];
    if (strcmp(h.lastFingerprint, app.pendingHostKeyFingerprint) != 0) {
        strncpy(h.lastFingerprint, app.pendingHostKeyFingerprint, sizeof(h.lastFingerprint) - 1);
        h.lastFingerprint[sizeof(h.lastFingerprint) - 1] = '\0';
        hostStoreSave(app);
    }
}

static bool ensureSdMounted(bool forceRetry = false) {
    static bool ok = false;
    static uint32_t lastTryMs = 0;
    if (ok) return true;
    uint32_t now = millis();
    if (!forceRetry && lastTryMs != 0 && (now - lastTryMs) < 3000) return false;
    lastTryMs = now;
    // Cardputer microSD uses SPI; M5Cardputer may have already configured pins.
    ok = SD.begin();
    Serial.printf("[sd] mount %s\n", ok ? "ok" : "failed");
    return ok;
}

static void beginHostEditNew() {
    g_editDraft = HostProfile{};
    g_editDraft.port = SSH_DEFAULT_PORT;
    g_editDraft.savePassword = false;
    g_editDraft.authMode = AuthMode::Password;
    g_editField = 0;
    g_editIsNew = true;
    g_editIndex = -1;
    uiDrawHostEdit(app, g_editDraft, g_editField, g_editIsNew);
    app.screen = Screen::HostEdit;
}

static void beginHostEditExisting(int idx) {
    if (idx < 0 || idx >= (int)app.hostCount) return;
    g_editDraft = app.hosts[idx];
    g_editField = 0;
    g_editIsNew = false;
    g_editIndex = idx;
    uiDrawHostEdit(app, g_editDraft, g_editField, g_editIsNew);
    app.screen = Screen::HostEdit;
}

static void beginWifiSetup() {
    g_wifiField = 0;
    app.screen = Screen::WifiSetup;
    uiDrawWifiSetup(app, g_wifiField);
}

static void beginSettings() {
    app.menuIndex = 0;
    app.screen = Screen::Settings;
    uiDrawSettings(app);
}

static void drawTerminalHeader() {
    static char lastLine[96] = {0};
    char line[96];
    uint32_t sec = (millis() - app.connectStartMs) / 1000;
    char mid[48];
    snprintf(mid, sizeof(mid), "%s@%s %02lu:%02lu", app.activeHost.username, app.activeHost.host,
             (unsigned long)(sec / 60), (unsigned long)(sec % 60));
    String right;
    if (wifiIsConnected()) right = String("W") + wifiRssi();
    else right = "Woff";
    if (app.settings.showBattery) {
        int batt = M5Cardputer.Power.getBatteryLevel();
        right += " ";
        right += String(batt);
        right += "%";
        if (M5Cardputer.Power.isCharging()) right += "+";
    }
    snprintf(line, sizeof(line), "%s|%s", mid, right.c_str());
    if (strcmp(line, lastLine) == 0) return;
    strncpy(lastLine, line, sizeof(lastLine) - 1);
    lastLine[sizeof(lastLine) - 1] = '\0';

    M5Cardputer.Display.startWrite();
    M5Cardputer.Display.fillRect(0, 0, SCREEN_W, STATUS_BAR_H, COL_BAR_BG);
    M5Cardputer.Display.setTextSize(1);
    M5Cardputer.Display.setTextColor(COL_ACCENT, COL_BAR_BG);
    M5Cardputer.Display.setCursor(2, 3);
    M5Cardputer.Display.print("SSH ");

    M5Cardputer.Display.setTextColor(COL_WHITE, COL_BAR_BG);
    M5Cardputer.Display.print(mid);

    int16_t x = SCREEN_W - (int16_t)right.length() * 6 - 2;
    if (x < 150) x = 150;
    M5Cardputer.Display.setCursor(x, 3);
    M5Cardputer.Display.setTextColor(wifiIsConnected() ? COL_ACCENT : COL_WARN, COL_BAR_BG);
    M5Cardputer.Display.print(right);
    M5Cardputer.Display.endWrite();
}

static bool promptPinAndUnlock(const char* title) {
    if (!hostStoreHasPin()) {
        hostStoreUnlockWithPin(app, "");
        return true;
    }
    String pin;
    for (;;) {
        String masked;
        for (size_t i = 0; i < pin.length(); ++i) masked += '*';
        uiDrawPinPrompt(title, masked, "Enter device PIN (Enter=OK, `=cancel)");
        KeyEvent ev;
        bool got = false;
        while (!got) {
            M5Cardputer.update();
            got = inputPoll(ev);
            delay(10);
        }
        if (ev.kind == KeyKind::Char && pin.length() < 16) pin += ev.ch;
        else if (ev.kind == KeyKind::Backspace && pin.length() > 0) pin.remove(pin.length() - 1);
        else if (ev.kind == KeyKind::Esc) return false;
        else if (ev.kind == KeyKind::Enter) break;
    }
    if (!hostStoreUnlockWithPin(app, pin)) {
        showError("PIN incorrect", "The PIN did not match.", Screen::MainMenu);
        return false;
    }
    // Reload hosts/WiFi so encrypted secrets can be decrypted now
    hostStoreLoad(app);
    hostStoreLoadWifi(app);
    // keep runtime wifi fields in sync with active profile
    if (app.activeWifiIndex >= 0 && app.activeWifiIndex < (int)app.wifiCount) {
        strncpy(app.wifiSsid, app.wifiNetworks[app.activeWifiIndex].ssid, sizeof(app.wifiSsid) - 1);
        strncpy(app.wifiPass, app.wifiNetworks[app.activeWifiIndex].pass, sizeof(app.wifiPass) - 1);
    }
    return true;
}

static void connectHostProfile(const HostProfile& host, int selectedIndex = -1);

static void startConnectSelected() {
    if (app.selectedHost < 0 || app.selectedHost >= (int)app.hostCount) {
        showError("No host", "Add a host first (Manage hosts).", Screen::MainMenu);
        return;
    }
    connectHostProfile(app.hosts[app.selectedHost], app.selectedHost);
}

static void connectHostProfile(const HostProfile& host, int selectedIndex) {
    // Unlock secrets if needed (for saved encrypted passwords)
    if (!app.secretsUnlocked && hostStoreHasPin()) {
        g_pendingConnectAfterUnlock = true;
        if (!promptPinAndUnlock("Unlock for SSH")) {
            g_pendingConnectAfterUnlock = false;
            return;
        }
        // reload host from store in case decryption now available
        if (selectedIndex >= 0 && selectedIndex < (int)app.hostCount) {
            // hostStoreLoad was called by promptPinAndUnlock
            app.activeHost = app.hosts[selectedIndex];
        } else {
            // try to find matching host
            bool found = false;
            for (size_t i = 0; i < app.hostCount; ++i) {
                if (strcmp(app.hosts[i].host, host.host) == 0 &&
                    strcmp(app.hosts[i].username, host.username) == 0 &&
                    app.hosts[i].port == host.port) {
                    app.activeHost = app.hosts[i];
                    app.selectedHost = (int)i;
                    found = true;
                    break;
                }
            }
            if (!found) app.activeHost = host;
        }
    } else {
        app.activeHost = host;
    }
    g_pendingConnectAfterUnlock = false;

    if (!hostValid(app.activeHost)) {
        showError("Bad host", "Host profile is missing host/user.", Screen::HostList);
        return;
    }

    // Need WiFi
    if (!wifiIsConnected()) {
        uiDrawConnecting(app, "Connecting WiFi...");
        setStatus("Connecting WiFi...");
        if (!wifiEnsureConnected(app, WIFI_CONNECT_TIMEOUT_MS)) {
            showError("WiFi failed", "Could not connect to WiFi. Check WiFi setup.", Screen::MainMenu);
            return;
        }
    }

    // Password prompt when needed
    if ((app.activeHost.authMode == AuthMode::Password || app.activeHost.authMode == AuthMode::KeyOrPassword) &&
        strlen(app.activeHost.password) == 0) {
        if (app.activeHost.authMode == AuthMode::Password) {
            String p = inputTextPrompt("SSH Password", "", true, MAX_PASS_LEN);
            if (p.length() == 0) {
                showError("No password", "Password required for password auth.", Screen::MainMenu);
                return;
            }
            strncpy(app.activeHost.password, p.c_str(), sizeof(app.activeHost.password) - 1);
            app.activeHost.password[sizeof(app.activeHost.password) - 1] = '\0';
        }
    }

    // Key auth preflight
    if (app.activeHost.authMode != AuthMode::Password) {
        if (app.activeHost.keyPath[0] == '\0' && app.activeHost.authMode == AuthMode::Key) {
            showError("No key path", "Set key path (e.g. /keys/id_ed25519) in host profile.", Screen::HostList);
            return;
        }
        if (app.activeHost.keyPath[0] != '\0' && !ensureSdMounted()) {
            if (app.activeHost.authMode == AuthMode::Key) {
                showError("SD required", "Key auth needs SD card mounted (key file path).", Screen::MainMenu);
                return;
            } else {
                uiToast("SD not mounted; key auth may fail", COL_WARN);
            }
        }
    }

    // Update last used for matching stored host
    int idx = selectedIndex;
    if (idx < 0) {
        for (size_t i = 0; i < app.hostCount; ++i) {
            if (strcmp(app.hosts[i].host, app.activeHost.host) == 0 &&
                strcmp(app.hosts[i].username, app.activeHost.username) == 0 &&
                app.hosts[i].port == app.activeHost.port) { idx = (int)i; break; }
        }
    }
    if (idx >= 0 && idx < (int)app.hostCount) {
        app.hosts[idx].lastUsed++;
        app.selectedHost = idx;
        hostStoreSave(app);
    }

    termClear(app);
    termAppendLine(app, "=== Cardputer SSH ===", 2);
    {
        char line[160];
        snprintf(line, sizeof(line), "Connecting to %s@%s:%u (%s)...",
                 app.activeHost.username, app.activeHost.host, (unsigned)app.activeHost.port, authModeName(app.activeHost.authMode));
        termAppendLine(app, line, 8);
    }

    g_lastConnectedHost = app.activeHost;
    g_hasLastHost = true;
    g_reconnectOffer = false;
    g_reconnectReason = "";
    g_waitingPassphrase = false;
    g_passphraseValue = "";
    g_reconnectAttempts = 0;
    g_lastReconnectAttemptMs = 0;

    app.screen = Screen::Connecting;
    uiDrawConnecting(app, "Starting SSH session...");
    setStatus("Starting SSH...");
    sshRequestConnect(app, app.activeHost);
}

static void handleMainMenuKey(const KeyEvent& ev) {
    const int itemCount = 5;
    if (ev.kind == KeyKind::Down) {
        app.menuIndex = (app.menuIndex + 1) % itemCount;
        uiDrawMainMenu(app);
    } else if (ev.kind == KeyKind::Up) {
        app.menuIndex = (app.menuIndex - 1 + itemCount) % itemCount;
        uiDrawMainMenu(app);
    } else if (ev.kind == KeyKind::Enter) {
        switch (app.menuIndex) {
            case 0: startConnectSelected(); break;
            case 1:
                app.menuIndex = app.selectedHost >= 0 ? app.selectedHost : 0;
                app.screen = Screen::HostList;
                uiDrawHostList(app);
                break;
            case 2: beginWifiSetup(); break;
            case 3: beginSettings(); break;
            case 4:
                showError("About / Help",
                    "Cardputer SSH v0.2.0\n"
                    "- SSH password/key auth\n"
                    "- Host key TOFU verify\n"
                    "- WiFi scan + profiles\n"
                    "- Encrypted saved secrets (PIN)\n"
                    "- Keepalive + auto-reconnect\n\n"
                    "Keys:\n"
                    "Main: ;/. nav Enter sel R reconnect\n"
                    "Term: Fn+;/./, arrows move\n"
                    "Term: Fn+U/N scroll Fn+B bottom\n"
                    "Term: Fn+` Esc  Ctrl+X disconnect\n"
                    "Host list: A add E edit D del F forget key\n"
                    "WiFi: R rescan D/Del remove",
                    Screen::MainMenu);
                break;
        }
    } else if (ev.kind == KeyKind::Char && (ev.ch == 'r' || ev.ch == 'R')) {
        if (g_hasLastHost) {
            // reconnect the actual last connected host (not just selected)
            int idx = -1;
            for (size_t i = 0; i < app.hostCount; ++i) {
                if (strcmp(app.hosts[i].host, g_lastConnectedHost.host) == 0 &&
                    strcmp(app.hosts[i].username, g_lastConnectedHost.username) == 0 &&
                    app.hosts[i].port == g_lastConnectedHost.port) {
                    idx = (int)i;
                    break;
                }
            }
            connectHostProfile(g_lastConnectedHost, idx);
        } else {
            uiToast("No previous connection", COL_WARN);
        }
    }
}

static void handleHostListKey(const KeyEvent& ev) {
    if (ev.kind == KeyKind::Down) {
        if (app.hostCount > 0) { app.menuIndex = (app.menuIndex + 1) % (int)app.hostCount; uiDrawHostList(app); }
    } else if (ev.kind == KeyKind::Up) {
        if (app.hostCount > 0) { app.menuIndex = (app.menuIndex - 1 + (int)app.hostCount) % (int)app.hostCount; uiDrawHostList(app); }
    } else if (ev.kind == KeyKind::Char && (ev.ch == 'a' || ev.ch == 'A')) {
        beginHostEditNew();
    } else if (ev.kind == KeyKind::Char && (ev.ch == 'e' || ev.ch == 'E')) {
        if (app.hostCount > 0) beginHostEditExisting(app.menuIndex);
    } else if (ev.kind == KeyKind::Char && (ev.ch == 'd' || ev.ch == 'D')) {
        if (app.hostCount > 0 && app.menuIndex >= 0 && app.menuIndex < (int)app.hostCount) {
            for (int i = app.menuIndex; i < (int)app.hostCount - 1; ++i) app.hosts[i] = app.hosts[i + 1];
            app.hostCount--;
            if (app.selectedHost == app.menuIndex) app.selectedHost = (app.hostCount > 0) ? 0 : -1;
            else if (app.selectedHost > app.menuIndex) app.selectedHost--;
            if (app.menuIndex >= (int)app.hostCount) app.menuIndex = (int)app.hostCount - 1;
            if (app.menuIndex < 0) app.menuIndex = 0;
            hostStoreSave(app);
            uiDrawHostList(app);
        }
    } else if (ev.kind == KeyKind::Char && (ev.ch == 'f' || ev.ch == 'F')) {
        // Forget saved host key fingerprint (TOFU reset) for selected host.
        if (app.hostCount > 0 && app.menuIndex >= 0 && app.menuIndex < (int)app.hostCount) {
            app.hosts[app.menuIndex].lastFingerprint[0] = '\0';
            hostStoreSave(app);
            uiToast("Host key fingerprint cleared", COL_WARN);
            uiDrawHostList(app);
        }
    } else if (ev.kind == KeyKind::Enter) {
        if (app.hostCount > 0 && app.menuIndex >= 0 && app.menuIndex < (int)app.hostCount) {
            app.selectedHost = app.menuIndex;
            hostStoreSave(app);
            app.menuIndex = 0;
            app.screen = Screen::MainMenu;
            uiDrawMainMenu(app);
        }
    } else if (ev.kind == KeyKind::Esc) {
        app.menuIndex = 0;
        app.screen = Screen::MainMenu;
        uiDrawMainMenu(app);
    }
}

static void saveHostDraft() {
    // Basic normalization
    if (g_editDraft.label[0] == '\0') {
        snprintf(g_editDraft.label, sizeof(g_editDraft.label), "%s@%s", g_editDraft.username, g_editDraft.host);
    }
    if (!hostValid(g_editDraft)) {
        showError("Invalid host", "Host and username are required.", Screen::HostEdit);
        return;
    }
    // If password not being saved, wipe it
    if (!g_editDraft.savePassword) {
        // keep password in memory for this draft? no, save means persist
        g_editDraft.password[0] = '\0';
    }
    // If saving password but locked, block
    if (g_editDraft.savePassword && !app.secretsUnlocked && hostStoreHasPin()) {
        showError("Locked", "Unlock/set PIN in Settings before saving passwords.", Screen::HostEdit);
        return;
    }

    if (g_editIsNew) {
        if (app.hostCount >= MAX_HOSTS) {
            showError("Host list full", "Max hosts reached. Delete one first.", Screen::HostList);
            return;
        }
        app.hosts[app.hostCount++] = g_editDraft;
        app.selectedHost = (int)app.hostCount - 1;
    } else {
        if (g_editIndex < 0 || g_editIndex >= (int)app.hostCount) return;
        // preserve fingerprint/lastUsed if not set
        if (g_editDraft.lastFingerprint[0] == '\0') {
            strncpy(g_editDraft.lastFingerprint, app.hosts[g_editIndex].lastFingerprint, sizeof(g_editDraft.lastFingerprint) - 1);
        }
        if (g_editDraft.lastUsed == 0) g_editDraft.lastUsed = app.hosts[g_editIndex].lastUsed;
        app.hosts[g_editIndex] = g_editDraft;
        app.selectedHost = g_editIndex;
    }

    hostStoreSave(app);
    app.screen = Screen::HostList;
    app.menuIndex = app.selectedHost;
    uiDrawHostList(app);
}

static void handleHostEditKey(const KeyEvent& ev) {
    const int fieldCount = 10; // Label,Host,Port,User,Auth,Password,SavePass,KeyPath,Save,Cancel
    if (ev.kind == KeyKind::Down) {
        g_editField = (g_editField + 1) % fieldCount;
        uiDrawHostEdit(app, g_editDraft, g_editField, g_editIsNew);
        return;
    }
    if (ev.kind == KeyKind::Up) {
        g_editField = (g_editField - 1 + fieldCount) % fieldCount;
        uiDrawHostEdit(app, g_editDraft, g_editField, g_editIsNew);
        return;
    }
    if (ev.kind == KeyKind::Esc) {
        app.screen = Screen::HostList;
        uiDrawHostList(app);
        return;
    }
    if (ev.kind != KeyKind::Enter) return;

    switch (g_editField) {
        case 0: { // Label
            String v = inputTextPrompt("Label", g_editDraft.label, false, MAX_LABEL_LEN);
            strncpy(g_editDraft.label, v.c_str(), sizeof(g_editDraft.label) - 1);
            break;
        }
        case 1: { // Host
            String v = inputTextPrompt("Host / IP", g_editDraft.host, false, MAX_HOST_LEN);
            strncpy(g_editDraft.host, v.c_str(), sizeof(g_editDraft.host) - 1);
            break;
        }
        case 2: { // Port
            String v = inputTextPrompt("Port", String(g_editDraft.port).c_str(), false, 5);
            int p = v.toInt();
            if (p > 0 && p < 65536) g_editDraft.port = (uint16_t)p;
            break;
        }
        case 3: { // Username
            String v = inputTextPrompt("Username", g_editDraft.username, false, MAX_USER_LEN);
            strncpy(g_editDraft.username, v.c_str(), sizeof(g_editDraft.username) - 1);
            break;
        }
        case 4: { // Auth mode
            int m = (int)g_editDraft.authMode;
            m = (m + 1) % 3;
            g_editDraft.authMode = (AuthMode)m;
            break;
        }
        case 5: { // Password
            String v = inputTextPrompt("Password (empty=keep)", "", true, MAX_PASS_LEN);
            if (v.length() > 0) {
                strncpy(g_editDraft.password, v.c_str(), sizeof(g_editDraft.password) - 1);
                g_editDraft.password[sizeof(g_editDraft.password) - 1] = '\0';
            }
            break;
        }
        case 6: // Save password
            g_editDraft.savePassword = !g_editDraft.savePassword;
            if (!g_editDraft.savePassword) g_editDraft.password[0] = '\0';
            break;
        case 7: { // Key path
            String v = inputTextPrompt("Key path (/keys/id_ed25519)", g_editDraft.keyPath, false, MAX_KEY_PATH_LEN);
            strncpy(g_editDraft.keyPath, v.c_str(), sizeof(g_editDraft.keyPath) - 1);
            break;
        }
        case 8: // Save
            saveHostDraft();
            return;
        case 9: // Cancel
            app.screen = Screen::HostList;
            uiDrawHostList(app);
            return;
    }

    uiDrawHostEdit(app, g_editDraft, g_editField, g_editIsNew);
}

static void doWifiScan() {
    app.screen = Screen::WifiScan;
    g_scanScanning = true;
    g_scanCount = 0;
    g_scanSelected = 0;
    uiDrawWifiScan(app, g_scanResults, g_scanCount, g_scanSelected, true);
    // Scan (blocking, but quick enough)
    g_scanCount = wifiScan(g_scanResults, 12);
    g_scanScanning = false;
    g_scanSelected = 0;
    uiDrawWifiScan(app, g_scanResults, g_scanCount, g_scanSelected, false);
}

static void addOrUpdateWifiProfile(const String& ssid, const String& pass) {
    // Update existing
    for (size_t i = 0; i < app.wifiCount; ++i) {
        if (ssid.equals(app.wifiNetworks[i].ssid)) {
            strncpy(app.wifiNetworks[i].pass, pass.c_str(), sizeof(app.wifiNetworks[i].pass) - 1);
            app.wifiNetworks[i].pass[sizeof(app.wifiNetworks[i].pass) - 1] = '\0';
            app.wifiNetworks[i].enabled = true;
            app.activeWifiIndex = (int)i;
            hostStoreSaveWifi(app);
            return;
        }
    }
    if (app.wifiCount >= MAX_WIFI_NETWORKS) {
        showError("WiFi list full", "Max saved networks reached. Delete one first.", Screen::WifiSetup);
        return;
    }
    WifiProfile& w = app.wifiNetworks[app.wifiCount++];
    memset(&w, 0, sizeof(w));
    strncpy(w.ssid, ssid.c_str(), sizeof(w.ssid) - 1);
    strncpy(w.pass, pass.c_str(), sizeof(w.pass) - 1);
    w.enabled = true;
    app.activeWifiIndex = (int)app.wifiCount - 1;
    strncpy(app.wifiSsid, w.ssid, sizeof(app.wifiSsid) - 1);
    strncpy(app.wifiPass, w.pass, sizeof(app.wifiPass) - 1);
    hostStoreSaveWifi(app);
}

static void handleWifiScanKey(const KeyEvent& ev) {
    if (g_scanScanning) return;
    if (ev.kind == KeyKind::Esc) {
        app.screen = Screen::WifiSetup;
        uiDrawWifiSetup(app, g_wifiField);
        return;
    }
    if (ev.kind == KeyKind::Char && (ev.ch == 'r' || ev.ch == 'R')) {
        doWifiScan();
        return;
    }
    if (ev.kind == KeyKind::Down) {
        if (g_scanCount > 0) { g_scanSelected = (g_scanSelected + 1) % g_scanCount; uiDrawWifiScan(app, g_scanResults, g_scanCount, g_scanSelected, false); }
        return;
    }
    if (ev.kind == KeyKind::Up) {
        if (g_scanCount > 0) { g_scanSelected = (g_scanSelected - 1 + g_scanCount) % g_scanCount; uiDrawWifiScan(app, g_scanResults, g_scanCount, g_scanSelected, false); }
        return;
    }
    if (ev.kind == KeyKind::Enter) {
        if (g_scanCount <= 0 || g_scanSelected < 0 || g_scanSelected >= g_scanCount) return;
        String ssid = g_scanResults[g_scanSelected].ssid;
        String pass = "";
        if (g_scanResults[g_scanSelected].secure) {
            pass = inputTextPrompt("WiFi password", "", true, 64);
        }
        addOrUpdateWifiProfile(ssid, pass);
        app.screen = Screen::WifiSetup;
        uiDrawWifiSetup(app, g_wifiField);
        return;
    }
}

static void handleWifiSetupKey(const KeyEvent& ev) {
    int total = (int)app.wifiCount + 3; // Scan/Add, Connect, Back
    auto clampField = [&]() {
        if (g_wifiField < 0) g_wifiField = 0;
        if (g_wifiField >= total) g_wifiField = total - 1;
    };

    if (ev.kind == KeyKind::Down) { g_wifiField++; clampField(); uiDrawWifiSetup(app, g_wifiField); return; }
    if (ev.kind == KeyKind::Up) { g_wifiField--; clampField(); uiDrawWifiSetup(app, g_wifiField); return; }
    if (ev.kind == KeyKind::Esc) { app.screen = Screen::MainMenu; app.menuIndex = 0; uiDrawMainMenu(app); return; }

    // Delete selected network
    if ((ev.kind == KeyKind::Char && (ev.ch == 'd' || ev.ch == 'D')) || (ev.kind == KeyKind::Backspace)) {
        if (g_wifiField >= 0 && g_wifiField < (int)app.wifiCount) {
            for (int i = g_wifiField; i < (int)app.wifiCount - 1; ++i) app.wifiNetworks[i] = app.wifiNetworks[i + 1];
            app.wifiCount--;
            if (app.activeWifiIndex == g_wifiField) app.activeWifiIndex = (app.wifiCount > 0 ? 0 : -1);
            else if (app.activeWifiIndex > g_wifiField) app.activeWifiIndex--;
            hostStoreSaveWifi(app);
            clampField();
            uiDrawWifiSetup(app, g_wifiField);
        }
        return;
    }

    if (ev.kind != KeyKind::Enter) return;

    if (g_wifiField < (int)app.wifiCount) {
        // Select active network
        app.activeWifiIndex = g_wifiField;
        strncpy(app.wifiSsid, app.wifiNetworks[g_wifiField].ssid, sizeof(app.wifiSsid) - 1);
        strncpy(app.wifiPass, app.wifiNetworks[g_wifiField].pass, sizeof(app.wifiPass) - 1);
        hostStoreSaveWifi(app);
        uiDrawWifiSetup(app, g_wifiField);
        return;
    }

    int action = g_wifiField - (int)app.wifiCount;
    if (action == 0) {
        // Scan / Add
        doWifiScan();
        return;
    } else if (action == 1) {
        // Connect selected
        if (app.activeWifiIndex < 0 || app.activeWifiIndex >= (int)app.wifiCount) {
            showError("No WiFi selected", "Select a saved network first.", Screen::WifiSetup);
            return;
        }
        uiDrawConnecting(app, "Connecting WiFi...");
        bool ok = wifiConnectProfile(app, app.activeWifiIndex, WIFI_CONNECT_TIMEOUT_MS);
        if (ok) {
            hostStoreSaveWifi(app);
            app.screen = Screen::WifiSetup;
            uiDrawWifiSetup(app, g_wifiField);
            uiToast("WiFi connected", COL_ACCENT);
        } else {
            showError("WiFi failed", "Could not connect to selected network.", Screen::WifiSetup);
        }
        return;
    } else {
        // Back
        app.screen = Screen::MainMenu;
        app.menuIndex = 0;
        uiDrawMainMenu(app);
        return;
    }
}

static void handleSettingsKey(const KeyEvent& ev) {
    const int n = 7;
    if (ev.kind == KeyKind::Down) { app.menuIndex = (app.menuIndex + 1) % n; uiDrawSettings(app); return; }
    if (ev.kind == KeyKind::Up) { app.menuIndex = (app.menuIndex - 1 + n) % n; uiDrawSettings(app); return; }
    if (ev.kind == KeyKind::Esc) { app.screen = Screen::MainMenu; app.menuIndex = 0; uiDrawMainMenu(app); return; }
    if (ev.kind != KeyKind::Enter) return;

    switch (app.menuIndex) {
        case 0: // terminal font
            app.settings.termFontSize = (app.settings.termFontSize == 1) ? 2 : 1;
            termSetFont(app, app.settings.termFontSize);
            hostStoreSaveSettings(app);
            // If a session is active, ask it to resize the PTY/window size.
            if (sshIsActive(app)) {
                SshCommand cmd{};
                cmd.type = SshCommand::Type::Resize;
                cmd.termCols = app.termCols;
                cmd.termRows = app.termRows;
                xQueueSend(app.sshCmdQ, &cmd, pdMS_TO_TICKS(50));
            }
            break;
        case 1: // keepalive
            if (!app.settings.keepaliveEnabled) { app.settings.keepaliveEnabled = true; app.settings.keepaliveSec = 15; }
            else if (app.settings.keepaliveSec == 15) app.settings.keepaliveSec = 30;
            else if (app.settings.keepaliveSec == 30) app.settings.keepaliveSec = 60;
            else { app.settings.keepaliveEnabled = false; app.settings.keepaliveSec = 15; }
            hostStoreSaveSettings(app);
            break;
        case 2: // auto reconnect
            app.settings.autoReconnect = !app.settings.autoReconnect;
            hostStoreSaveSettings(app);
            break;
        case 3: // show battery
            app.settings.showBattery = !app.settings.showBattery;
            hostStoreSaveSettings(app);
            break;
        case 4: { // PIN
            if (!hostStoreHasPin()) {
                String p1 = inputTextPrompt("Set PIN (4-8 digits)", "", true, 8);
                if (p1.length() < 4) { showError("PIN too short", "Use at least 4 characters/digits.", Screen::Settings); return; }
                String p2 = inputTextPrompt("Confirm PIN", "", true, 8);
                if (p1 != p2) { showError("PIN mismatch", "PINs did not match.", Screen::Settings); return; }
                if (hostStoreSetPin(p1)) {
                    hostStoreLoadPin(app);
                    if (!hostStoreUnlockWithPin(app, p1)) {
                        showError("PIN error", "PIN was saved but unlock failed.", Screen::Settings);
                        return;
                    }
                    // Re-save hosts so any saved passwords become encrypted with PIN-derived key.
                    hostStoreSave(app);
                    showError("PIN set", "PIN set. Saved passwords are encrypted (AES-256-GCM, PIN-derived key).", Screen::Settings);
                    return;
                }
            } else {
                // clear PIN (requires current PIN)
                if (!promptPinAndUnlock("Current PIN to clear")) return;
                // Reload plaintext secrets before clearing PIN
                hostStoreLoad(app);
                hostStoreSetPin("");
                hostStoreLoadPin(app);
                hostStoreLock(app); // no pin => unlocked/plaintext mode
                // re-save hosts (passwords become plaintext in storage again, but only if saved)
                hostStoreSave(app);
                showError("PIN cleared", "PIN removed. Saved passwords are no longer PIN-protected.", Screen::Settings);
                return;
            }
            break;
        }
        case 5: // forget passwords
            hostStoreForgetPasswords(app);
            showError("Passwords cleared", "Saved passwords removed from all hosts.", Screen::Settings);
            return;
        case 6: // back
            app.screen = Screen::MainMenu;
            app.menuIndex = 0;
            uiDrawMainMenu(app);
            return;
    }
    uiDrawSettings(app);
}

static void handleHostKeyVerifyKey(const KeyEvent& ev) {
    if (ev.kind == KeyKind::Enter) {
        // Accept and persist fingerprint
        sshRespondHostKey(app, true);
        // fingerprint was already copied by ssh task into pendingHostKeyFingerprint
        persistActiveHostFingerprintIfNeeded();
        // return to connecting/terminal screen; ssh task will continue
        app.screen = Screen::Connecting;
        uiDrawConnecting(app, "Host key accepted. Continuing...");
    } else if (ev.kind == KeyKind::Esc) {
        sshRespondHostKey(app, false);
        app.screen = Screen::MainMenu;
        uiDrawMainMenu(app);
    }
}

static void handlePassphrasePrompt(const String& prompt) {
    g_waitingPassphrase = true;
    g_passphraseValue = inputTextPrompt(prompt.c_str(), "", true, 64);
    g_waitingPassphrase = false;
    sshRespondPassphrase(app, g_passphraseValue);
    g_passphraseValue = "";
    // If we're on terminal/connecting, redraw
    if (app.screen == Screen::Terminal) { drawTerminalHeader(); termRender(app); }
    else if (app.screen == Screen::Connecting) uiDrawConnecting(app, "Passphrase sent...");
}

static void processSshEvents() {
    if (!app.sshEventQ) return;
    SshEvent ev;
    while (xQueueReceive(app.sshEventQ, &ev, 0) == pdTRUE) {
        switch (ev.type) {
            case SshEventType::Status:
                setStatus(ev.message);
                if (app.screen == Screen::Connecting) uiDrawConnecting(app, ev.message);
                break;
            case SshEventType::Connected:
                setStatus(ev.message);
                if (app.screen == Screen::Connecting) uiDrawConnecting(app, ev.message);
                break;
            case SshEventType::AuthOk:
                setStatus(ev.message);
                if (app.screen == Screen::Connecting) uiDrawConnecting(app, ev.message);
                break;
            case SshEventType::ShellReady:
                setStatus("Connected");
                app.connectStartMs = millis();
                app.screen = Screen::Terminal;
                drawTerminalHeader();
                termRender(app);
                break;
            case SshEventType::HostKeyNew:
            case SshEventType::HostKeyChanged:
                // SSH task has filled pendingHostKeyFingerprint/Host and hostKeyDecisionPending
                app.screen = Screen::HostKeyVerify;
                uiDrawHostKeyVerify(app);
                break;
            case SshEventType::NeedPassphrase:
                handlePassphrasePrompt(String(ev.message));
                break;
            case SshEventType::Data:
                if (ev.len > 0) {
                    termWrite(app, ev.data, ev.len);
                    // don't render here if not on terminal; render later
                }
                break;
            case SshEventType::Disconnected: {
                setStatus(ev.message);
                const bool userDisc = (strstr(ev.message, "user") != nullptr);
                if (app.screen == Screen::Terminal || app.screen == Screen::Connecting || app.screen == Screen::HostKeyVerify) {
                    const bool canRetry = app.settings.autoReconnect && !userDisc && g_hasLastHost;
                    g_reconnectOffer = false;
                    if (canRetry) {
                        // WiFi recovery first, with simple backoff to avoid hammering.
                        uint32_t now = millis();
                        uint32_t backoff = 2000UL + (uint32_t)g_reconnectAttempts * 2000UL;
                        if (now - g_lastReconnectAttemptMs < backoff) {
                            g_reconnectOffer = true;
                            g_reconnectReason = ev.message;
                            termAppendLine(app, "", 8);
                            termAppendLine(app, "[Disconnected - retry later]", 3);
                            app.screen = Screen::MainMenu;
                            app.menuIndex = 0;
                            uiDrawMainMenu(app);
                            char recMsg[64];
snprintf(recMsg, sizeof(recMsg), "Reconnect in %lus", (unsigned long)(backoff / 1000));
uiToast(recMsg, COL_WARN);
                            g_lastReconnectAttemptMs = now;
                            g_reconnectAttempts++;
                            break;
                        }
                        g_lastReconnectAttemptMs = now;
                        g_reconnectAttempts = 0;

                        if (!wifiIsConnected()) {
                            termAppendLine(app, "", 8);
                            termAppendLine(app, "[Disconnected - WiFi lost, trying recovery...]", 3);
                            app.screen = Screen::Connecting;
                            uiDrawConnecting(app, "Recovering WiFi...");
                            if (wifiEnsureConnected(app, WIFI_CONNECT_TIMEOUT_MS)) {
                                app.activeHost = g_lastConnectedHost;
                                sshRequestConnect(app, app.activeHost);
                            } else {
                                app.screen = Screen::MainMenu;
                                app.menuIndex = 0;
                                uiDrawMainMenu(app);
                                uiToast("WiFi recovery failed", COL_WARN);
                            }
                        } else {
                            termAppendLine(app, "", 8);
                            termAppendLine(app, "[Disconnected - attempting reconnect...]", 3);
                            app.screen = Screen::Connecting;
                            uiDrawConnecting(app, "Reconnecting...");
                            app.activeHost = g_lastConnectedHost;
                            sshRequestConnect(app, app.activeHost);
                        }
                    } else {
                        app.screen = Screen::MainMenu;
                        app.menuIndex = 0;
                        uiDrawMainMenu(app);
                        if (!userDisc) uiToast(ev.message, COL_WARN);
                    }
                }
                break;
            }
            case SshEventType::Error:
                if (app.screen == Screen::Connecting || app.screen == Screen::Terminal || app.screen == Screen::HostKeyVerify) {
                    // If connect/auth failed, show error screen
                    if (app.screen != Screen::Terminal) {
                        showError("SSH error", ev.message, Screen::MainMenu);
                    } else {
                        termAppendLine(app, "", 8);
                        char buf[180];
                        snprintf(buf, sizeof(buf), "[error] %s", ev.message);
                        termAppendLine(app, buf, 1);
                    }
                }
                setStatus(ev.message);
                break;
            default:
                break;
        }
    }
}

static void sendKeyToSsh(const KeyEvent& ev) {
    if (ev.kind == KeyKind::Char) {
        uint8_t b = (uint8_t)ev.ch;
        sshSendBytes(app, &b, 1);
        return;
    }

    const uint8_t* seq = nullptr;
    size_t n = 0;
    static const uint8_t up[]    = {0x1B, '[', 'A'};
    static const uint8_t down[]  = {0x1B, '[', 'B'};
    static const uint8_t right[] = {0x1B, '[', 'C'};
    static const uint8_t left[]  = {0x1B, '[', 'D'};
    static const uint8_t del[]   = {0x1B, '[', '3', '~'};

    switch (ev.kind) {
        case KeyKind::Enter: { static const uint8_t cr[] = {'\r'}; seq = cr; n = 1; break; }
        case KeyKind::Backspace: { static const uint8_t bs[] = {0x7f}; seq = bs; n = 1; break; }
        case KeyKind::Tab: { static const uint8_t tb[] = {'\t'}; seq = tb; n = 1; break; }
        case KeyKind::Esc: { static const uint8_t es[] = {0x1B}; seq = es; n = 1; break; }
        case KeyKind::Up: seq = up; n = sizeof(up); break;
        case KeyKind::Down: seq = down; n = sizeof(down); break;
        case KeyKind::Right: seq = right; n = sizeof(right); break;
        case KeyKind::Left: seq = left; n = sizeof(left); break;
        case KeyKind::Del: seq = del; n = sizeof(del); break;
        default: break;
    }
    if (seq && n > 0) sshSendBytes(app, seq, n);
}

static void handleTerminalKey(const KeyEvent& ev) {
    // Local controls
    if ((ev.ctrl && ev.kind == KeyKind::Char && (ev.ch == 'x' || ev.ch == 'X')) || (ev.kind == KeyKind::Ctrl && (ev.ch == 24))) {
        setStatus("Disconnecting...");
        sshRequestDisconnect(app);
        return;
    }
    // Scrollback view controls (local)
    if (ev.fn && ev.kind == KeyKind::Up) { termScrollView(app, -1); termRender(app); return; }
    if (ev.fn && ev.kind == KeyKind::Down) { termScrollView(app, +1); termRender(app); return; }
    if (ev.fn && ev.kind == KeyKind::Char && (ev.ch == 'u' || ev.ch == 'U')) { termScrollView(app, -5); termRender(app); return; }
    if (ev.fn && ev.kind == KeyKind::Char && (ev.ch == 'n' || ev.ch == 'N')) { termScrollView(app, +5); termRender(app); return; }
    if (ev.fn && ev.kind == KeyKind::Char && (ev.ch == 'b' || ev.ch == 'B')) { termScrollToBottom(app); termRender(app); return; }

    // Don't send local-only unknowns
    sendKeyToSsh(ev);
}

static void handleErrorKey(const KeyEvent& ev) {
    (void)ev;
    app.screen = g_errReturn;
    switch (app.screen) {
        case Screen::MainMenu: uiDrawMainMenu(app); break;
        case Screen::HostList: uiDrawHostList(app); break;
        case Screen::HostEdit: uiDrawHostEdit(app, g_editDraft, g_editField, g_editIsNew); break;
        case Screen::WifiSetup: uiDrawWifiSetup(app, g_wifiField); break;
        case Screen::WifiScan: uiDrawWifiScan(app, g_scanResults, g_scanCount, g_scanSelected, g_scanScanning); break;
        case Screen::Settings: uiDrawSettings(app); break;
        default: app.screen = Screen::MainMenu; uiDrawMainMenu(app); break;
    }
}

static void handleConnectingKey(const KeyEvent& ev) {
    if (ev.kind == KeyKind::Esc) {
        sshRequestDisconnect(app);
        app.screen = Screen::MainMenu;
        uiDrawMainMenu(app);
    } else if (ev.kind == KeyKind::Char && (ev.ch == 'r' || ev.ch == 'R')) {
        // manual retry when stuck in connecting (only if not active session loop already)
        if (!sshIsActive(app) && g_hasLastHost) {
            connectHostProfile(g_lastConnectedHost, -1);
        } else {
            uiToast("Still connecting... (` to cancel)", COL_WARN);
        }
    }
}

void setup() {
    auto cfg = M5.config();
    M5Cardputer.begin(cfg, true);

    Serial.begin(115200);
    delay(200);
    Serial.println();
    Serial.println("=== Cardputer SSH boot ===");

    uiInit();
    uiDrawBoot("Loading config...");

    hostStoreLoadPin(app);
    hostStoreLoadSettings(app);
    hostStoreLoadWifi(app);
    hostStoreLoad(app); // loads hosts (decrypts only if unlocked)

    termInit(app);
    termSetFont(app, app.settings.termFontSize);

    uiDrawBoot("Starting WiFi...");
    wifiBegin(app);

    uiDrawBoot("Starting SSH engine...");
    sshClientInit();
    sshTaskStart(app);

    // Unlock prompt on boot if PIN is set (so saved passwords can be used)
    if (hostStoreHasPin()) {
        promptPinAndUnlock("Unlock device");
    } else {
        app.secretsUnlocked = true;
    }

    app.screen = Screen::MainMenu;
    app.menuIndex = 0;
    uiDrawMainMenu(app);
    setStatus("Ready");
}

void loop() {
    M5Cardputer.update();

    // Drain SSH events
    processSshEvents();

    // Periodic status redraw (header only; don't force full terminal repaint)
    uint32_t now = millis();
    if (app.screen == Screen::Terminal) {
        if (now - g_lastStatusDraw > 1000) {
            g_lastStatusDraw = now;
            drawTerminalHeader();
            // terminal redraw is dirty-driven; blink handled separately
        }
        static uint32_t lastBlink = 0;
        if (app.termFollowing && (now - lastBlink > 500)) {
            lastBlink = now;
            // only mark cursor row dirty to avoid full redraw
            int vis = app.termCursorRow - app.termViewTop;
            if (vis >= 0 && vis < app.termRows) { app.termRowDirty[vis] = true; app.termDirty = true; }
        }
        if (app.termDirty) termRender(app);
    }

    // P1 robustness: if WiFi drops while an SSH session is active, request disconnect.
    static uint32_t lastWifiDropCheck = 0;
    if ((now - lastWifiDropCheck) > 500) {
        lastWifiDropCheck = now;
        if ((app.screen == Screen::Terminal || app.screen == Screen::Connecting) && sshIsActive(app) && !wifiIsConnected()) {
            setStatus("WiFi lost; disconnecting...");
            if (app.screen == Screen::Terminal) {
                termAppendLine(app, "", 8);
                termAppendLine(app, "[wifi] connection lost", 3);
            }
            sshRequestDisconnect(app);
        }
    }

    // Handle key input
    KeyEvent ev;
    if (inputPoll(ev)) {
        switch (app.screen) {
            case Screen::MainMenu:   handleMainMenuKey(ev); break;
            case Screen::HostList:   handleHostListKey(ev); break;
            case Screen::HostEdit:   handleHostEditKey(ev); break;
            case Screen::WifiSetup:  handleWifiSetupKey(ev); break;
            case Screen::WifiScan:   handleWifiScanKey(ev); break;
            case Screen::Connecting: handleConnectingKey(ev); break;
            case Screen::Terminal:   handleTerminalKey(ev); break;
            case Screen::HostKeyVerify: handleHostKeyVerifyKey(ev); break;
            case Screen::Settings:   handleSettingsKey(ev); break;
            case Screen::Error:      handleErrorKey(ev); break;
            default: break;
        }
    }

    delay(10);
}


