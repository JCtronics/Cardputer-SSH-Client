#pragma once

#include <Arduino.h>

// ---- Identity ----
static constexpr const char* APP_NAME = "Cardputer SSH";
static constexpr const char* APP_VERSION = "0.2.0";

// ---- Display (Cardputer 1.14" ST7789V2 240x135) ----
static constexpr int SCREEN_W = 240;
static constexpr int SCREEN_H = 135;
static constexpr int STATUS_BAR_H = 14;
static constexpr int TERM_Y0 = STATUS_BAR_H;

// ---- Limits / memory (no PSRAM on Stamp-S3A) ----
static constexpr size_t MAX_HOSTS = 8;
static constexpr size_t MAX_WIFI_NETWORKS = 6;
static constexpr size_t MAX_LABEL_LEN = 24;
static constexpr size_t MAX_HOST_LEN = 64;
static constexpr size_t MAX_USER_LEN = 32;
static constexpr size_t MAX_PASS_LEN = 64;
static constexpr size_t MAX_KEY_PATH_LEN = 64;
static constexpr size_t MAX_FINGERPRINT_LEN = 96;
static constexpr uint16_t SSH_DEFAULT_PORT = 22;
static constexpr uint32_t SSH_CONNECT_TIMEOUT_SEC = 15;
static constexpr uint32_t WIFI_CONNECT_TIMEOUT_MS = 15000;
static constexpr size_t SSH_READ_CHUNK = 512;
static constexpr size_t SSH_TASK_STACK = 20480; // bytes
static constexpr UBaseType_t SSH_TASK_PRIO = 1;
static constexpr UBaseType_t SSH_TASK_CORE = 1;

// ---- Terminal ----
static constexpr int TERM_MAX_COLS = 53; // font size 1 gives 40 cols; size 2 gives 20; keep buffer generous
static constexpr int TERM_MAX_ROWS = 16;
static constexpr int TERM_SCROLLBACK = 60; // extra lines (memory-bound)
static constexpr uint8_t TERM_DEFAULT_FONT = 1; // 1=40x15, 2=20x7

// ---- NVS keys ----
static constexpr const char* NVS_NS = "sshcfg";
static constexpr const char* NVS_WIFI_LIST = "wifi_json"; // JSON array
static constexpr const char* NVS_WIFI_SSID = "wifi_ssid"; // legacy
static constexpr const char* NVS_WIFI_PASS = "wifi_pass"; // legacy
static constexpr const char* NVS_HOSTS = "hosts_json"; // JSON array
static constexpr const char* NVS_LAST_HOST = "last_host";
static constexpr const char* NVS_SETTINGS = "settings";  // JSON object
static constexpr const char* NVS_PIN_HASH = "pin_hash";
static constexpr const char* NVS_PIN_SALT = "pin_salt";
static constexpr const char* NVS_SECRETS_ENC = "sec_enc"; // "1" if encrypted

// ---- UI colors (RGB565) ----
static constexpr uint16_t COL_BG = 0x0000;      // black
static constexpr uint16_t COL_FG = 0xC618;      // light gray
static constexpr uint16_t COL_WHITE = 0xFFFF;
static constexpr uint16_t COL_DIM = 0x7BEF;     // gray
static constexpr uint16_t COL_ACCENT = 0x07E0;  // green
static constexpr uint16_t COL_WARN = 0xFD20;    // orange
static constexpr uint16_t COL_ERR = 0xF800;     // red
static constexpr uint16_t COL_SEL_BG = 0x001F;  // blue
static constexpr uint16_t COL_BAR_BG = 0x18E3;  // dark gray
static constexpr uint16_t COL_CYAN = 0x07FF;
static constexpr uint16_t COL_YELLOW = 0xFFE0;
static constexpr uint16_t COL_MAGENTA = 0xF81F;
