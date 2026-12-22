#pragma once

#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include "app_config.h"

enum class Screen {
    Boot,
    MainMenu,
    HostList,
    HostEdit,
    WifiSetup,
    WifiScan,
    Connecting,
    Terminal,
    HostKeyVerify,
    PinPrompt,
    Settings,
    Error
};

enum class AuthMode : uint8_t {
    Password = 0,
    Key      = 1,
    KeyOrPassword = 2
};

struct HostProfile {
    char label[MAX_LABEL_LEN + 1] = {0};
    char host[MAX_HOST_LEN + 1] = {0};
    uint16_t port = SSH_DEFAULT_PORT;
    char username[MAX_USER_LEN + 1] = {0};
    char password[MAX_PASS_LEN + 1] = {0}; // may be empty / locked
    bool savePassword = false;
    AuthMode authMode = AuthMode::Password;
    char keyPath[MAX_KEY_PATH_LEN + 1] = {0}; // SD path, e.g. /keys/id_ed25519
    char lastFingerprint[MAX_FINGERPRINT_LEN + 1] = {0}; // SHA256 hex (display)
    uint32_t lastUsed = 0; // epoch-ish / millis marker persisted as counter
};

struct WifiProfile {
    char ssid[33] = {0};
    char pass[65] = {0};
    bool enabled = true;
    int lastRssi = -999;
};

struct AppSettings {
    uint8_t termFontSize = TERM_DEFAULT_FONT; // 1 or 2
    bool showBattery = true;
    bool keepaliveEnabled = true;
    uint16_t keepaliveSec = 15;
    bool requirePinForSecrets = false;
    uint8_t pinLength = 0; // 0 means no PIN set
    bool autoReconnect = true;
};

enum class SshEventType : uint8_t {
    None = 0,
    Status,      // message
    Connected,
    AuthOk,
    ShellReady,
    Data,        // payload bytes in data/len
    Disconnected,
    Error,
    HostKeyNew,      // needs user decision
    HostKeyChanged,  // needs user decision
    NeedPassphrase   // key passphrase prompt
};

struct SshEvent {
    SshEventType type = SshEventType::None;
    char message[160] = {0};
    char data[SSH_READ_CHUNK] = {0};
    size_t len = 0;
};

struct SshCommand {
    enum class Type : uint8_t { Connect, SendBytes, Disconnect, Shutdown, HostKeyAccept, HostKeyReject, PassphraseReply, Resize } type;
    uint8_t bytes[128] = {0};
    size_t len = 0;
    int termCols = 0;
    int termRows = 0;
};

// Terminal cell (char + color). Kept small.
struct TermCell {
    char ch = ' ';
    uint8_t fg = 7; // ANSI color index 0-15
    uint8_t bg = 0; // ANSI color index 0-15
};

struct TermLine {
    TermCell cells[TERM_MAX_COLS];
};

// Shared runtime state.
struct AppState {
    Screen screen = Screen::Boot;
    Screen prevScreen = Screen::MainMenu;

    HostProfile hosts[MAX_HOSTS];
    size_t hostCount = 0;
    int selectedHost = -1;
    int menuIndex = 0;

    WifiProfile wifiNetworks[MAX_WIFI_NETWORKS];
    size_t wifiCount = 0;
    int activeWifiIndex = -1;

    AppSettings settings;

    // Active connection info (copied when connecting)
    HostProfile activeHost;
    volatile bool sshConnected = false;
    volatile bool sshWantsConnect = false;
    volatile bool sshConnecting = false;
    char statusLine[64] = "Booting...";
    char connectPhase[96] = "";

    // Host key verification (SSH task -> UI)
    volatile bool hostKeyDecisionPending = false;
    volatile bool hostKeyAccepted = false;
    char pendingHostKeyFingerprint[128] = {0};
    char pendingHostKeyHost[96] = {0};
    bool pendingHostKeyIsChanged = false;

    // Passphrase prompt
    volatile bool passphrasePending = false;
    char passphrasePrompt[96] = {0};
    char passphraseValue[128] = {0};
    volatile bool passphraseProvided = false;

    // WiFi runtime
    char wifiSsid[33] = {0}; // active/selected
    char wifiPass[65] = {0};
    bool wifiConnected = false;

    // Security / PIN
    bool secretsUnlocked = false; // true if no PIN set or PIN entered this boot
    char pinSessionKey[33] = {0};  // derived key material (hex) for encrypt/decrypt

    // Terminal buffer (scrollback + visible)
    TermLine termLines[TERM_SCROLLBACK + TERM_MAX_ROWS];
    int termTotalLines = TERM_MAX_ROWS; // number of valid lines from top
    int termViewTop = 0;                // first visible line index
    int termCursorRow = 0;              // cursor in active buffer row (absolute)
    int termCursorCol = 0;
    int termCols = 40;
    int termRows = 15;
    uint8_t termFontSize = TERM_DEFAULT_FONT;
    uint8_t termCurFg = 7;
    uint8_t termCurBg = 0;
    bool termDirty = true;
    bool termFullRedraw = true;
    bool termRowDirty[TERM_MAX_ROWS] = {true,true,true,true,true,true,true,true,true,true,true,true,true,true,true,true};
    bool termShowScrollHint = false;
    bool termFollowing = true; // auto-scroll to bottom when new data arrives
    int termPrevCursorRow = -1;
    int termPrevCursorCol = -1;
    uint32_t termLastRenderMs = 0;

    // ANSI parser state
    bool ansiEsc = false;
    bool ansiCsi = false;
    bool ansiOsc = false;
    char ansiBuf[32] = {0};
    size_t ansiLen = 0;
    bool termCursorSaved = false;
    int termSavedRow = 0;
    int termSavedCol = 0;
    // SGR attributes
    bool sgrBold = false;
    bool sgrDim = false;
    bool sgrInverse = false;
    bool termCursorVisible = true;
    // Scroll region (active-screen relative, 0-based, inclusive)
    int termScrollTop = 0;
    int termScrollBottom = -1; // -1 = use termRows-1
    bool termAutowrap = true;
    bool termWrapPending = false;

    // Connection stats
    uint32_t connectStartMs = 0;
    uint32_t lastRxMs = 0;
    uint32_t lastTxMs = 0;
    uint32_t rxBytes = 0;
    uint32_t txBytes = 0;

    // Queues
    QueueHandle_t sshEventQ = nullptr;   // SshEvent (SSH task -> UI)
    QueueHandle_t sshCmdQ = nullptr;     // SshCommand (UI -> SSH task)
    SemaphoreHandle_t lock = nullptr;
};
