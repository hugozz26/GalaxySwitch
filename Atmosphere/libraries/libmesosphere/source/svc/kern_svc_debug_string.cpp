/*
 * Copyright (c) Atmosphère-NX
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms and conditions of the GNU General Public License,
 * version 2, as published by the Free Software Foundation.
 *
 * This program is distributed in the hope it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License for
 * more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */
#include <mesosphere.hpp>
#include <mesosphere/kern_screen_console.hpp>

namespace ams::kern::svc {

    /* =============================    Common    ============================= */

    namespace {

        Result OutputDebugString(KUserPointer<const char *> debug_str, size_t len) {
            /* Succeed immediately if there's nothing to output. */
            R_SUCCEED_IF(len == 0);

            /* Directly copy user string and print to on-screen console */
            char buf[256];
            size_t print_len = std::min(len, sizeof(buf) - 1);
            for (size_t i = 0; i < print_len; ++i) {
                char c;
                if (R_SUCCEEDED(debug_str.CopyArrayElementTo(std::addressof(c), i))) {
                    buf[i] = c;
                } else {
                    buf[i] = '?';
                }
            }
            buf[print_len] = '\0';

            /* Check if CLEAR_TERMINAL is requested to clear bottom live terminal pane without pausing */
            {
                constexpr const char target_clear[] = "CLEAR_TERMINAL";
                constexpr size_t target_clear_len = sizeof(target_clear) - 1;
                if (print_len >= target_clear_len) {
                    for (size_t i = 0; i <= print_len - target_clear_len; ++i) {
                        bool match = true;
                        for (size_t j = 0; j < target_clear_len; ++j) {
                            if (buf[i + j] != target_clear[j]) {
                                match = false;
                                break;
                            }
                        }
                        if (match) {
                            debug::ClearLogTerminalBox();
                            R_SUCCEED();
                        }
                    }
                }
            }

            /* Check if [STATUS_HUD] is requested to render persistent diagnostic text in top-right header bar (Y=5..48) */
            {
                constexpr const char target_hud[] = "[STATUS_HUD]";
                constexpr size_t target_hud_len = sizeof(target_hud) - 1;
                if (print_len >= target_hud_len) {
                    for (size_t i = 0; i <= print_len - target_hud_len; ++i) {
                        bool match = true;
                        for (size_t j = 0; j < target_hud_len; ++j) {
                            if (buf[i + j] != target_hud[j]) {
                                match = false;
                                break;
                            }
                        }
                        if (match) {
                            const char *hud_text = buf + i + target_hud_len;
                            while (*hud_text == ' ') hud_text++;
                            char clean_text[25];
                            size_t k = 0;
                            while (hud_text[k] && hud_text[k] != '\r' && hud_text[k] != '\n' && k < sizeof(clean_text) - 1) {
                                clean_text[k] = hud_text[k];
                                k++;
                            }
                            clean_text[k] = '\0';
                            debug::DrawRect(580, 6, 452, 44, 0xFF141920);
                            debug::DrawRectOutline(580, 6, 452, 44, 2, 0xFF00E5FF);
                            debug::DrawText(588, 12, clean_text, 0xFF00FF80, 2);
                            R_SUCCEED();
                        }
                    }
                }
            }

            /* Print directly to screen with process name tag at the start of each line */
            static bool s_at_line_start = true;
            KProcess *cur_proc = GetCurrentProcessPointer();
            const char *proc_name = (cur_proc != nullptr) ? cur_proc->GetName() : "proc";

            for (size_t i = 0; i < print_len; ++i) {
                if (s_at_line_start) {
                    debug::ScreenConsolePrintf(0xFFFFFF00, "[SVC:%s] ", proc_name);
                    s_at_line_start = false;
                }
                char c = buf[i];
                char single_str[2] = { c, '\0' };
                debug::ScreenConsolePrint(single_str, 0xFFFFFFFF);
                if (c == '\n') {
                    s_at_line_start = true;
                }
            }

            R_SUCCEED();
        }

    }

    /* =============================    64 ABI    ============================= */

    Result OutputDebugString64(KUserPointer<const char *> debug_str, ams::svc::Size len) {
        R_RETURN(OutputDebugString(debug_str, len));
    }

    /* ============================= 64From32 ABI ============================= */

    Result OutputDebugString64From32(KUserPointer<const char *> debug_str, ams::svc::Size len) {
        R_RETURN(OutputDebugString(debug_str, len));
    }

}
