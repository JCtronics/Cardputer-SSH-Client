#pragma once

#include "app_state.h"

void termInit(AppState& app);
void termSetFont(AppState& app, uint8_t fontSize);
void termClear(AppState& app);
void termWrite(AppState& app, const char* data, size_t len);
void termAppendLine(AppState& app, const char* line, uint8_t fg = 7);
void termRender(AppState& app);
void termScrollView(AppState& app, int deltaLines); // negative = up (scrollback)
void termScrollToBottom(AppState& app);
bool termCanScrollUp(const AppState& app);
bool termCanScrollDown(const AppState& app);
