#pragma once

#include "app_state.h"

void sshClientInit();
void sshTaskStart(AppState& app);
void sshRequestConnect(AppState& app, const HostProfile& host);
void sshRequestDisconnect(AppState& app);
void sshSendBytes(AppState& app, const uint8_t* data, size_t len);
bool sshIsActive(const AppState& app);

// Host-key verification responses (UI -> SSH task)
void sshRespondHostKey(AppState& app, bool accept);

// Passphrase response (UI -> SSH task)
void sshRespondPassphrase(AppState& app, const String& passphrase);
