#pragma once

#include "app_state.h"

void uiInit();
void uiSetStatus(const AppState& app); // redraw status bar only
void uiDrawBoot(const char* msg);
void uiDrawMainMenu(AppState& app);
void uiDrawHostList(AppState& app);
void uiDrawWifiSetup(AppState& app, int field);
struct WifiScanResult; // fwd
void uiDrawWifiScan(AppState& app, const WifiScanResult* results, int count, int selected, bool scanning);
void uiDrawHostEdit(AppState& app, HostProfile& draft, int field, bool newHost);
void uiDrawConnecting(const AppState& app, const char* phase);
void uiDrawTerminal(AppState& app);
void uiDrawHostKeyVerify(const AppState& app);
void uiDrawPinPrompt(const char* title, const String& masked, const char* hint);
void uiDrawSettings(AppState& app);
void uiDrawError(const char* title, const char* msg);
void uiToast(const char* msg, uint16_t color = COL_FG);
