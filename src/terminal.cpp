#include "terminal.h"
#include <M5Cardputer.h>

static inline uint8_t packFg(uint8_t colorIdx, bool bold, bool dim) {
    return (uint8_t)((colorIdx & 0x0F) | (bold ? 0x10 : 0) | (dim ? 0x20 : 0));
}
static inline uint8_t fgColor(uint8_t packed) { return packed & 0x0F; }
static inline bool fgBold(uint8_t packed) { return (packed & 0x10) != 0; }
static inline bool fgDim(uint8_t packed) { return (packed & 0x20) != 0; }

static uint16_t ansiColor(uint8_t idx, bool bold, bool dim) {
    // 0-7 normal, 8-15 bright
    static const uint16_t base[8] = {
        0x0000, // black
        0xF800, // red
        0x07E0, // green
        0xFFE0, // yellow
        0x001F, // blue
        0xF81F, // magenta
        0x07FF, // cyan
        0xC618  // white/gray
    };
    static const uint16_t bright[8] = {
        0x7BEF, // bright black/gray
        0xF986, // bright red-ish
        0x87F0, // bright green-ish
        0xFFEA, // bright yellow
        0x5D9F, // bright blue
        0xFC1F, // bright magenta
        0x87FF, // bright cyan
        0xFFFF  // bright white
    };
    uint16_t c;
    if (idx >= 8) c = bright[idx - 8];
    else c = base[idx];
    if (bold && idx < 8) {
        c = bright[idx];
    }
    if (dim) {
        // crude dim: halve RGB565 components
        c = (uint16_t)(((c >> 1) & 0x7BEF));
        if (c == 0x0000 && idx != 0) c = 0x39E7;
    }
    return c;
}

static int termAbsRow(const AppState& app) {
    // cursor row is absolute index into termLines
    return app.termCursorRow;
}

static TermLine& lineAt(AppState& app, int absRow) {
    if (absRow < 0) absRow = 0;
    int maxIdx = TERM_SCROLLBACK + TERM_MAX_ROWS - 1;
    if (absRow > maxIdx) absRow = maxIdx;
    return app.termLines[absRow];
}

static const TermLine& lineAtConst(const AppState& app, int absRow) {
    if (absRow < 0) absRow = 0;
    int maxIdx = TERM_SCROLLBACK + TERM_MAX_ROWS - 1;
    if (absRow > maxIdx) absRow = maxIdx;
    return app.termLines[absRow];
}

static void markAllRowsDirty(AppState& app) {
    for (int i = 0; i < TERM_MAX_ROWS; ++i) app.termRowDirty[i] = true;
    app.termFullRedraw = true;
    app.termDirty = true;
}

static void markRowDirty(AppState& app, int absRow) {
    int vis = absRow - app.termViewTop;
    if (vis >= 0 && vis < app.termRows) {
        app.termRowDirty[vis] = true;
        app.termDirty = true;
    }
}

static void markCursorRowsDirty(AppState& app) {
    markRowDirty(app, app.termCursorRow);
    if (app.termPrevCursorRow >= 0) markRowDirty(app, app.termPrevCursorRow);
}

static void clearLine(AppState& app, int absRow, int fromCol, int toCol) {
    if (absRow < 0) return;
    TermLine& l = lineAt(app, absRow);
    if (fromCol < 0) fromCol = 0;
    if (toCol > app.termCols) toCol = app.termCols;
    uint8_t fg = packFg(app.termCurFg, app.sgrBold, app.sgrDim);
    for (int c = fromCol; c < toCol; ++c) {
        l.cells[c].ch = ' ';
        l.cells[c].fg = fg;
        l.cells[c].bg = app.termCurBg;
    }
    markRowDirty(app, absRow);
}

static void ensureCursor(AppState& app) {
    if (app.termCursorCol < 0) app.termCursorCol = 0;
    if (app.termCursorCol >= app.termCols) app.termCursorCol = app.termCols - 1;
    if (app.termCursorRow < 0) app.termCursorRow = 0;
}

static void scrollBufferUp(AppState& app) {
    // Move all lines up by 1, discard top, clear bottom.
    int maxLines = TERM_SCROLLBACK + TERM_MAX_ROWS;
    for (int i = 1; i < maxLines; ++i) {
        app.termLines[i - 1] = app.termLines[i];
    }
    // clear last
    TermLine& last = app.termLines[maxLines - 1];
    uint8_t fillFg = packFg(app.termCurFg, app.sgrBold, app.sgrDim);
    for (int c = 0; c < TERM_MAX_COLS; ++c) { last.cells[c].ch = ' '; last.cells[c].fg = fillFg; last.cells[c].bg = app.termCurBg; }

    if (app.termCursorRow > 0) app.termCursorRow--;
    if (app.termViewTop > 0) app.termViewTop--;
    if (app.termSavedRow > 0) app.termSavedRow--;
    markAllRowsDirty(app);
}

static int scrollTopAbs(const AppState& app) {
    return TERM_SCROLLBACK + (app.termScrollTop < 0 ? 0 : app.termScrollTop);
}
static int scrollBottomAbs(const AppState& app) {
    int b = (app.termScrollBottom < 0) ? (app.termRows - 1) : app.termScrollBottom;
    if (b < 0) b = 0;
    if (b >= app.termRows) b = app.termRows - 1;
    return TERM_SCROLLBACK + b;
}
static bool isFullScreenScrollRegion(const AppState& app) {
    int t = (app.termScrollTop < 0 ? 0 : app.termScrollTop);
    int b = (app.termScrollBottom < 0) ? (app.termRows - 1) : app.termScrollBottom;
    return t == 0 && b == (app.termRows - 1);
}

static void scrollRegionUp(AppState& app, int lines) {
    if (lines <= 0) return;
    int top = scrollTopAbs(app);
    int bottom = scrollBottomAbs(app);
    if (top < TERM_SCROLLBACK) top = TERM_SCROLLBACK;
    if (bottom > TERM_SCROLLBACK + app.termRows - 1) bottom = TERM_SCROLLBACK + app.termRows - 1;
    if (top > bottom) return;

    for (int n = 0; n < lines; ++n) {
        if (isFullScreenScrollRegion(app)) {
            // Full-screen: shift whole buffer to preserve scrollback.
            int maxLines = TERM_SCROLLBACK + TERM_MAX_ROWS;
            for (int i = 1; i < maxLines; ++i) app.termLines[i - 1] = app.termLines[i];
            TermLine& last = app.termLines[maxLines - 1];
            uint8_t fillFg = packFg(app.termCurFg, app.sgrBold, app.sgrDim);
            for (int c = 0; c < TERM_MAX_COLS; ++c) { last.cells[c].ch = ' '; last.cells[c].fg = fillFg; last.cells[c].bg = app.termCurBg; }
            if (app.termViewTop > 0) app.termViewTop--;
            if (app.termSavedRow > 0) app.termSavedRow--;
            // cursor is adjusted by caller when needed (newline); for SU we keep it in place below
        } else {
            for (int i = top; i < bottom; ++i) app.termLines[i] = app.termLines[i + 1];
            TermLine& last = app.termLines[bottom];
            uint8_t fillFg = packFg(app.termCurFg, app.sgrBold, app.sgrDim);
            for (int c = 0; c < TERM_MAX_COLS; ++c) { last.cells[c].ch = ' '; last.cells[c].fg = fillFg; last.cells[c].bg = app.termCurBg; }
        }
    }
    if (isFullScreenScrollRegion(app)) markAllRowsDirty(app);
    else for (int r = top; r <= bottom; ++r) markRowDirty(app, r);
}

static void scrollRegionDown(AppState& app, int lines) {
    if (lines <= 0) return;
    int top = scrollTopAbs(app);
    int bottom = scrollBottomAbs(app);
    if (top < TERM_SCROLLBACK) top = TERM_SCROLLBACK;
    if (bottom > TERM_SCROLLBACK + app.termRows - 1) bottom = TERM_SCROLLBACK + app.termRows - 1;
    if (top > bottom) return;
    for (int n = 0; n < lines; ++n) {
        for (int i = bottom; i > top; --i) app.termLines[i] = app.termLines[i - 1];
        TermLine& first = app.termLines[top];
        uint8_t fillFg = packFg(app.termCurFg, app.sgrBold, app.sgrDim);
        for (int c = 0; c < TERM_MAX_COLS; ++c) { first.cells[c].ch = ' '; first.cells[c].fg = fillFg; first.cells[c].bg = app.termCurBg; }
    }
    for (int r = top; r <= bottom; ++r) markRowDirty(app, r);
}

static void termNewLine(AppState& app) {
    app.termCursorCol = 0;
    int bottom = scrollBottomAbs(app);
    if (app.termCursorRow < bottom) {
        app.termCursorRow++;
    } else if (app.termCursorRow == bottom) {
        scrollRegionUp(app, 1);
        app.termCursorRow = bottom;
    } else {
        // Outside scroll region (should be rare): just move down within screen
        int activeBottom = TERM_SCROLLBACK + app.termRows - 1;
        if (app.termCursorRow < activeBottom) app.termCursorRow++;
    }
    // Keep view following unless user scrolled up
    if (app.termFollowing) {
        app.termViewTop = TERM_SCROLLBACK; // show active area
    }
}

static void putGlyph(AppState& app, char c) {
    ensureCursor(app);
    if (app.termWrapPending) {
        if (app.termAutowrap) {
            termNewLine(app);
        } else {
            app.termCursorCol = app.termCols - 1;
        }
        app.termWrapPending = false;
    }
    if (app.termCursorCol >= app.termCols) {
        if (app.termAutowrap) {
            termNewLine(app);
        } else {
            app.termCursorCol = app.termCols - 1;
        }
    }
    markRowDirty(app, app.termCursorRow);
    TermLine& l = lineAt(app, app.termCursorRow);
    l.cells[app.termCursorCol].ch = c;
    uint8_t fgCol = app.sgrInverse ? app.termCurBg : app.termCurFg;
    uint8_t bgCol = app.sgrInverse ? app.termCurFg : app.termCurBg;
    l.cells[app.termCursorCol].fg = packFg(fgCol, app.sgrBold, app.sgrDim);
    l.cells[app.termCursorCol].bg = bgCol;
    if (app.termCursorCol == app.termCols - 1) {
        app.termWrapPending = true; // defer wrap until next printable char
    } else {
        app.termCursorCol++;
    }
    app.termDirty = true;
}

static void resetAnsi(AppState& app) {
    app.ansiEsc = false;
    app.ansiCsi = false;
    app.ansiOsc = false;
    app.ansiLen = 0;
    app.ansiBuf[0] = '\0';
}

static int ansiParam(const char* s, int defVal) {
    if (!s || !*s) return defVal;
    int v = atoi(s);
    return v;
}

static void applySgr(AppState& app, const char* params) {
    // Parse semicolon-separated SGR params
    if (!params || params[0] == '\0') {
        app.termCurFg = 7; app.termCurBg = 0; app.sgrBold = false; app.sgrDim = false; app.sgrInverse = false; return;
    }
    const char* p = params;
    while (*p) {
        int val = atoi(p);
        if (val == 0) { app.termCurFg = 7; app.termCurBg = 0; app.sgrBold = false; app.sgrDim = false; app.sgrInverse = false; }
        else if (val == 1) { app.sgrBold = true; }
        else if (val == 2) { app.sgrDim = true; }
        else if (val == 7) { app.sgrInverse = true; }
        else if (val == 22) { app.sgrBold = false; app.sgrDim = false; }
        else if (val == 27) { app.sgrInverse = false; }
        else if (val >= 30 && val <= 37) { app.termCurFg = (uint8_t)(val - 30); }
        else if (val == 39) { app.termCurFg = 7; }
        else if (val >= 40 && val <= 47) { app.termCurBg = (uint8_t)(val - 40); }
        else if (val == 49) { app.termCurBg = 0; }
        else if (val >= 90 && val <= 97) { app.termCurFg = (uint8_t)(val - 90 + 8); }
        else if (val >= 100 && val <= 107) { app.termCurBg = (uint8_t)(val - 100 + 8); }
        // skip to next ';'
        const char* semi = strchr(p, ';');
        if (!semi) break;
        p = semi + 1;
    }
}

static void handleCsi(AppState& app, char cmd) {
    // Parse up to 2 params (simple parser)
    int p1 = 0, p2 = 0;
    bool hasP1 = false, hasP2 = false;
    bool priv = false;
    const char* pb = app.ansiBuf;
    if (pb[0] == '?') { priv = true; pb++; }
    if (*pb) {
        hasP1 = true;
        p1 = atoi(pb);
        const char* semi = strchr(pb, ';');
        if (semi) { hasP2 = true; p2 = atoi(semi + 1); }
    }
    int n1 = (hasP1 && p1 > 0) ? p1 : 1;
    int n2 = (hasP2 && p2 > 0) ? p2 : 1;

    int activeTop = TERM_SCROLLBACK;
    int activeBottom = TERM_SCROLLBACK + app.termRows - 1;

    // Private modes (DEC)
    if (priv) {
        auto doAlt = [&]() {
            // Basic alt-screen behavior (no second buffer to save RAM):
            // clear visible screen and home cursor. Good enough for many TUIs.
            int top = TERM_SCROLLBACK;
            for (int r = 0; r < TERM_MAX_ROWS; ++r) {
                TermLine& l = lineAt(app, top + r);
                for (int c = 0; c < TERM_MAX_COLS; ++c) {
                    l.cells[c].ch = ' ';
                    l.cells[c].fg = packFg(app.termCurFg, app.sgrBold, app.sgrDim);
                    l.cells[c].bg = app.termCurBg;
                }
            }
            app.termCursorRow = TERM_SCROLLBACK;
            app.termCursorCol = 0;
            app.termScrollTop = 0;
            app.termScrollBottom = -1;
            app.termWrapPending = false;
            markAllRowsDirty(app);
        };
        if (cmd == 'h' || cmd == 'l') {
            bool set = (cmd == 'h');
            // p1/p2 can include multiple modes; handle the common ones.
            int modes[4] = { p1, p2, 0, 0 };
            for (int i = 0; i < 4; ++i) {
                int m = modes[i];
                if (m == 25) { app.termCursorVisible = set; markRowDirty(app, app.termCursorRow); }
                else if (m == 7) { app.termAutowrap = set; }
                else if (m == 1049 || m == 47 || m == 1047) { doAlt(); }
            }
            return;
        }
        return;
    }

    switch (cmd) {
        case 'A': // CUU
            app.termWrapPending = false;
            app.termCursorRow -= n1;
            if (app.termCursorRow < activeTop) app.termCursorRow = activeTop;
            break;
        case 'B': // CUD
            app.termWrapPending = false;
            app.termCursorRow += n1;
            if (app.termCursorRow > activeBottom) app.termCursorRow = activeBottom;
            break;
        case 'C': // CUF
            app.termWrapPending = false;
            app.termCursorCol += n1;
            if (app.termCursorCol >= app.termCols) app.termCursorCol = app.termCols - 1;
            break;
        case 'D': // CUB
            app.termWrapPending = false;
            app.termCursorCol -= n1;
            if (app.termCursorCol < 0) app.termCursorCol = 0;
            break;
        case 'E': // CNL
            app.termWrapPending = false;
            app.termCursorRow += n1; app.termCursorCol = 0;
            if (app.termCursorRow > activeBottom) app.termCursorRow = activeBottom;
            break;
        case 'F': // CPL
            app.termWrapPending = false;
            app.termCursorRow -= n1; app.termCursorCol = 0;
            if (app.termCursorRow < activeTop) app.termCursorRow = activeTop;
            break;
        case 'G': // CHA
            app.termWrapPending = false;
            app.termCursorCol = (hasP1 ? p1 - 1 : 0);
            if (app.termCursorCol < 0) app.termCursorCol = 0;
            if (app.termCursorCol >= app.termCols) app.termCursorCol = app.termCols - 1;
            break;
        case 'H':
        case 'f': { // CUP
            app.termWrapPending = false;
            int row = (hasP1 && p1 > 0) ? p1 - 1 : 0;
            int col = (hasP2 && p2 > 0) ? p2 - 1 : 0;
            if (row < 0) row = 0; if (row >= app.termRows) row = app.termRows - 1;
            if (col < 0) col = 0; if (col >= app.termCols) col = app.termCols - 1;
            app.termCursorRow = activeTop + row;
            app.termCursorCol = col;
            break;
        }
        case 'J': { // ED
            app.termWrapPending = false;
            int mode = hasP1 ? p1 : 0;
            if (mode == 2) {
                // clear visible screen
                for (int r = 0; r < app.termRows; ++r) clearLine(app, activeTop + r, 0, app.termCols);
            } else if (mode == 0) {
                clearLine(app, app.termCursorRow, app.termCursorCol, app.termCols);
                for (int r = app.termCursorRow + 1; r <= activeBottom; ++r) clearLine(app, r, 0, app.termCols);
            } else if (mode == 1) {
                for (int r = activeTop; r < app.termCursorRow; ++r) clearLine(app, r, 0, app.termCols);
                clearLine(app, app.termCursorRow, 0, app.termCursorCol + 1);
            }
            app.termDirty = true;
            break;
        }
        case 'K': { // EL
            app.termWrapPending = false;
            int mode = hasP1 ? p1 : 0;
            if (mode == 0) clearLine(app, app.termCursorRow, app.termCursorCol, app.termCols);
            else if (mode == 1) clearLine(app, app.termCursorRow, 0, app.termCursorCol + 1);
            else if (mode == 2) clearLine(app, app.termCursorRow, 0, app.termCols);
            app.termDirty = true;
            break;
        }
        case 'X': { // ECH - erase chars
            app.termWrapPending = false;
            int n = n1;
            int from = app.termCursorCol;
            int to = from + n;
            if (to > app.termCols) to = app.termCols;
            clearLine(app, app.termCursorRow, from, to);
            app.termDirty = true;
            break;
        }
        case 'c': { // DA - device attributes (reply minimal VT100)
            // We can't directly send from terminal parser; ignore safely.
            break;
        }
        case 'n': // DSR - device status report (ignored; would need response channel)
            break;
        case 'P': { // DCH - delete chars (shift left)
            int n = n1;
            TermLine& l = lineAt(app, app.termCursorRow);
            for (int c = app.termCursorCol; c < app.termCols; ++c) {
                int src = c + n;
                if (src < app.termCols) l.cells[c] = l.cells[src];
                else { l.cells[c].ch = ' '; l.cells[c].fg = packFg(app.termCurFg, app.sgrBold, app.sgrDim); l.cells[c].bg = app.termCurBg; }
            }
            markRowDirty(app, app.termCursorRow);
            break;
        }
        case '@': { // ICH - insert chars (shift right)
            int n = n1;
            TermLine& l = lineAt(app, app.termCursorRow);
            for (int c = app.termCols - 1; c >= app.termCursorCol; --c) {
                int dstSrc = c - n;
                if (dstSrc >= app.termCursorCol) l.cells[c] = l.cells[dstSrc];
                else { l.cells[c].ch = ' '; l.cells[c].fg = packFg(app.termCurFg, app.sgrBold, app.sgrDim); l.cells[c].bg = app.termCurBg; }
            }
            markRowDirty(app, app.termCursorRow);
            break;
        }
        case 'L': { // IL - insert lines at cursor row (within scroll region)
            app.termWrapPending = false;
            int n = n1;
            int top = app.termCursorRow;
            int bottom = scrollBottomAbs(app);
            if (top < scrollTopAbs(app) || top > bottom) break;
            for (int i = bottom; i >= top + n; --i) {
                app.termLines[i] = app.termLines[i - n];
            }
            for (int i = top; i < top + n && i <= bottom; ++i) {
                clearLine(app, i, 0, app.termCols);
            }
            for (int r = top; r <= bottom; ++r) markRowDirty(app, r);
            break;
        }
        case 'M': { // DL - delete lines at cursor row (within scroll region)
            app.termWrapPending = false;
            int n = n1;
            int top = app.termCursorRow;
            int bottom = scrollBottomAbs(app);
            if (top < scrollTopAbs(app) || top > bottom) break;
            for (int i = top; i <= bottom - n; ++i) {
                app.termLines[i] = app.termLines[i + n];
            }
            for (int i = bottom - n + 1; i <= bottom; ++i) {
                if (i >= top) clearLine(app, i, 0, app.termCols);
            }
            for (int r = top; r <= bottom; ++r) markRowDirty(app, r);
            break;
        }
        case 's': // SCP
            app.termSavedRow = app.termCursorRow;
            app.termSavedCol = app.termCursorCol;
            app.termCursorSaved = true;
            break;
        case 'u': // RCP
            if (app.termCursorSaved) {
                app.termCursorRow = app.termSavedRow;
                app.termCursorCol = app.termSavedCol;
            }
            break;
        case 'm':
            applySgr(app, app.ansiBuf);
            break;
        case 'r': { // DECSTBM scroll region
            app.termWrapPending = false;
            int top = (hasP1 && p1 > 0) ? (p1 - 1) : 0;
            int bottom = (hasP2 && p2 > 0) ? (p2 - 1) : (app.termRows - 1);
            if (top < 0) top = 0;
            if (bottom >= app.termRows) bottom = app.termRows - 1;
            if (top >= bottom) { top = 0; bottom = app.termRows - 1; }
            app.termScrollTop = top;
            app.termScrollBottom = bottom;
            app.termCursorRow = TERM_SCROLLBACK + top;
            app.termCursorCol = 0;
            break;
        }
        case 'S': // SU - scroll up
            scrollRegionUp(app, n1);
            break;
        case 'T': // SD - scroll down
            scrollRegionDown(app, n1);
            break;
        case 'd': { // VPA
            app.termWrapPending = false;
            int row = (hasP1 && p1 > 0) ? p1 - 1 : 0;
            if (row < 0) row = 0; if (row >= app.termRows) row = app.termRows - 1;
            app.termCursorRow = activeTop + row;
            break;
        }
        default:
            // ignore unsupported CSI
            break;
    }
}

static void termPutChar(AppState& app, char c) {
    unsigned char uc = (unsigned char)c;

    if (app.ansiOsc) {
        // Consume until BEL or ESC backslash
        if (uc == 0x07 || (app.ansiEsc && c == '\\')) {
            resetAnsi(app);
        } else if (c == 0x1b) {
            app.ansiEsc = true; // maybe ESC backslash
        } else {
            app.ansiEsc = false;
            // ignore OSC payload
        }
        return;
    }

    if (app.ansiEsc) {
        if (app.ansiCsi) {
            if (uc >= 0x40 && uc <= 0x7E) {
                handleCsi(app, (char)uc);
                resetAnsi(app);
            } else {
                if (app.ansiLen + 1 < sizeof(app.ansiBuf)) {
                    app.ansiBuf[app.ansiLen++] = (char)uc;
                    app.ansiBuf[app.ansiLen] = '\0';
                } else {
                    resetAnsi(app);
                }
            }
            return;
        } else {
            if (c == '[') {
                app.ansiCsi = true;
                app.ansiLen = 0;
                app.ansiBuf[0] = '\0';
                return;
            } else if (c == ']') {
                app.ansiOsc = true;
                app.ansiCsi = false;
                app.ansiEsc = false;
                return;
            } else if (c == '7') { // DECSC
                app.termSavedRow = app.termCursorRow;
                app.termSavedCol = app.termCursorCol;
                app.termCursorSaved = true;
                resetAnsi(app);
                return;
            } else if (c == '8') { // DECRC
                if (app.termCursorSaved) { app.termCursorRow = app.termSavedRow; app.termCursorCol = app.termSavedCol; }
                resetAnsi(app);
                return;
            } else {
                // unsupported escape
                resetAnsi(app);
                // fall through
            }
        }
    }

    if (c == 0x1b) {
        app.ansiEsc = true;
        app.ansiCsi = false;
        app.ansiOsc = false;
        app.ansiLen = 0;
        app.ansiBuf[0] = '\0';
        return;
    }

    // ESC c = RIS (reset init): full terminal reset, including cursor/scroll/wrap.
    if (app.ansiEsc && c == 'c') {
        app.ansiEsc = false;
        app.ansiCsi = false;
        app.ansiOsc = false;
        app.ansiLen = 0;
        app.ansiBuf[0] = '\0';
        termClear(app);
        return;
    }

    // ESC 8 = DECRC (restore cursor) handled above; ESC 7 = DECSC too.
    if (app.ansiEsc && c == '7') {
        app.ansiEsc = false;
        app.ansiCsi = false;
        app.ansiOsc = false;
        app.ansiLen = 0;
        app.ansiBuf[0] = '\0';
        return;
    }

    switch (c) {
        case '\r':
            app.termCursorCol = 0;
            app.termWrapPending = false;
            break;
        case '\n':
            app.termWrapPending = false;
            termNewLine(app);
            break;
        case '\b':
        case 0x7f:
            if (app.termWrapPending) {
                app.termWrapPending = false;
            } else if (app.termCursorCol > 0) {
                app.termCursorCol--;
            }
            {
                TermLine& l = lineAt(app, app.termCursorRow);
                l.cells[app.termCursorCol].ch = ' ';
                l.cells[app.termCursorCol].fg = packFg(app.termCurFg, app.sgrBold, app.sgrDim);
                l.cells[app.termCursorCol].bg = app.termCurBg;
                markRowDirty(app, app.termCursorRow);
                app.termDirty = true;
            }
            break;
        case '\t': {
            app.termWrapPending = false;
            int next = ((app.termCursorCol / 4) + 1) * 4;
            while (app.termCursorCol < next && app.termCursorCol < app.termCols) {
                putGlyph(app, ' ');
            }
            app.termWrapPending = false; // don't keep pending wrap after tab expansion
            break;
        }
        default:
            if (uc >= 32 && uc <= 126) {
                putGlyph(app, c);
            }
            // ignore other control chars
            break;
    }
}

void termInit(AppState& app) {
    app.termFontSize = TERM_DEFAULT_FONT;
    termSetFont(app, app.termFontSize);
    termClear(app);
}

void termSetFont(AppState& app, uint8_t fontSize) {
    if (fontSize < 1) fontSize = 1;
    if (fontSize > 2) fontSize = 2;
    app.termFontSize = fontSize;
    // Font 1: 6x8, Font 2: 12x16 on M5GFX default font
    int charW = (fontSize == 2) ? 12 : 6;
    int charH = (fontSize == 2) ? 16 : 8;
    app.termCols = SCREEN_W / charW;
    app.termRows = (SCREEN_H - STATUS_BAR_H) / charH;
    if (app.termCols > TERM_MAX_COLS) app.termCols = TERM_MAX_COLS;
    if (app.termRows > TERM_MAX_ROWS) app.termRows = TERM_MAX_ROWS;
    app.termTotalLines = TERM_SCROLLBACK + app.termRows;
    app.termViewTop = TERM_SCROLLBACK;
    app.termCursorRow = TERM_SCROLLBACK;
    app.termCursorCol = 0;
    app.termPrevCursorRow = -1;
    app.termPrevCursorCol = -1;
    app.termScrollTop = 0;
    app.termScrollBottom = -1;
    app.termAutowrap = true;
    app.termWrapPending = false;
    markAllRowsDirty(app);
}

void termClear(AppState& app) {
    for (int r = 0; r < TERM_SCROLLBACK + TERM_MAX_ROWS; ++r) {
        for (int c = 0; c < TERM_MAX_COLS; ++c) {
            app.termLines[r].cells[c].ch = ' ';
            app.termLines[r].cells[c].fg = packFg(7, false, false);
            app.termLines[r].cells[c].bg = 0;
        }
    }
    app.termCursorRow = TERM_SCROLLBACK;
    app.termCursorCol = 0;
    app.termViewTop = TERM_SCROLLBACK;
    app.termCurFg = 7;
    app.termCurBg = 0;
    app.sgrBold = false;
    app.sgrDim = false;
    app.sgrInverse = false;
    app.termCursorVisible = true;
    app.termScrollTop = 0;
    app.termScrollBottom = -1;
    app.termAutowrap = true;
    app.termWrapPending = false;
    app.termFollowing = true;
    resetAnsi(app);
    app.termPrevCursorRow = -1;
    app.termPrevCursorCol = -1;
    markAllRowsDirty(app);
}

void termWrite(AppState& app, const char* data, size_t len) {
    for (size_t i = 0; i < len; ++i) termPutChar(app, data[i]);
    if (app.termFollowing) {
        int newTop = TERM_SCROLLBACK;
        if (newTop != app.termViewTop) {
            app.termViewTop = newTop;
            markAllRowsDirty(app);
        }
    }
    app.termDirty = true;
}

void termAppendLine(AppState& app, const char* line, uint8_t fg) {
    uint8_t prevFg = app.termCurFg;
    app.termCurFg = fg;
    if (line) {
        for (const char* p = line; *p; ++p) termPutChar(app, *p);
    }
    termPutChar(app, '\n');
    app.termCurFg = prevFg;
    if (app.termFollowing) app.termViewTop = TERM_SCROLLBACK;
    app.termDirty = true;
}

void termScrollView(AppState& app, int deltaLines) {
    // Scroll view over the scrollback region. View shows [termViewTop, termViewTop+termRows)
    // Valid range for top: 0 .. TERM_SCROLLBACK
    int top = app.termViewTop + deltaLines;
    if (top < 0) top = 0;
    if (top > TERM_SCROLLBACK) top = TERM_SCROLLBACK;
    if (top != app.termViewTop) {
        app.termViewTop = top;
        markAllRowsDirty(app);
    }
    app.termFollowing = (app.termViewTop == TERM_SCROLLBACK);
    app.termDirty = true;
}

void termScrollToBottom(AppState& app) {
    if (app.termViewTop != TERM_SCROLLBACK) {
        app.termViewTop = TERM_SCROLLBACK;
        markAllRowsDirty(app);
    }
    app.termFollowing = true;
    app.termDirty = true;
}

bool termCanScrollUp(const AppState& app) { return app.termViewTop > 0; }
bool termCanScrollDown(const AppState& app) { return app.termViewTop < TERM_SCROLLBACK; }

void termRender(AppState& app) {
    if (!app.termDirty) return;

    // Throttle renders to avoid visible flicker/tearing on rapid output
    uint32_t now = millis();
    if (app.termLastRenderMs != 0 && (uint32_t)(now - app.termLastRenderMs) < 33) return;

    int charW = (app.termFontSize == 2) ? 12 : 6;
    int charH = (app.termFontSize == 2) ? 16 : 8;

    // If cursor moved, redraw old and new cursor rows
    if (app.termPrevCursorRow != app.termCursorRow || app.termPrevCursorCol != app.termCursorCol) {
        markRowDirty(app, app.termPrevCursorRow);
        markRowDirty(app, app.termCursorRow);
    }

    M5Cardputer.Display.startWrite();
    M5Cardputer.Display.setTextSize(app.termFontSize);

    bool full = app.termFullRedraw;
    if (full) {
        M5Cardputer.Display.fillRect(0, STATUS_BAR_H, SCREEN_W, SCREEN_H - STATUS_BAR_H, COL_BG);
    }

    for (int r = 0; r < app.termRows; ++r) {
        if (!full && !app.termRowDirty[r]) continue;
        int absRow = app.termViewTop + r;
        const TermLine& l = lineAtConst(app, absRow);
        int y = STATUS_BAR_H + r * charH;

        // Row background baseline
        if (!full) {
            M5Cardputer.Display.fillRect(0, y, SCREEN_W, charH, COL_BG);
        }

        // Render in chunks where packed fg/bg stays the same
        int c = 0;
        while (c < app.termCols) {
            uint8_t fgPacked = l.cells[c].fg;
            uint8_t bgIdx = l.cells[c].bg;
            int start = c;
            char chunk[TERM_MAX_COLS + 1];
            int n = 0;
            while (c < app.termCols && l.cells[c].fg == fgPacked && l.cells[c].bg == bgIdx) {
                chunk[n++] = l.cells[c].ch;
                c++;
            }
            chunk[n] = '\0';
            uint16_t fg = ansiColor(fgColor(fgPacked), fgBold(fgPacked), fgDim(fgPacked));
            uint16_t bg = (bgIdx == 0) ? COL_BG : ansiColor(bgIdx, false, false);
            // Draw background for this chunk if non-default
            if (bg != COL_BG) {
                M5Cardputer.Display.fillRect(start * charW, y, (c - start) * charW, charH, bg);
            }
            M5Cardputer.Display.setTextColor(fg, bg);
            M5Cardputer.Display.setCursor(start * charW, y);
            M5Cardputer.Display.print(chunk);
        }
        app.termRowDirty[r] = false;
    }

    // Cursor (only when following bottom / visible). Blink to make input position obvious.
    int cursorVisibleRow = app.termCursorRow - app.termViewTop;
    bool cursorBlinkOn = ((millis() / 500) % 2) == 0;
    if (app.termCursorVisible && app.termFollowing && cursorVisibleRow >= 0 && cursorVisibleRow < app.termRows && cursorBlinkOn) {
        int cx = app.termCursorCol * charW;
        int cy = STATUS_BAR_H + cursorVisibleRow * charH + (charH - 2);
        M5Cardputer.Display.fillRect(cx, cy, charW, 2, COL_ACCENT);
    }

    // Scroll indicator
    M5Cardputer.Display.fillRect(SCREEN_W - 10, STATUS_BAR_H, 10, 10, COL_BAR_BG);
    if (!app.termFollowing) {
        M5Cardputer.Display.setTextColor(COL_WARN, COL_BAR_BG);
        M5Cardputer.Display.setCursor(SCREEN_W - 8, STATUS_BAR_H + 1);
        M5Cardputer.Display.print("^");
    }

    M5Cardputer.Display.endWrite();

    app.termPrevCursorRow = app.termCursorRow;
    app.termPrevCursorCol = app.termCursorCol;
    app.termFullRedraw = false;
    app.termDirty = false;
    app.termLastRenderMs = now;
}
