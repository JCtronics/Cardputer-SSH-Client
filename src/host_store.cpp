#include "host_store.h"

#include <Preferences.h>
#include <ArduinoJson.h>
#include <mbedtls/md.h>
#include <mbedtls/sha256.h>
#include <mbedtls/pkcs5.h>
#include <mbedtls/gcm.h>
#include <esp_random.h>
#include <memory>

static String g_pinHashHex;
static String g_pinSaltHex;
static bool g_pinLoaded = false;

static void copyStr(char* dst, size_t dstSize, const char* src) {
    if (!dst || dstSize == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    strncpy(dst, src, dstSize - 1);
    dst[dstSize - 1] = '\0';
}

static String bytesToHex(const uint8_t* bytes, size_t len) {
    static const char* hex = "0123456789abcdef";
    String out;
    out.reserve(len * 2);
    for (size_t i = 0; i < len; ++i) {
        out += hex[(bytes[i] >> 4) & 0xF];
        out += hex[bytes[i] & 0xF];
    }
    return out;
}

static bool hexToBytes(const String& hex, uint8_t* out, size_t outLen) {
    if ((size_t)hex.length() != (outLen * 2)) return false;
    auto val = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
        if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
        return -1;
    };
    for (size_t i = 0; i < outLen; ++i) {
        int hi = val(hex[i * 2]);
        int lo = val(hex[i * 2 + 1]);
        if (hi < 0 || lo < 0) return false;
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    return true;
}

static String sha256Hex(const String& input) {
    uint8_t hash[32];
    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
    mbedtls_sha256_starts(&ctx, 0);
    mbedtls_sha256_update(&ctx, (const unsigned char*)input.c_str(), input.length());
    mbedtls_sha256_finish(&ctx, hash);
    mbedtls_sha256_free(&ctx);
    return bytesToHex(hash, sizeof(hash));
}

static String randomHex(size_t bytes) {
    String out;
    out.reserve(bytes * 2);
    for (size_t i = 0; i < bytes; ++i) {
        uint8_t b = (uint8_t)(esp_random() & 0xFF);
        static const char* hex = "0123456789abcdef";
        out += hex[(b >> 4) & 0xF];
        out += hex[b & 0xF];
    }
    return out;
}

static String hashPin(const String& pin, const String& salt) {
    // PIN gate hash (separate from encryption key derivation)
    return sha256Hex(salt + ":" + pin);
}

// --- Secret encryption ---
// enc2: AES-256-GCM, key derived from PIN via PBKDF2-HMAC-SHA256 (device-local salt).
// Format: enc2:<hex 12-byte nonce><hex ciphertext><hex 16-byte tag>
// Legacy enc: XOR stream (migrated on save when unlocked). Plaintext stored only when no PIN.

static bool deriveSecretKey(const AppState& app, uint8_t out[32]) {
    if (!app.secretsUnlocked || app.pinSessionKey[0] == '\0') return false;
    return hexToBytes(String(app.pinSessionKey), out, 32);
}

static bool deriveKeyFromPin(const String& pin, const String& saltHex, uint8_t outKey[32]) {
    // Use salt bytes from stored salt hex; fall back to hashing the salt string.
    uint8_t salt[16];
    size_t saltLen = 16;
    if (saltHex.length() == 32 && hexToBytes(saltHex, salt, 16)) {
        saltLen = 16;
    } else {
        // legacy/odd case: hash the salt string into bytes
        mbedtls_sha256((const unsigned char*)saltHex.c_str(), saltHex.length(), salt, 0);
        saltLen = 16;
    }
    // 6000 iterations: small but materially better than single hash; keeps unlock responsive on ESP32-S3.
    const unsigned int iters = 6000;
    const mbedtls_md_info_t* md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (!md) return false;
    mbedtls_md_context_t ctx;
    mbedtls_md_init(&ctx);
    int rc = mbedtls_md_setup(&ctx, md, 1);
    if (rc != 0) { mbedtls_md_free(&ctx); return false; }
    rc = mbedtls_pkcs5_pbkdf2_hmac(&ctx,
        (const unsigned char*)pin.c_str(), pin.length(),
        salt, saltLen,
        iters,
        32, outKey);
    mbedtls_md_free(&ctx);
    return rc == 0;
}

static String decryptLegacyXor(const AppState& app, const String& enc) {
    uint8_t key[32];
    if (!deriveSecretKey(app, key)) return String("");
    String hex = enc.substring(4);
    size_t n = hex.length() / 2;
    String plain;
    plain.reserve(n);
    uint8_t counter[4] = {0,0,0,0};
    size_t offset = 0;
    while (offset < n) {
        uint8_t blockIn[36];
        memcpy(blockIn, counter, 4);
        memcpy(blockIn + 4, key, 32);
        uint8_t stream[32];
        mbedtls_sha256(blockIn, sizeof(blockIn), stream, 0);
        size_t chunk = n - offset;
        if (chunk > 32) chunk = 32;
        uint8_t cipher[32];
        if (!hexToBytes(hex.substring(offset * 2, (offset + chunk) * 2), cipher, chunk)) return String("");
        for (size_t i = 0; i < chunk; ++i) plain += (char)(cipher[i] ^ stream[i]);
        offset += chunk;
        counter[0]++;
        if (counter[0] == 0) counter[1]++;
    }
    return plain;
}

String hostStoreEncryptSecret(const AppState& app, const String& plain) {
    if (plain.isEmpty()) return String("");
    uint8_t key[32];
    if (!deriveSecretKey(app, key)) {
        // No PIN/unlocked key: store plaintext (explicit tradeoff)
        return plain;
    }

    const size_t n = plain.length();
    uint8_t nonce[12];
    for (size_t i = 0; i < sizeof(nonce); ++i) nonce[i] = (uint8_t)(esp_random() & 0xFF);

    // Ciphertext + tag
    std::unique_ptr<uint8_t[]> cipher(new (std::nothrow) uint8_t[n]);
    uint8_t tag[16];
    if (!cipher) return String("");

    mbedtls_gcm_context gcm;
    mbedtls_gcm_init(&gcm);
    int rc = mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, key, 256);
    if (rc != 0) { mbedtls_gcm_free(&gcm); return String(""); }
    rc = mbedtls_gcm_crypt_and_tag(&gcm, MBEDTLS_GCM_ENCRYPT,
        n, nonce, sizeof(nonce), nullptr, 0,
        (const unsigned char*)plain.c_str(), cipher.get(),
        sizeof(tag), tag);
    mbedtls_gcm_free(&gcm);
    if (rc != 0) return String("");

    String enc = "enc2:";
    enc += bytesToHex(nonce, sizeof(nonce));
    enc += bytesToHex(cipher.get(), n);
    enc += bytesToHex(tag, sizeof(tag));
    return enc;
}

String hostStoreDecryptSecret(const AppState& app, const String& enc) {
    if (enc.isEmpty()) return String("");
    if (!enc.startsWith("enc2:") && !enc.startsWith("enc:")) {
        return enc; // legacy plaintext
    }
    uint8_t key[32];
    if (!deriveSecretKey(app, key)) {
        return String(""); // locked
    }
    if (enc.startsWith("enc:")) {
        return decryptLegacyXor(app, enc);
    }

    String hex = enc.substring(5); // after enc2:
    // nonce(12) + tag(16) = 28 bytes => 56 hex chars overhead
    if (hex.length() < 56) return String("");
    size_t cipherHexLen = (size_t)hex.length() - 56;
    if ((cipherHexLen % 2) != 0) return String("");
    size_t n = cipherHexLen / 2;

    uint8_t nonce[12];
    uint8_t tag[16];
    if (!hexToBytes(hex.substring(0, 24), nonce, sizeof(nonce))) return String("");
    if (!hexToBytes(hex.substring(24 + cipherHexLen, 24 + cipherHexLen + 32), tag, sizeof(tag))) return String("");

    std::unique_ptr<uint8_t[]> cipher(new (std::nothrow) uint8_t[n ? n : 1]);
    std::unique_ptr<uint8_t[]> plain(new (std::nothrow) uint8_t[n ? n : 1]);
    if (!cipher || !plain) return String("");
    if (n > 0 && !hexToBytes(hex.substring(24, 24 + cipherHexLen), cipher.get(), n)) return String("");

    mbedtls_gcm_context gcm;
    mbedtls_gcm_init(&gcm);
    int rc = mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, key, 256);
    if (rc != 0) { mbedtls_gcm_free(&gcm); return String(""); }
    rc = mbedtls_gcm_auth_decrypt(&gcm, n,
        nonce, sizeof(nonce), nullptr, 0,
        tag, sizeof(tag), cipher.get(), plain.get());
    mbedtls_gcm_free(&gcm);
    if (rc != 0) return String("");

    String out;
    out.reserve(n);
    for (size_t i = 0; i < n; ++i) out += (char)plain.get()[i];
    return out;
}

static void ensurePinLoaded() {
    if (g_pinLoaded) return;
    Preferences prefs;
    if (prefs.begin(NVS_NS, true)) {
        g_pinHashHex = prefs.getString(NVS_PIN_HASH, "");
        g_pinSaltHex = prefs.getString(NVS_PIN_SALT, "");
        prefs.end();
    }
    g_pinLoaded = true;
}

void hostStoreLoadPin(AppState& app) {
    ensurePinLoaded();
    app.settings.requirePinForSecrets = (g_pinHashHex.length() > 0);
    app.secretsUnlocked = !app.settings.requirePinForSecrets; // unlocked if no PIN
    app.pinSessionKey[0] = '\0';
}

bool hostStoreHasPin() {
    ensurePinLoaded();
    return g_pinHashHex.length() > 0;
}

bool hostStoreVerifyPin(const String& pin) {
    ensurePinLoaded();
    if (g_pinHashHex.isEmpty()) return true;
    return hashPin(pin, g_pinSaltHex) == g_pinHashHex;
}

bool hostStoreUnlockWithPin(AppState& app, const String& pin) {
    ensurePinLoaded();
    if (g_pinHashHex.isEmpty()) {
        app.secretsUnlocked = true;
        app.pinSessionKey[0] = '\0';
        return true;
    }
    if (!hostStoreVerifyPin(pin)) return false;
    uint8_t key[32];
    if (!deriveKeyFromPin(pin, g_pinSaltHex, key)) return false;
    String k = bytesToHex(key, sizeof(key));
    strncpy(app.pinSessionKey, k.c_str(), sizeof(app.pinSessionKey) - 1);
    app.pinSessionKey[sizeof(app.pinSessionKey) - 1] = '\0';
    app.secretsUnlocked = true;
    return true;
}

void hostStoreLock(AppState& app) {
    app.pinSessionKey[0] = '\0';
    app.secretsUnlocked = !hostStoreHasPin();
}

bool hostStoreSetPin(const String& pin) {
    Preferences prefs;
    if (!prefs.begin(NVS_NS, false)) return false;
    if (pin.isEmpty()) {
        prefs.remove(NVS_PIN_HASH);
        prefs.remove(NVS_PIN_SALT);
        g_pinHashHex = "";
        g_pinSaltHex = "";
    } else {
        g_pinSaltHex = randomHex(16);
        g_pinHashHex = hashPin(pin, g_pinSaltHex);
        prefs.putString(NVS_PIN_HASH, g_pinHashHex);
        prefs.putString(NVS_PIN_SALT, g_pinSaltHex);
    }
    prefs.end();
    g_pinLoaded = true;
    return true;
}

void hostStoreLoad(AppState& app) {
    Preferences prefs;
    app.hostCount = 0;
    app.selectedHost = -1;
    for (size_t i = 0; i < MAX_HOSTS; ++i) app.hosts[i] = HostProfile{};

    if (!prefs.begin(NVS_NS, true)) return;

    String raw = prefs.getString(NVS_HOSTS, "");
    app.selectedHost = prefs.getInt(NVS_LAST_HOST, -1);
    prefs.end();

    if (raw.isEmpty()) return;

    JsonDocument doc;
    DeserializationError err = deserializeJson(doc, raw);
    if (err) {
        Serial.printf("[host_store] JSON parse error: %s\n", err.c_str());
        return;
    }
    JsonArray arr = doc.as<JsonArray>();
    for (JsonObject o : arr) {
        if (app.hostCount >= MAX_HOSTS) break;
        HostProfile& h = app.hosts[app.hostCount++];
        copyStr(h.label, sizeof(h.label), o["label"] | "");
        copyStr(h.host, sizeof(h.host), o["host"] | "");
        h.port = (uint16_t)(o["port"] | SSH_DEFAULT_PORT);
        copyStr(h.username, sizeof(h.username), o["user"] | "");
        h.savePassword = o["savePass"] | false;
        h.authMode = (AuthMode)(o["authMode"] | (int)AuthMode::Password);
        copyStr(h.keyPath, sizeof(h.keyPath), o["keyPath"] | "");
        copyStr(h.lastFingerprint, sizeof(h.lastFingerprint), o["fp"] | "");
        h.lastUsed = (uint32_t)(o["lastUsed"] | 0);

        const char* storedPass = o["pass"] | "";
        // Preserve the raw stored secret in memory only when unlocked; when locked and
        // encrypted we keep password empty but remember it was saved so we don't wipe it.
        if (storedPass[0] != '\0') {
            String stored = String(storedPass);
            if (stored.startsWith("enc2:") || stored.startsWith("enc:")) {
                if (app.secretsUnlocked) {
                    String dec = hostStoreDecryptSecret(app, stored);
                    copyStr(h.password, sizeof(h.password), dec.c_str());
                } else {
                    // Locked: do not expose; keep empty. savePassword remains true.
                    h.password[0] = '\0';
                }
            } else {
                // Legacy plaintext
                copyStr(h.password, sizeof(h.password), stored.c_str());
            }
        } else {
            h.password[0] = '\0';
        }
        if (!h.savePassword) h.password[0] = '\0';
        if (h.label[0] == '\0') {
            snprintf(h.label, sizeof(h.label), "%s@%s", h.username, h.host);
        }
    }

    if (app.selectedHost < 0 || app.selectedHost >= (int)app.hostCount) {
        app.selectedHost = app.hostCount > 0 ? 0 : -1;
    }
}

void hostStoreSave(const AppState& app) {
    // IMPORTANT: if locked, do not overwrite encrypted passwords with empty values.
    // Load existing JSON so we can preserve encrypted secrets when needed.
    String existingRaw;
    {
        Preferences prefs;
        if (prefs.begin(NVS_NS, true)) {
            existingRaw = prefs.getString(NVS_HOSTS, "");
            prefs.end();
        }
    }
    JsonDocument existingDoc;
    JsonArray existingArr;
    if (!existingRaw.isEmpty() && !deserializeJson(existingDoc, existingRaw)) {
        existingArr = existingDoc.as<JsonArray>();
    }

    auto findExistingPass = [&](const HostProfile& h) -> const char* {
        if (existingArr.isNull()) return "";
        // Prefer exact identity match (host+port+user). Fall back to label.
        for (JsonObject eo : existingArr) {
            const char* host = eo["host"] | "";
            const char* user = eo["user"] | "";
            uint16_t port = (uint16_t)(eo["port"] | SSH_DEFAULT_PORT);
            if (strcmp(host, h.host) == 0 && strcmp(user, h.username) == 0 && port == h.port) {
                return eo["pass"] | "";
            }
        }
        for (JsonObject eo : existingArr) {
            const char* label = eo["label"] | "";
            if (label[0] && strcmp(label, h.label) == 0) return eo["pass"] | "";
        }
        return "";
    };

    JsonDocument doc;
    JsonArray arr = doc.to<JsonArray>();
    for (size_t i = 0; i < app.hostCount; ++i) {
        const HostProfile& h = app.hosts[i];
        JsonObject o = arr.add<JsonObject>();
        o["label"] = h.label;
        o["host"] = h.host;
        o["port"] = h.port;
        o["user"] = h.username;
        o["savePass"] = h.savePassword;
        if (h.savePassword && h.password[0] != '\0') {
            o["pass"] = hostStoreEncryptSecret(app, String(h.password));
        } else if (h.savePassword && h.password[0] == '\0') {
            // Possibly locked and we couldn't decrypt. Preserve existing stored value if any.
            o["pass"] = findExistingPass(h);
        } else {
            o["pass"] = "";
        }
        o["authMode"] = (int)h.authMode;
        o["keyPath"] = h.keyPath;
        o["fp"] = h.lastFingerprint;
        o["lastUsed"] = h.lastUsed;
    }

    String out;
    serializeJson(doc, out);

    Preferences prefs;
    if (!prefs.begin(NVS_NS, false)) return;
    prefs.putString(NVS_HOSTS, out);
    prefs.putInt(NVS_LAST_HOST, app.selectedHost);
    prefs.end();
    Serial.printf("[host_store] saved %u hosts (%u bytes)\n", (unsigned)app.hostCount, (unsigned)out.length());
}

void hostStoreLoadSettings(AppState& app) {
    Preferences prefs;
    app.settings = AppSettings{};
    if (!prefs.begin(NVS_NS, true)) return;
    String raw = prefs.getString(NVS_SETTINGS, "");
    prefs.end();
    if (raw.isEmpty()) return;
    JsonDocument doc;
    if (deserializeJson(doc, raw)) return;
    app.settings.termFontSize = (uint8_t)(doc["termFont"] | TERM_DEFAULT_FONT);
    if (app.settings.termFontSize < 1 || app.settings.termFontSize > 2) app.settings.termFontSize = TERM_DEFAULT_FONT;
    app.settings.showBattery = doc["showBatt"] | true;
    app.settings.keepaliveEnabled = doc["keepalive"] | true;
    app.settings.keepaliveSec = (uint16_t)(doc["kaSec"] | 15);
    app.settings.autoReconnect = doc["autoReconnect"] | true;
}

void hostStoreSaveSettings(const AppState& app) {
    JsonDocument doc;
    doc["termFont"] = app.settings.termFontSize;
    doc["showBatt"] = app.settings.showBattery;
    doc["keepalive"] = app.settings.keepaliveEnabled;
    doc["kaSec"] = app.settings.keepaliveSec;
    doc["autoReconnect"] = app.settings.autoReconnect;
    String out;
    serializeJson(doc, out);
    Preferences prefs;
    if (!prefs.begin(NVS_NS, false)) return;
    prefs.putString(NVS_SETTINGS, out);
    prefs.end();
}

void hostStoreLoadWifi(AppState& app) {
    app.wifiCount = 0;
    for (size_t i = 0; i < MAX_WIFI_NETWORKS; ++i) app.wifiNetworks[i] = WifiProfile{};

    Preferences prefs;
    if (!prefs.begin(NVS_NS, true)) return;
    String raw = prefs.getString(NVS_WIFI_LIST, "");
    // legacy single fields
    String legacySsid = prefs.getString(NVS_WIFI_SSID, "");
    String legacyPass = prefs.getString(NVS_WIFI_PASS, "");
    prefs.end();

    if (!raw.isEmpty()) {
        JsonDocument doc;
        if (!deserializeJson(doc, raw)) {
            JsonArray arr = doc.as<JsonArray>();
            for (JsonObject o : arr) {
                if (app.wifiCount >= MAX_WIFI_NETWORKS) break;
                WifiProfile& w = app.wifiNetworks[app.wifiCount++];
                copyStr(w.ssid, sizeof(w.ssid), o["ssid"] | "");
                const char* storedPass = o["pass"] | "";
                String sp = String(storedPass);
                if (sp.startsWith("enc2:") || sp.startsWith("enc:")) {
                    if (app.secretsUnlocked) {
                        String dec = hostStoreDecryptSecret(app, sp);
                        copyStr(w.pass, sizeof(w.pass), dec.c_str());
                    } else {
                        w.pass[0] = '\0'; // locked; keep enabled but password unavailable
                    }
                } else {
                    copyStr(w.pass, sizeof(w.pass), storedPass);
                }
                w.enabled = o["en"] | true;
            }
        }
    }

    // Migrate legacy single network if needed
    if (app.wifiCount == 0 && legacySsid.length() > 0) {
        WifiProfile& w = app.wifiNetworks[app.wifiCount++];
        copyStr(w.ssid, sizeof(w.ssid), legacySsid.c_str());
        copyStr(w.pass, sizeof(w.pass), legacyPass.c_str());
        w.enabled = true;
    }

    // Pick active: first enabled
    app.activeWifiIndex = -1;
    for (size_t i = 0; i < app.wifiCount; ++i) {
        if (app.wifiNetworks[i].enabled && app.wifiNetworks[i].ssid[0] != '\0') {
            app.activeWifiIndex = (int)i;
            break;
        }
    }
    if (app.activeWifiIndex >= 0) {
        copyStr(app.wifiSsid, sizeof(app.wifiSsid), app.wifiNetworks[app.activeWifiIndex].ssid);
        copyStr(app.wifiPass, sizeof(app.wifiPass), app.wifiNetworks[app.activeWifiIndex].pass);
    } else {
        app.wifiSsid[0] = '\0';
        app.wifiPass[0] = '\0';
    }
}

void hostStoreSaveWifi(const AppState& app) {
    // Preserve existing encrypted wifi passwords when locked.
    String existingRaw;
    {
        Preferences prefs;
        if (prefs.begin(NVS_NS, true)) { existingRaw = prefs.getString(NVS_WIFI_LIST, ""); prefs.end(); }
    }
    JsonDocument existingDoc;
    JsonArray existingArr;
    if (!existingRaw.isEmpty() && !deserializeJson(existingDoc, existingRaw)) existingArr = existingDoc.as<JsonArray>();

    JsonDocument doc;
    JsonArray arr = doc.to<JsonArray>();
    for (size_t i = 0; i < app.wifiCount; ++i) {
        const WifiProfile& w = app.wifiNetworks[i];
        if (w.ssid[0] == '\0') continue;
        JsonObject o = arr.add<JsonObject>();
        o["ssid"] = w.ssid;
        if (w.pass[0] != '\0') {
            o["pass"] = hostStoreEncryptSecret(app, String(w.pass));
        } else {
            // If locked, preserve previous stored pass for same SSID
            const char* preserved = "";
            if (!existingArr.isNull()) {
                for (JsonObject eo : existingArr) {
                    const char* ssid = eo["ssid"] | "";
                    if (strcmp(ssid, w.ssid) == 0) { preserved = eo["pass"] | ""; break; }
                }
            }
            o["pass"] = preserved;
        }
        o["en"] = w.enabled;
    }
    String out;
    serializeJson(doc, out);
    Preferences prefs;
    if (!prefs.begin(NVS_NS, false)) return;
    prefs.putString(NVS_WIFI_LIST, out);
    // keep legacy keys updated for back-compat.
    // Avoid leaking plaintext into legacy key when PIN protection is enabled.
    if (app.activeWifiIndex >= 0 && app.activeWifiIndex < (int)app.wifiCount) {
        prefs.putString(NVS_WIFI_SSID, app.wifiNetworks[app.activeWifiIndex].ssid);
        if (hostStoreHasPin()) prefs.putString(NVS_WIFI_PASS, "");
        else prefs.putString(NVS_WIFI_PASS, app.wifiNetworks[app.activeWifiIndex].pass);
    } else {
        prefs.putString(NVS_WIFI_SSID, "");
        prefs.putString(NVS_WIFI_PASS, "");
    }
    prefs.end();
}

void hostStoreForgetPasswords(AppState& app) {
    for (size_t i = 0; i < app.hostCount; ++i) {
        app.hosts[i].password[0] = '\0';
        app.hosts[i].savePassword = false;
    }
    hostStoreSave(app);
}
