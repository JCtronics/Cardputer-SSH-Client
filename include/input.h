#pragma once

#include <Arduino.h>
#include <M5Cardputer.h>

// Normalized key events for UI/terminal.
enum class KeyKind : uint8_t {
    None,
    Char,       // printable, stored in ch
    Enter,
    Backspace,
    Tab,
    Esc,
    Up,
    Down,
    Left,
    Right,
    Del,
    Ctrl        // ctrl + ch (e.g. 'c')
};

struct KeyEvent {
    KeyKind kind = KeyKind::None;
    char ch = 0;      // for Char or Ctrl
    bool ctrl = false;
    bool fn = false;
    bool shift = false;
};

bool inputPoll(KeyEvent& out);
String inputTextPrompt(const char* title, const String& initial = "", bool masked = false, size_t maxLen = 64);
