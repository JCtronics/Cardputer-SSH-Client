#include "ssh_session.h"

#include <WiFi.h>
#include "libssh_esp32.h"
#include <libssh/libssh.h>
#include <mbedtls/sha256.h>

static volatile bool g_sessionActive = false;

static void postEvent(AppState& app, SshEventType type, const char* msg = nullptr, const char* data = nullptr, size_t len = 0) {
    if (!app.sshEventQ) return;
    SshEvent ev;
    ev.type = type;
    if (msg) {
        strncpy(ev.message, msg, sizeof(ev.message) - 1);
        ev.message[sizeof(ev.message) - 1] = '\0';
    }
    if (data && len > 0) {
        if (len > sizeof(ev.data)) len = sizeof(ev.data);
        memcpy(ev.data, data, len);
        ev.len = len;
    }
    xQueueSend(app.sshEventQ, &ev, pdMS_TO_TICKS(50));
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

static String sha256FingerprintHex(const unsigned char* hash, size_t hlen) {
    // libssh already gives SHA256 hash bytes; just hex-encode.
    // Return grouped hex for readability.
    String hex = bytesToHex((const uint8_t*)hash, hlen);
    String out;
    out.reserve(hex.length() + 16);
    for (size_t i = 0; i < hex.length(); ++i) {
        out += hex[i];
        if (i % 2 == 1 && i + 1 < hex.length()) out += ':';
    }
    return out;
}

static bool waitForHostKeyDecision(AppState& app, bool& accepted) {
    // UI will set hostKeyAccepted and clear hostKeyDecisionPending
    uint32_t start = millis();
    while (app.hostKeyDecisionPending) {
        // Allow cancel by disconnect command
        SshCommand cmd;
        while (app.sshCmdQ && xQueueReceive(app.sshCmdQ, &cmd, 0) == pdTRUE) {
            if (cmd.type == SshCommand::Type::HostKeyAccept) { app.hostKeyAccepted = true; app.hostKeyDecisionPending = false; }
            else if (cmd.type == SshCommand::Type::HostKeyReject || cmd.type == SshCommand::Type::Disconnect) { app.hostKeyAccepted = false; app.hostKeyDecisionPending = false; }
        }
        vTaskDelay(pdMS_TO_TICKS(50));
        if ((millis() - start) > 120000) { // 2 min timeout
            app.hostKeyDecisionPending = false;
            app.hostKeyAccepted = false;
            break;
        }
    }
    accepted = app.hostKeyAccepted;
    return true;
}

static bool verifyHostKey(ssh_session session, AppState& app, const HostProfile& host, String& outFingerprint) {
    ssh_key srv_pubkey = nullptr;
    int rc = ssh_get_server_publickey(session, &srv_pubkey);
    if (rc < 0) {
        postEvent(app, SshEventType::Error, "Could not get server public key");
        return false;
    }

    unsigned char* hash = nullptr;
    size_t hlen = 0;
    rc = ssh_get_publickey_hash(srv_pubkey, SSH_PUBLICKEY_HASH_SHA256, &hash, &hlen);
    ssh_key_free(srv_pubkey);
    if (rc < 0) {
        postEvent(app, SshEventType::Error, "Could not compute host key hash");
        return false;
    }

    outFingerprint = "SHA256:" + sha256FingerprintHex(hash, hlen);
    ssh_clean_pubkey_hash(&hash);

    // Compare against stored fingerprint
    if (host.lastFingerprint[0] == '\0') {
        // New host (TOFU)
        app.pendingHostKeyIsChanged = false;
        strncpy(app.pendingHostKeyFingerprint, outFingerprint.c_str(), sizeof(app.pendingHostKeyFingerprint) - 1);
        snprintf(app.pendingHostKeyHost, sizeof(app.pendingHostKeyHost), "%s@%s:%u", host.username, host.host, (unsigned)host.port);
        app.hostKeyAccepted = false;
        app.hostKeyDecisionPending = true;
        postEvent(app, SshEventType::HostKeyNew, outFingerprint.c_str());
        bool accepted = false;
        waitForHostKeyDecision(app, accepted);
        return accepted;
    }

    if (outFingerprint.equalsIgnoreCase(host.lastFingerprint)) {
        return true; // known-good
    }

    // Changed key
    app.pendingHostKeyIsChanged = true;
    strncpy(app.pendingHostKeyFingerprint, outFingerprint.c_str(), sizeof(app.pendingHostKeyFingerprint) - 1);
    snprintf(app.pendingHostKeyHost, sizeof(app.pendingHostKeyHost), "%s@%s:%u", host.username, host.host, (unsigned)host.port);
    app.hostKeyAccepted = false;
    app.hostKeyDecisionPending = true;
    postEvent(app, SshEventType::HostKeyChanged, outFingerprint.c_str());
    bool accepted = false;
    waitForHostKeyDecision(app, accepted);
    return accepted;
}

static void pumpPassphrase(AppState& app, const char* prompt) {
    // Not currently used (libssh import doesn't block like this) but kept for future.
    strncpy(app.passphrasePrompt, prompt ? prompt : "Passphrase:", sizeof(app.passphrasePrompt) - 1);
    app.passphraseValue[0] = '\0';
    app.passphraseProvided = false;
    app.passphrasePending = true;
    postEvent(app, SshEventType::NeedPassphrase, app.passphrasePrompt);
    while (app.passphrasePending) vTaskDelay(pdMS_TO_TICKS(50));
}

static bool authWithKey(ssh_session session, AppState& app, const HostProfile& host) {
    if (host.keyPath[0] == '\0') {
        postEvent(app, SshEventType::Error, "No key path configured");
        return false;
    }

    postEvent(app, SshEventType::Status, "Loading private key from SD...");
    ssh_key privkey = nullptr;
    // Import directly from file (SD must be mounted by UI/main before connect)
    int rc = ssh_pki_import_privkey_file(host.keyPath, NULL, NULL, NULL, &privkey);
    if (rc != SSH_OK) {
        // If key is encrypted, ask for passphrase (with limited retry to avoid infinite loops).
        bool passphraseAccepted = false;
        const int maxPassphraseTries = 3;
        for (int tries = 0; tries < maxPassphraseTries && !passphraseAccepted; ++tries) {
            postEvent(app, SshEventType::NeedPassphrase,
                      tries == 0 ? "Key passphrase (empty=cancel):"
                                 : "Key passphrase again (empty=cancel):");
            app.passphrasePending = true;
            app.passphraseProvided = false;
            app.passphraseValue[0] = '\\0';
            while (app.passphrasePending) {
                // check for disconnect
                SshCommand cmd;
                while (app.sshCmdQ && xQueueReceive(app.sshCmdQ, &cmd, 0) == pdTRUE) {
                    if (cmd.type == SshCommand::Type::PassphraseReply) {
                        strncpy(app.passphraseValue, (const char*)cmd.bytes, sizeof(app.passphraseValue) - 1);
                        app.passphraseValue[sizeof(app.passphraseValue) - 1] = '\\0';
                        app.passphraseProvided = true;
                        app.passphrasePending = false;
                    } else if (cmd.type == SshCommand::Type::Disconnect) {
                        app.passphrasePending = false;
                        return false;
                    }
                }
                vTaskDelay(pdMS_TO_TICKS(50));
            }
            if (!app.passphraseProvided || app.passphraseValue[0] == '\\0') {
                postEvent(app, SshEventType::Error, "Encrypted key but no passphrase provided");
                return false;
            }
            rc = ssh_pki_import_privkey_file(host.keyPath, app.passphraseValue, NULL, NULL, &privkey);
            memset(app.passphraseValue, 0, sizeof(app.passphraseValue));
            if (rc == SSH_OK) passphraseAccepted = true;
        }
        if (!passphraseAccepted) {
            postEvent(app, SshEventType::Error, "Failed to load private key (bad path/passphrase?)");
            return false;
        }
    }

    postEvent(app, SshEventType::Status, "Trying public key auth...");
    rc = ssh_userauth_publickey(session, NULL, privkey);
    ssh_key_free(privkey);

    if (rc == SSH_AUTH_SUCCESS) return true;

    char msg[160];
    snprintf(msg, sizeof(msg), "Key auth failed: %s", ssh_get_error(session));
    postEvent(app, SshEventType::Error, msg);
    return false;
}

static bool authWithPassword(ssh_session session, AppState& app, const HostProfile& host) {
    postEvent(app, SshEventType::Status, "Trying password auth...");
    int rc = ssh_userauth_password(session, NULL, host.password);
    if (rc == SSH_AUTH_SUCCESS) return true;
    char msg[160];
    snprintf(msg, sizeof(msg), "Password auth failed: %s", ssh_get_error(session));
    postEvent(app, SshEventType::Error, msg);
    return false;
}

static void sshSessionLoop(AppState& app, const HostProfile& host) {
    ssh_session session = ssh_new();
    if (session == NULL) {
        postEvent(app, SshEventType::Error, "ssh_new() failed (OOM?)");
        return;
    }

    int verbosity = SSH_LOG_NOLOG;
    long timeout = SSH_CONNECT_TIMEOUT_SEC;
    int port = host.port;

    ssh_options_set(session, SSH_OPTIONS_HOST, host.host);
    ssh_options_set(session, SSH_OPTIONS_USER, host.username);
    ssh_options_set(session, SSH_OPTIONS_PORT, &port);
    ssh_options_set(session, SSH_OPTIONS_LOG_VERBOSITY, &verbosity);
    ssh_options_set(session, SSH_OPTIONS_TIMEOUT, &timeout);
#ifdef SSH_OPTIONS_TIMEOUT_USEC
    // keep subsecond timeout field defined (0) for clarity
    long timeoutUsec = 0;
    ssh_options_set(session, SSH_OPTIONS_TIMEOUT_USEC, &timeoutUsec);
#endif

    postEvent(app, SshEventType::Status, "Connecting TCP...");
    int rc = ssh_connect(session);
    if (rc != SSH_OK) {
        char msg[160];
        snprintf(msg, sizeof(msg), "Connect failed: %s", ssh_get_error(session));
        postEvent(app, SshEventType::Error, msg);
        ssh_free(session);
        return;
    }
    postEvent(app, SshEventType::Connected, "TCP connected. Verifying host key...");

    // Host key verification (TOFU)
    String fp;
    if (!verifyHostKey(session, app, host, fp)) {
        postEvent(app, SshEventType::Error, "Host key not accepted");
        ssh_disconnect(session);
        ssh_free(session);
        return;
    }
    // Stash accepted fingerprint for UI to persist
    strncpy(app.pendingHostKeyFingerprint, fp.c_str(), sizeof(app.pendingHostKeyFingerprint) - 1);
    app.pendingHostKeyFingerprint[sizeof(app.pendingHostKeyFingerprint) - 1] = '\0';

    postEvent(app, SshEventType::Status, "Host key OK. Authenticating...");

    bool authed = false;
    if (host.authMode == AuthMode::Key) {
        authed = authWithKey(session, app, host);
    } else if (host.authMode == AuthMode::Password) {
        authed = authWithPassword(session, app, host);
    } else { // KeyOrPassword
        authed = authWithKey(session, app, host);
        if (!authed && host.password[0] != '\0') {
            postEvent(app, SshEventType::Status, "Key auth failed, trying password...");
            authed = authWithPassword(session, app, host);
        }
    }

    if (!authed) {
        ssh_disconnect(session);
        ssh_free(session);
        return;
    }
    postEvent(app, SshEventType::AuthOk, "Authenticated. Opening shell...");

    ssh_channel channel = ssh_channel_new(session);
    if (channel == NULL) {
        postEvent(app, SshEventType::Error, "ssh_channel_new() failed");
        ssh_disconnect(session);
        ssh_free(session);
        return;
    }

    rc = ssh_channel_open_session(channel);
    if (rc != SSH_OK) {
        char msg[160];
        snprintf(msg, sizeof(msg), "Channel open failed: %s", ssh_get_error(session));
        postEvent(app, SshEventType::Error, msg);
        ssh_channel_free(channel);
        ssh_disconnect(session);
        ssh_free(session);
        return;
    }

    // Request PTY (best-effort)
    rc = ssh_channel_request_pty_size(channel, "xterm-256color", app.termCols, app.termRows);
    if (rc != SSH_OK) {
        ssh_channel_request_pty(channel);
    }

    rc = ssh_channel_request_shell(channel);
    if (rc != SSH_OK) {
        char msg[160];
        snprintf(msg, sizeof(msg), "Shell request failed: %s", ssh_get_error(session));
        postEvent(app, SshEventType::Error, msg);
        ssh_channel_close(channel);
        ssh_channel_free(channel);
        ssh_disconnect(session);
        ssh_free(session);
        return;
    }

    postEvent(app, SshEventType::ShellReady, "Shell ready");
    g_sessionActive = true;

    char buf[SSH_READ_CHUNK];
    bool disconnectRequested = false;
    uint32_t lastKeepaliveMs = millis();
    uint32_t lastDataMs = millis();

    while (ssh_channel_is_open(channel) && !ssh_channel_is_eof(channel)) {
        // Outgoing commands
        SshCommand cmd;
        while (app.sshCmdQ && xQueueReceive(app.sshCmdQ, &cmd, 0) == pdTRUE) {
            if (cmd.type == SshCommand::Type::Disconnect || cmd.type == SshCommand::Type::Shutdown) {
                disconnectRequested = true;
                break;
            } else if (cmd.type == SshCommand::Type::SendBytes && cmd.len > 0) {
                const uint8_t* p = cmd.bytes;
                size_t remaining = cmd.len;
                while (remaining > 0) {
                    int written = ssh_channel_write(channel, p, remaining);
                    if (written == SSH_ERROR) {
                        char msg[160];
                        snprintf(msg, sizeof(msg), "Write error: %s", ssh_get_error(session));
                        postEvent(app, SshEventType::Error, msg);
                        disconnectRequested = true;
                        break;
                    }
                    if (written <= 0) break;
                    p += written;
                    remaining -= (size_t)written;
                    app.txBytes += (uint32_t)written;
                    app.lastTxMs = millis();
                }
            }
        }
        if (disconnectRequested) break;

        // Terminal size resize (font change / resize request)
        SshCommand rcmd;
        if (xQueueReceive(app.sshCmdQ, &rcmd, 0) == pdTRUE) {
            if (rcmd.type == SshCommand::Type::Resize && rcmd.termCols > 0 && rcmd.termRows > 0) {
                int rc2 = ssh_channel_change_pty_size(channel, rcmd.termCols, rcmd.termRows);
                if (rc2 != SSH_OK) {
                    // Some servers reject resize on non-PTY; ignore.
                }
            }
        }

        // Read stdout
        int nbytes = ssh_channel_read_nonblocking(channel, buf, sizeof(buf), 0);
        if (nbytes > 0) {
            app.rxBytes += (uint32_t)nbytes;
            app.lastRxMs = millis();
            lastDataMs = app.lastRxMs;
            postEvent(app, SshEventType::Data, nullptr, buf, (size_t)nbytes);
        } else if (nbytes < 0) {
            char msg[160];
            snprintf(msg, sizeof(msg), "Read error: %s", ssh_get_error(session));
            postEvent(app, SshEventType::Error, msg);
            break;
        } else {
            // stderr
            int nerr = ssh_channel_read_nonblocking(channel, buf, sizeof(buf), 1);
            if (nerr > 0) {
                app.rxBytes += (uint32_t)nerr;
                app.lastRxMs = millis();
                lastDataMs = app.lastRxMs;
                postEvent(app, SshEventType::Data, nullptr, buf, (size_t)nerr);
            } else {
                vTaskDelay(pdMS_TO_TICKS(10));
            }
        }

        // Keepalive (best-effort): send a global keepalive request if supported
        if (app.settings.keepaliveEnabled && app.settings.keepaliveSec > 0) {
            uint32_t now = millis();
            if ((now - lastKeepaliveMs) > (uint32_t)app.settings.keepaliveSec * 1000UL) {
                // libssh supports ssh_send_keepalive (server side) and also global request APIs.
                // For client session keepalive we can use ssh_send_ignore to keep traffic flowing.
                ssh_send_ignore(session, "ka");
                lastKeepaliveMs = now;
            }
        }

        // WiFi loss detection
        if (WiFi.status() != WL_CONNECTED) {
            postEvent(app, SshEventType::Error, "WiFi disconnected");
            break;
        }

        // Idle watchdog info (no hard timeout by default)
        (void)lastDataMs;
    }

    g_sessionActive = false;

    // Drain remaining output
    for (;;) {
        int nbytes = ssh_channel_read_nonblocking(channel, buf, sizeof(buf), 0);
        if (nbytes > 0) postEvent(app, SshEventType::Data, nullptr, buf, (size_t)nbytes);
        else break;
    }

    ssh_channel_send_eof(channel);
    ssh_channel_close(channel);
    ssh_channel_free(channel);
    ssh_disconnect(session);
    ssh_free(session);

    postEvent(app, SshEventType::Disconnected, disconnectRequested ? "Disconnected (user)" : "Disconnected");
}

static void sshTaskFn(void* pv) {
    AppState* app = static_cast<AppState*>(pv);
    for (;;) {
        if (app->sshWantsConnect) {
            HostProfile hostCopy = app->activeHost;
            app->sshWantsConnect = false;
            app->sshConnecting = true;
            app->sshConnected = true;
            sshSessionLoop(*app, hostCopy);
            app->sshConnected = false;
            app->sshConnecting = false;
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

void sshClientInit() {
    libssh_begin();
    Serial.println("[ssh] libssh initialized");
}

void sshTaskStart(AppState& app) {
    if (app.sshEventQ == nullptr) app.sshEventQ = xQueueCreate(32, sizeof(SshEvent));
    if (app.sshCmdQ == nullptr) app.sshCmdQ = xQueueCreate(32, sizeof(SshCommand));
    if (app.lock == nullptr) app.lock = xSemaphoreCreateMutex();

    BaseType_t ok = xTaskCreatePinnedToCore(
        sshTaskFn, "ssh_task", SSH_TASK_STACK, &app,
        SSH_TASK_PRIO, nullptr, SSH_TASK_CORE);
    Serial.printf("[ssh] task create: %s\n", ok == pdPASS ? "ok" : "FAILED");
}

void sshRequestConnect(AppState& app, const HostProfile& host) {
    if (app.sshConnected || app.sshWantsConnect) return;
    app.activeHost = host;
    app.sshWantsConnect = true;
    app.connectStartMs = millis();
    app.rxBytes = 0;
    app.txBytes = 0;
}

void sshRequestDisconnect(AppState& app) {
    if (!app.sshConnected && !app.sshWantsConnect) return;
    SshCommand cmd{};
    cmd.type = SshCommand::Type::Disconnect;
    if (app.sshCmdQ) xQueueSend(app.sshCmdQ, &cmd, pdMS_TO_TICKS(50));
    app.sshWantsConnect = false;
}

void sshSendBytes(AppState& app, const uint8_t* data, size_t len) {
    if (!app.sshCmdQ || !data || len == 0) return;
    while (len > 0) {
        SshCommand cmd{};
        cmd.type = SshCommand::Type::SendBytes;
        size_t n = len;
        if (n > sizeof(cmd.bytes)) n = sizeof(cmd.bytes);
        memcpy(cmd.bytes, data, n);
        cmd.len = n;
        if (xQueueSend(app.sshCmdQ, &cmd, pdMS_TO_TICKS(20)) != pdTRUE) {
            Serial.println("[ssh] cmd queue full, dropping input");
            break;
        }
        data += n;
        len -= n;
    }
}

bool sshIsActive(const AppState& app) {
    return app.sshConnected || app.sshWantsConnect;
}

void sshRespondHostKey(AppState& app, bool accept) {
    SshCommand cmd{};
    cmd.type = accept ? SshCommand::Type::HostKeyAccept : SshCommand::Type::HostKeyReject;
    app.hostKeyAccepted = accept;
    app.hostKeyDecisionPending = false;
    if (app.sshCmdQ) xQueueSend(app.sshCmdQ, &cmd, pdMS_TO_TICKS(50));
}

void sshRespondPassphrase(AppState& app, const String& passphrase) {
    SshCommand cmd{};
    cmd.type = SshCommand::Type::PassphraseReply;
    size_t n = passphrase.length();
    if (n > sizeof(cmd.bytes) - 1) n = sizeof(cmd.bytes) - 1;
    memcpy(cmd.bytes, passphrase.c_str(), n);
    cmd.bytes[n] = '\0';
    cmd.len = n;
    if (app.sshCmdQ) xQueueSend(app.sshCmdQ, &cmd, pdMS_TO_TICKS(50));
}
