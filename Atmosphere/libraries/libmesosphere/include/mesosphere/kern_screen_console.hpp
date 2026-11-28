/*
 * kern_screen_console.hpp
 * On-Screen Framebuffer Text Console Logger for Mesosphere (SM8250 Port)
 */

#pragma once

#include <mesosphere/kern_common.hpp>

namespace ams::kern::debug {

    void ScreenConsoleInit();
    void ScreenConsoleClear(u32 bg_color);
    inline void ScreenConsoleClear() { ScreenConsoleClear(0xFF0A0E14); }
    void ScreenConsolePrint(const char *str, u32 color);
    inline void ScreenConsolePrint(const char *str) { ScreenConsolePrint(str, 0xFF00FFFF); }
    void ScreenConsolePrintf(u32 color, const char *fmt, ...);
    void DrawColorBar(int y, u32 color, int height);
    inline void DrawColorBar(int y, u32 color) { DrawColorBar(y, color, 30); }
    void RenderHomeMenuUI();
    void ScreenConsolePause(bool pause);
    void ClearLogTerminalBox();
    void DrawRect(int x, int y, int w, int h, u32 color);
    void DrawRectOutline(int x, int y, int w, int h, int thickness, u32 color);
    void DrawCircle(int cx, int cy, int radius, u32 color);
    void DrawCircleOutline(int cx, int cy, int radius, int thickness, u32 color);
    void DrawText(int px, int py, const char *str, u32 color, int scale = 2);

    void DrawPixelLandscape(int lx, int ly, u32 color);
    void DrawRectLandscape(int lx, int ly, int w, int h, u32 color);
    void DrawRectOutlineLandscape(int lx, int ly, int w, int h, int thickness, u32 color);
    void DrawRoundRectLandscape(int lx, int ly, int w, int h, int r, u32 color);
    void DrawRoundRectOutlineLandscape(int lx, int ly, int w, int h, int r, int thickness, u32 color);
    void DrawCircleLandscape(int lcx, int lcy, int radius, u32 color);
    void DrawCircleOutlineLandscape(int lcx, int lcy, int radius, int thickness, u32 color);
    void DrawTextLandscape(int lpx, int lpy, const char *str, u32 color, int scale = 2);

}
