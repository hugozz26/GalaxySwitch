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
#if defined(ATMOSPHERE_BOARD_QUALCOMM_SM8250)
#include <mesosphere/kern_screen_console.hpp>
extern "C" void MesospherePollHardwareTimer();
#endif

namespace ams::kern::svc {

    /* =============================    Common    ============================= */

    namespace {

        #if defined(MESOSPHERE_BUILD_FOR_DEBUGGING) && !defined(ATMOSPHERE_BOARD_QUALCOMM_SM8250)
        void PrintBreak(ams::svc::BreakReason break_reason) {
            /* Print that break was called. */
            MESOSPHERE_RELEASE_LOG("[PANIC] %s: svc::Break(%d) called, pid=%ld, tid=%ld\n", GetCurrentProcessPointer() != nullptr ? GetCurrentProcess().GetName() : "?", static_cast<s32>(break_reason), GetCurrentProcessPointer() != nullptr ? GetCurrentProcess().GetId() : 0, GetCurrentThreadPointer() != nullptr ? GetCurrentThread().GetId() : 0);

            #if defined(ATMOSPHERE_BOARD_QUALCOMM_SM8250)
            auto *thread = GetCurrentThreadPointer();
            if (thread != nullptr) {
                auto *e_ctx = GetExceptionContext(thread);
                if (e_ctx != nullptr) {
                    MESOSPHERE_RELEASE_LOG(" PC=0x%016lx LR=0x%016lx SP=0x%016lx X0=0x%016lx\n", e_ctx->pc - sizeof(u32), e_ctx->x[30], e_ctx->sp, e_ctx->x[0]);
                }
            }
            #else
            /* Print the current thread's registers. */
            KDebug::PrintRegister();

            /* Print a backtrace. */
            KDebug::PrintBacktrace();
            #endif
        }
        #endif

        void Break(ams::svc::BreakReason break_reason, uintptr_t address, size_t size) {
            /* Determine whether the break is only a notification. */
            const bool is_notification = (break_reason & ams::svc::BreakReason_NotificationOnlyFlag) != 0;

            /* If the break isn't a notification, print it. */
            if (!is_notification) {
                #if defined(ATMOSPHERE_BOARD_QUALCOMM_SM8250)
                KProcess *proc = GetCurrentProcessPointer();
                const char *proc_name = (proc != nullptr) ? proc->GetName() : "?";
                const u64 pid = (proc != nullptr) ? proc->GetId() : 0;
                const u64 prog_id = (proc != nullptr) ? proc->GetProgramId() : 0;

                debug::ClearLogTerminalBox();
                debug::ScreenConsolePrintf(0xFFFF2222, "[BREAK] %s (PID %ld, 0x%016lx)\n", proc_name, pid, prog_id);
                debug::ScreenConsolePrintf(0xFFFF5555, "Reason=%d  Addr=0x%lx  Size=0x%lx\n",
                    static_cast<s32>(break_reason), static_cast<unsigned long>(address), static_cast<unsigned long>(size));

                auto *thread = GetCurrentThreadPointer();
                if (thread != nullptr) {
                    auto *e_ctx = GetExceptionContext(thread);
                    if (e_ctx != nullptr) {
                        const uintptr_t pc = e_ctx->pc - sizeof(u32);
                        const uintptr_t lr = e_ctx->x[30];
                        const uintptr_t sp = e_ctx->sp;
                        const uintptr_t base = pc & ~0x1FFFFFULL;
                        debug::ScreenConsolePrintf(0xFFFFFF00, "PC: 0x%016lx (+0x%lx)\n", static_cast<unsigned long>(pc), static_cast<unsigned long>(pc - base));
                        debug::ScreenConsolePrintf(0xFFFFFF00, "LR: 0x%016lx (+0x%lx)\n", static_cast<unsigned long>(lr), static_cast<unsigned long>(lr - base));
                        debug::ScreenConsolePrintf(0xFFFFFF00, "SP: 0x%016lx  FP: 0x%016lx\n", static_cast<unsigned long>(sp), static_cast<unsigned long>(e_ctx->x[29]));
                        debug::ScreenConsolePrintf(0xFF55FF55, "X0: 0x%016lx  X1: 0x%016lx\n", static_cast<unsigned long>(e_ctx->x[0]), static_cast<unsigned long>(e_ctx->x[1]));
                        debug::ScreenConsolePrintf(0xFF55FF55, "X8: 0x%016lx  X19: 0x%016lx\n", static_cast<unsigned long>(e_ctx->x[8]), static_cast<unsigned long>(e_ctx->x[19]));

                        char str_buf[64] = {};
                        bool has_printable = false;

                        if (address != 0 && size > 0) {
                            u32 val32 = 0;
                            if (UserspaceAccess::CopyMemoryFromUserAligned32Bit(std::addressof(val32), reinterpret_cast<const void *>(address), sizeof(val32))) {
                                const u32 mod = val32 & 0x1FF;
                                const u32 desc = (val32 >> 9) & 0x1FFF;
                                debug::ScreenConsolePrintf(0xFFFF2222, "VAL@ADDR: 0x%08x (2%03u-%04u, mod=%u, desc=%u)\n", val32, 100 + mod, desc, mod, desc);
                            }
                            UserspaceAccess::CopyMemoryFromUser(str_buf, reinterpret_cast<const void *>(address), sizeof(str_buf) - 1);
                            for (int i = 0; i < 32 && str_buf[i]; ++i) {
                                if (str_buf[i] >= 32 && str_buf[i] < 127) { has_printable = true; break; }
                            }
                            if (has_printable) {
                                debug::ScreenConsolePrintf(0xFF55FFFF, "STR@ADDR: \"%s\"\n", str_buf);
                            }
                        }

                        char alert_buf[128];
                        util::SNPrintf(alert_buf, sizeof(alert_buf), "QLAUNCH BREAK (PID %lu, %s) Reason=%d", static_cast<unsigned long>(pid), proc_name, static_cast<s32>(break_reason));
                        debug::DrawRect(30, 1260, 1020, 185, 0xFF550000);
                        debug::DrawRectOutline(30, 1260, 1020, 185, 4, 0xFFFF3333);
                        debug::DrawText(50, 1275, alert_buf, 0xFFFFFFFF, 2);

                        util::SNPrintf(alert_buf, sizeof(alert_buf), "PC=0x%lx (+0x%lx)  LR=0x%lx (+0x%lx)", static_cast<unsigned long>(pc), static_cast<unsigned long>(pc - base), static_cast<unsigned long>(lr), static_cast<unsigned long>(lr - base));
                        debug::DrawText(50, 1315, alert_buf, 0xFFFFFF00, 2);

                        util::SNPrintf(alert_buf, sizeof(alert_buf), "ADDR=0x%lx SIZE=0x%lx SP=0x%lx", static_cast<unsigned long>(address), static_cast<unsigned long>(size), static_cast<unsigned long>(sp));
                        debug::DrawText(50, 1355, alert_buf, 0xFF00FFFF, 2);

                        /* Walk frame pointers for full backtrace */
                        uintptr_t cur_fp = e_ctx->x[29];
                        uintptr_t bt_rel[2] = {0, 0};
                        debug::ScreenConsolePrintf(0xFF00E5FF, "BACKTRACE (base=0x%lx):\n", static_cast<unsigned long>(base));
                        for (int frame = 0; frame < 10 && cur_fp != 0 && (cur_fp & 0xF) == 0; ++frame) {
                            uintptr_t fp_lr[2] = {0, 0};
                            if (!UserspaceAccess::CopyMemoryFromUserAligned64Bit(fp_lr, reinterpret_cast<const void *>(cur_fp), sizeof(fp_lr))) {
                                break;
                            }
                            uintptr_t next_fp = fp_lr[0];
                            uintptr_t frame_lr = fp_lr[1];
                            const uintptr_t rel = (frame_lr >= base && frame_lr < base + 0x400000ULL) ? (frame_lr - base) : frame_lr;
                            if (frame < 2) bt_rel[frame] = rel;
                            debug::ScreenConsolePrintf(0xFF00E5FF, " #%d: 0x%lx (+0x%lx)\n",
                                frame, static_cast<unsigned long>(frame_lr), static_cast<unsigned long>(rel));
                            if (next_fp <= cur_fp || next_fp > cur_fp + 0x2000) break;
                            cur_fp = next_fp;
                        }

                        if (has_printable) {
                            debug::DrawText(50, 1395, str_buf, 0xFFFF5555, 2);
                        } else {
                            util::SNPrintf(alert_buf, sizeof(alert_buf), "BT0=+0x%lx  BT1=+0x%lx", static_cast<unsigned long>(bt_rel[0]), static_cast<unsigned long>(bt_rel[1]));
                            debug::DrawText(50, 1395, alert_buf, 0xFF00FF80, 2);
                        }
                    }
                }

                if (pid == 96 || prog_id == 0x0100000000000023ULL || pid == 97) {
                    debug::ScreenConsolePrintf(0xFFFF2222, "\n*** AM CRITICAL HALT ***\n");
                    while (true) {
                        __asm__ __volatile__("wfe");
                    }
                }
                #elif defined(MESOSPHERE_BUILD_FOR_DEBUGGING)
                PrintBreak(break_reason);
                #endif
            }

            /* If the current process is attached to debugger, try to notify it. */
            if (GetCurrentProcess().IsAttachedToDebugger()) {
                if (R_SUCCEEDED(KDebug::BreakIfAttached(break_reason, address, size))) {
                    /* If we attached, set the pc to the instruction before the current one and return. */
                    KDebug::SetPreviousProgramCounter();
                    return;
                }
            }

            /* If the break is only a notification, we're done. */
            if (is_notification) {
                return;
            }

            /* Print that break was called. */
            MESOSPHERE_EXCEPTION_LOG("Break() called. ");

            /* Try to enter JIT debug state. */
            if (GetCurrentProcess().EnterJitDebug(ams::svc::DebugEvent_Exception, ams::svc::DebugException_UserBreak, KDebug::GetProgramCounter(GetCurrentThread()), break_reason, address, size)) {
                /* We entered JIT debug, so set the pc to the instruction before the current one and return. */
                KDebug::SetPreviousProgramCounter();
                return;
            }

            /* Exit the current process. */
            GetCurrentProcess().Exit();
        }

    }

    /* =============================    64 ABI    ============================= */

    void Break64(ams::svc::BreakReason break_reason, ams::svc::Address arg, ams::svc::Size size) {
        return Break(break_reason, arg, size);
    }

    /* ============================= 64From32 ABI ============================= */

    void Break64From32(ams::svc::BreakReason break_reason, ams::svc::Address arg, ams::svc::Size size) {
        return Break(break_reason, arg, size);
    }

}
