#include "input.h"
#include "ui.h"
#include "app_config.h"
#include "app_state.h"
#include <M5Cardputer.h>

// The M5Cardputer keyboard API (M5Cardputer.Keyboard.keysState()) gives us:
// - word[]: printable chars already translated (shift/caps applied by library)
// - del, enter, tab, fn, shift, ctrl, opt
// We normalize into KeyEvent for menus/terminal.
//
// For Ctrl combos we look at the raw characters and also allow common Fn-key
// fallbacks (arrows) used by Cardputer projects.

static bool g_prevEnter = false;
static bool g_prevDel = false;
static bool g_prevTab = false;

static KeyEvent make(KeyKind k, char ch = 0, bool ctrl=false, bool fn=false, bool shift=false) {
    KeyEvent e; e.kind = k; e.ch = ch; e.ctrl = ctrl; e.fn = fn; e.shift = shift; return e;
}

static bool isPrintable(char c) {
    unsigned char uc = (unsigned char)c;
    return uc >= 32 && uc <= 126;
}

bool inputPoll(KeyEvent& out) {
    out = KeyEvent{};
    M5Cardputer.update();
    if (!M5Cardputer.Keyboard.isChange()) return false;

    auto ks = M5Cardputer.Keyboard.keysState();

    // Edge detection for non-char keys
    bool enterNow = ks.enter;
    bool delNow = ks.del;
    bool tabNow = ks.tab;

    bool enterPressed = enterNow && !g_prevEnter;
    bool delPressed = delNow && !g_prevDel;
    bool tabPressed = tabNow && !g_prevTab;

    g_prevEnter = enterNow;
    g_prevDel = delNow;
    g_prevTab = tabNow;

    // Handle Ctrl+<char> / special chars in word[]
    // M5Cardputer gives characters like 'c', ';', '.', '/', '`' etc.
    // When ctrl is held, we translate letters to control codes.
    for (auto c : ks.word) {
        if (ks.ctrl && c >= 'a' && c <= 'z') { out = make(KeyKind::Ctrl, (char)(c - 'a' + 1), true, ks.fn, ks.shift); return true; }
        if (ks.ctrl && c >= 'A' && c <= 'Z') { out = make(KeyKind::Ctrl, (char)(c - 'A' + 1), true, ks.fn, ks.shift); return true; }

        // Common arrow mappings on Cardputer (fn combos may emit these chars)
        if (ks.fn) {
            if (c == ';') { out = make(KeyKind::Up, 0, ks.ctrl, true, ks.shift); return true; }
            if (c == '.') { out = make(KeyKind::Down, 0, ks.ctrl, true, ks.shift); return true; }
            if (c == ',') { out = make(KeyKind::Left, 0, ks.ctrl, true, ks.shift); return true; }
            if (c == '/') { out = make(KeyKind::Right, 0, ks.ctrl, true, ks.shift); return true; }
            if (c == '`' || c == '~') { out = make(KeyKind::Esc, 0, ks.ctrl, true, ks.shift); return true; }
            if (c == '_' || c == '-') { /* sometimes fn+minus variants */ }
            if (c == 'i' || c == 'I') { out = make(KeyKind::Up, 0, ks.ctrl, true, ks.shift); return true; }
            if (c == 'k' || c == 'K') { out = make(KeyKind::Down, 0, ks.ctrl, true, ks.shift); return true; }
            if (c == 'j' || c == 'J') { out = make(KeyKind::Left, 0, ks.ctrl, true, ks.shift); return true; }
            if (c == 'l' || c == 'L') { out = make(KeyKind::Right, 0, ks.ctrl, true, ks.shift); return true; }
            // Fn+u/n for page-ish scroll in terminal (handled by main)
            if (c == 'u' || c == 'U') { out = make(KeyKind::Char, 'u', ks.ctrl, true, ks.shift); return true; }
            if (c == 'n' || c == 'N') { out = make(KeyKind::Char, 'n', ks.ctrl, true, ks.shift); return true; }
            if (c == 'b' || c == 'B') { out = make(KeyKind::Char, 'b', ks.ctrl, true, ks.shift); return true; }
        }

        if (isPrintable(c)) { out = make(KeyKind::Char, c, ks.ctrl, ks.fn, ks.shift); return true; }
    }

    // Non-char keys (edge-triggered)
    if (enterPressed) { out = make(KeyKind::Enter, 0, ks.ctrl, ks.fn, ks.shift); return true; }
    if (delPressed) { out = make(KeyKind::Backspace, 0, ks.ctrl, ks.fn, ks.shift); return true; }
    if (tabPressed) { out = make(KeyKind::Tab, 0, ks.ctrl, ks.fn, ks.shift); return true; }

    // Some firmwares expose backtick as a char; handled above. Also allow fn+1 as esc.
    return false;
}

// Blocking text prompt used by setup screens. Renders a simple single-line editor.
String inputTextPrompt(const char* title, const String& initial, bool masked, size_t maxLen) {
    String buf = initial;
    bool done = false;
    bool cancelled = false;

    while (!done) {
        // Render prompt
        M5Cardputer.Display.fillScreen(COL_BG);
        M5Cardputer.Display.fillRect(0, 0, SCREEN_W, STATUS_BAR_H, COL_BAR_BG);
        M5Cardputer.Display.setTextColor(COL_ACCENT, COL_BAR_BG);
        M5Cardputer.Display.setCursor(2, 4);
        M5Cardputer.Display.print(title);

        M5Cardputer.Display.setTextColor(COL_DIM, COL_BG);
        M5Cardputer.Display.setCursor(8, 28);
        M5Cardputer.Display.print("Type, Del=backspace, Enter=OK");
        M5Cardputer.Display.setCursor(8, 40);
        M5Cardputer.Display.print("Fn+` = cancel");

        M5Cardputer.Display.fillRect(8, 60, SCREEN_W - 16, 18, COL_SEL_BG);
        M5Cardputer.Display.setCursor(10, 65);
        M5Cardputer.Display.setTextColor(COL_FG, COL_SEL_BG);
        String shown = masked ? String(buf.length(), '*') : buf;
        // show tail if too long
        int maxChars = (SCREEN_W - 24) / 6; // font size 1
        if ((int)shown.length() > maxChars) shown = shown.substring(shown.length() - maxChars);
        M5Cardputer.Display.print(shown);
        M5Cardputer.Display.print("_");

        // Wait for key
        KeyEvent ev;
        bool got = false;
        while (!got) {
            got = inputPoll(ev);
            delay(10);
        }

        switch (ev.kind) {
            case KeyKind::Char:
                if (buf.length() < maxLen) buf += ev.ch;
                break;
            case KeyKind::Backspace:
                if (buf.length() > 0) buf.remove(buf.length() - 1);
                break;
            case KeyKind::Enter:
                done = true;
                break;
            case KeyKind::Esc:
                cancelled = true;
                done = true;
                break;
            default:
                break;
        }
    }

    return cancelled ? initial : buf;
}
