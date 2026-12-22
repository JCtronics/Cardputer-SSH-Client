# Cardputer SSH Client

An SSH terminal client for the **M5Stack Cardputer v1.1** (ESP32-S3FN8, 8 MB flash, no PSRAM, 1.14" 240x135 ST7789 display, 56-key keyboard).

Built with **PlatformIO + Arduino** and the **LibSSH-ESP32** library. The device runs a compact UI that connects to SSH hosts over WiFi, verifies server host keys (TOFU), authenticates with passwords or SSH keys from microSD, and renders a remote shell in a small on-screen terminal.

> This is a hobby/practical client for the Cardputer, not a general-purpose SSH server or enterprise secure product. Read the security and limitations sections before trusting it with real credentials.

## Hardware target

- M5Stack Cardputer v1.1 (Stamp-S3A / ESP32-S3FN8)
- 8 MB flash, no PSRAM
- 240x135 display, 56-key keyboard, microSD slot
- WiFi 2.4 GHz (STA)
- Reference: <https://docs.m5stack.com/en/core/Cardputer_v1.1>

## Current features

### Connection and profiles
- WiFi STA with saved network profiles (up to 6), scan/connect/remove, and automatic recovery when WiFi drops mid-session.
- Host profiles (up to 8) with label, host/IP, port, username, auth mode, optional saved password, and optional microSD private-key path.
- Auth modes: password, public key (from microSD), and key+password fallback.
- Reconnect with backoff, plus WiFi recovery before retrying.
- Clear on-screen status/reason for disconnects and reconnects.

### Authentication and trust
- SSH password authentication.
- SSH public-key authentication from a key file on microSD, including passphrase-protected keys with a passphrase prompt and limited retries.
- Host-key verification with SHA256 fingerprints:
  - First connection = TOFU prompt to accept/store.
  - Changed host key = warning prompt to accept (store new fingerprint) or reject.
  - Host list `F` clears the saved fingerprint for the selected host (TOFU reset).
- Optional device PIN protection for saved secrets.

### Terminal
- Interactive PTY shell with window-size/PTY requests and dynamic resize on font changes.
- On-screen terminal with scrollback, cursor, autowrap, and incremental row rendering to reduce flicker.
- ANSI subset: SGR (colors/bold/dim/inverse), cursor movement/erase, insert/delete characters/lines, scroll regions (`CSI r`), `SU/SD`, `ICH/DCH/ECH/IL/DL`, `DECSC/DECRC`, `DECSTBM`, cursor visibility (`?25h/l`), autowrap (`?7h/l`), and alt-screen basic handling (`?1049h/l`, `?47h/l`, `?1047h/l`).
- `ESC c` (RIS) full terminal reset.
- Local scrollback controls and font switching (small 40x15 / large 20x7) in Settings.

### Secrets storage
- Optional PIN (4-8 digits) protects saved host/WiFi passwords.
- PIN is stored as a salted SHA-256 hash; PIN unlock derives an AES-256-GCM key via PBKDF2-HMAC-SHA256 (6000 iterations, 16-byte salt).
- Saved secrets are stored as `enc2:` + hex(nonce || ciphertext || tag) when the PIN is set and unlocked.
- Legacy `enc:` XOR and plaintext values are still readable/migratable for backward compatibility.
- When locked, saving a profile preserves the existing encrypted secret instead of wiping it.
- Settings can clear all saved passwords and remove the PIN.

## Security model (read this)

The device is a small embedded Linux/Arduino-like client with limited trusted execution. Treat it as protecting credentials against **casual storage inspection**, not against a fully compromised device or determined physical attacker.

What the PIN/AES-GCM scheme provides:
- Saved passwords are not plaintext in NVS when a PIN is set and the profile is saved while unlocked.
- Ciphertext includes an authentication tag, so tampering with an encrypted blob is detected.
- A wrong PIN does not derive the same key, so stored secrets cannot be decrypted without it.

Important limitations:
- The PIN hash/salt and encrypted blobs live in NVS. With physical access and enough effort, an attacker may still be able to attack the PIN or extract keys from RAM.
- There is no hardware secure element / secure boot / flash encryption configuration in this project by default. For stronger protection, enable ESP32 Secure Boot and Flash Encryption and consider NVS encryption (see future work).
- Passwords entered for a session are held in RAM and may remain in buffers until overwritten/restart. The code wipes the key passphrase buffer after use but does not guarantee zeroing of every copy (e.g., std::String internals, stack).
- Legacy plaintext secrets (saved before PIN encryption, or WiFi passwords saved in plaintext) remain plaintext until re-saved/encrypted. The app does not force-migrate every legacy secret.
- The device does not expose a "vault lock" on every screen automatically; when a PIN is set, it prompts for unlock on boot and before connecting to a locked host. It does not auto-lock after every session.
- Host-key pinning protects against active MITM only after the first trust decision; verify fingerprints out-of-band for sensitive hosts.

## Project layout

```text
cardputer_ssh/
  platformio.ini        # PlatformIO env, board, libs, USB CDC settings
  partitions.csv        # 8MB partition table (NVS, OTA, SPIFFS/LittleFS, coredump)
  README.md
  .gitignore
  include/
    app_config.h        # hardware limits, timeouts, colors, NVS keys
    app_state.h         # shared structs: host profiles, WiFi, settings, terminal cells, queues
    host_store.h        # NVS load/save, PIN hashing/encryption helpers
    input.h             # keyboard normalization and blocking text prompt
    ssh_session.h       # SSH task API and host-key/passphrase responses
    terminal.h          # terminal buffer/parser/renderer API
    ui.h                # display screens and header/hint helpers
    wifi_mgr.h          # WiFi connect/scan helpers
  src/
    main.cpp            # UI/state machine, connect flow, SSH event handling, editors
    ssh_session.cpp     # libssh task: TCP connect, host key, auth, PTY, I/O, keepalive
    terminal.cpp        # ANSI parser, scroll regions, SGR, renderer, font handling
    host_store.cpp      # NVS persistence and secret encryption/decryption
    wifi_mgr.cpp        # WiFi connection, profile selection, scanning
    ui.cpp              # drawing routines for all screens
    input.cpp           # keyboard mapping and text prompt input
```

## Build and flash

Requires PlatformIO (`pio`) and a USB-C data cable.

```bash
# build
pio run

# upload (normal boot mode)
pio run -t upload

# serial monitor
pio device monitor
```

If upload fails, put the Cardputer into download mode (hold `G0` while connecting USB, then release), or use the board's reset/button combination for your revision.

The current build uses:

- Platform: `espressif32@6.7.0`
- Board: `esp32-s3-devkitc-1` (8 MB flash, no PSRAM)
- Framework: Arduino
- USB CDC on boot enabled
- Partitions: `partitions.csv` (OTA app slots + LittleFS/SPIFFS data area + NVS + coredump)

## On-device controls

### Main menu
- `;` / `.` (or mapped arrows): navigate
- `Enter`: select
- `R`: reconnect to the last connected host
- `About` shows a help/key summary

### Host list
- `a`: add host
- `e`: edit selected host
- `d`: delete selected host
- `f`: clear saved host-key fingerprint for selected host
- `Enter`: select/connect
- `` ` ``: back

### WiFi setup
- Navigate saved networks, scan/add, connect selected, or back.
- `D`/`Del`: remove selected network (context-dependent)
- `R`: rescan

### Settings
- Terminal font (small/large)
- Keepalive interval
- Auto-reconnect
- Show battery
- Set/clear PIN
- Clear saved passwords

### Terminal
- Normal keys are sent to the remote shell.
- `Enter`: CR (`\r`)
- `Backspace`: DEL (`0x7f`)
- `Tab`: tab
- `Fn + ; . , /`: arrow keys (Up/Down/Left/Right), with `Fn + i/k/j/l` fallback
- `Fn + `` ` ``: Esc
- `Ctrl + <letter>`: control codes (Ctrl+C, Ctrl+D, etc.)
- `Ctrl + X`: local disconnect (back to menu)
- `Fn + U/N`: scroll up/down by 5 lines (local)
- `Fn + B`: jump to bottom (local)

## NVS storage

Namespace `sshcfg`:

| Key | Purpose |
| --- | --- |
| `hosts_json` | Host profile array (secrets may be `enc2:` or legacy `enc:`/plaintext) |
| `last_host` | Last selected host index |
| `settings` | JSON object: font, battery, keepalive, auto-reconnect |
| `wifi_json` | WiFi profile array (passwords may be encrypted when PIN is set) |
| `wifi_ssid` / `wifi_pass` | Legacy single-network fields (kept for migration; not used when the JSON list exists) |
| `pin_hash` / `pin_salt` | PIN verification hash and salt (hex) |

Secrets are encrypted only when a PIN is set and the device is unlocked. When locked, saves preserve existing encrypted values rather than replacing them with empty strings. Clearing the PIN re-saves secrets in plaintext (because the PIN is the only protection), which is expected behavior.

## Troubleshooting

- **Build fails on LibSSH-ESP32**: confirm the PlatformIO `espressif32` version and Arduino core compatibility; the project pins `espressif32@6.7.0`.
- **SSH connects but the device resets**: reduce `SSH_READ_CHUNK` or increase `SSH_TASK_STACK` in `include/app_config.h`, and watch serial logs. Memory is tight without PSRAM.
- **Keyboard arrows don't match**: adjust mappings in `src/input.cpp`.
- **Upload fails**: use a data-only USB cable, try a lower `upload_speed`, and enter download mode if needed.
- **WiFi connects but SSH fails**: check the host/port/user, firewall/VPN on the server, and whether the server allows password or key auth. Use serial logs for the exact libssh error.
- **Host key changed**: compare the SHA256 fingerprint out-of-band before accepting. If it is unexpected, reject and investigate; use `F` only after you trust the new key.

## Limitations

- Small terminal (40x15 or 20x7 depending on font) and a memory-bound scrollback; not a full terminal emulator.
- No hardware secure element, Secure Boot, Flash Encryption, or NVS encryption in the default firmware.
- No support for SSH certificates, agent forwarding, port forwarding, SFTP, or multi-hop/proxy jumps.
- No firmware update/OTA UI yet (partition table reserves OTA slots).
- No built-in terminal settings persistence for cursor visibility/terminal type beyond the current font/keepalive/battery/auto-reconnect settings.
- Single SSH session at a time; no background sessions.
- No screen lock/auto-lock after idle beyond the boot unlock flow.

## Recommended future work

1. **Stronger device security**
   - Enable ESP32 Secure Boot v2 and Flash Encryption; consider NVS encryption.
   - Add a hardware-backed key/secret storage path if available (secure element).
   - Add auto-lock after idle/session end and explicit lock command.
   - Wipe sensitive buffers more aggressively (key material, passphrases, passwords) and avoid retaining copies.

2. **Credential management**
   - Full known_hosts/host-key management UI: list fingerprints, show details, trust/reject per host, and rotate keys.
   - Force migration of plaintext secrets to encrypted form on next unlock; warn about legacy plaintext WiFi passwords.
   - Add "copy credential to clipboard" or paste support (if feasible) and a secure key picker on microSD with directory browsing.
   - Support SSH keys stored on the device with optional per-key PIN/passphrase caching policy.

3. **Connection robustness**
   - User-visible connect timeout reasons and cancel handling (currently `Esc`/`Ctrl+X` request disconnect; improve feedback during long TCP/DNS/host-key waits).
   - Retry policy for auth failures (password attempts, key passphrase attempts) with backoff and clear audit messages.
   - Proactive keepalive tuning and detection of half-open TCP/WiFi links.
   - Optional manual reconnect with a countdown and "reconnect now" action.

4. **Terminal compatibility**
   - Implement DSR/DA and other responses that TUIs may request, if a response channel is added.
   - Improve alt-screen handling to preserve/display the primary screen if memory allows, or document the current single-screen tradeoff.
   - Add terminal type/settings (e.g., xterm-256color, cursor visibility persistence) and handle `CSI ?` modes more completely.
   - Add bracket-paste and focus events if the target shell/TUIs need them.

5. **UX and input**
   - Full help overlay accessible from the terminal and menus.
   - Better text editing in prompts (cursor movement, delete word, selection) and a proper line editor.
   - microSD key picker with directory navigation, permissions, and key type hints.
   - Clearer status/connection lifecycle UI (connecting, host key, authenticating, connected, reconnecting in Ns, failed).
   - Settings for terminal type, scrollback length, and auto-lock.

6. **Platform/ops**
   - OTA update UI with rollback and version/fingerprint display (partition table already reserves OTA slots).
   - Firmware version/host-key fingerprint display and diagnostics/export over serial.
   - Automated tests for the terminal parser and host-store crypto round-trips (host-side unit tests with mocked NVS/libssh where possible).
   - CI build and static analysis; document supported IDF/Arduino/PlatformIO versions.
   - Consider ESP-IDF native implementation if memory or feature requirements grow.

## License

No license file is included in this repository yet. Add one before redistributing or using it in a project that requires license terms.