#pragma once

#include "app_state.h"

void hostStoreLoad(AppState& app);
void hostStoreSave(const AppState& app);

void hostStoreLoadSettings(AppState& app);
void hostStoreSaveSettings(const AppState& app);

void hostStoreLoadWifi(AppState& app);
void hostStoreSaveWifi(const AppState& app);

void hostStoreLoadPin(AppState& app); // loads pin hash/salt into internal state
bool hostStoreHasPin();
bool hostStoreVerifyPin(const String& pin);
bool hostStoreSetPin(const String& pin); // empty = clear
bool hostStoreUnlockWithPin(AppState& app, const String& pin); // verify + derive session key
void hostStoreLock(AppState& app);
void hostStoreForgetPasswords(AppState& app);

// Encryption helpers for secret fields (passwords).
// Format: "enc2:" + hex(nonce||ciphertext||tag) using AES-256-GCM with key derived from PIN (PBKDF2-HMAC-SHA256).
// Legacy "enc:" XOR format is still decrypted for migration. No PIN => plaintext (explicit tradeoff).
String hostStoreEncryptSecret(const AppState& app, const String& plain);
String hostStoreDecryptSecret(const AppState& app, const String& enc);
