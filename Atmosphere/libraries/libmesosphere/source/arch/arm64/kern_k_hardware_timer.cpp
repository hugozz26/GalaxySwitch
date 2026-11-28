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

namespace ams::kern {
    extern KThread *g_qlaunch_main_thread;
    #if defined(ATMOSPHERE_BOARD_QUALCOMM_SM8250)
    extern char g_ql_pending_srv[16];
    extern u32  g_ql_pending_handle;
    extern u32  g_ql_pending_dom;
    extern u32  g_ql_pending_cmd;
    #endif
}

namespace ams::kern::arch::arm64 {

    void KHardwareTimer::Initialize() {
        /* Setup the global timer for the core. */
        InitializeGlobalTimer();

        /* Set maximum time. */
        m_maximum_time = static_cast<s64>(std::min<u64>(std::numeric_limits<s64>::max(), cpu::CounterTimerPhysicalTimerCompareValueRegisterAccessor().GetCompareValue()));

        /* Bind the interrupt task for this core. */
        MESOSPHERE_R_ABORT_UNLESS(Kernel::GetInterruptManager().BindHandler(this, KInterruptName_NonSecurePhysicalTimer, GetCurrentCoreId(), KInterruptController::PriorityLevel_Timer, true, true));
    }

    void KHardwareTimer::Finalize() {
        /* Stop the hardware timer. */
        StopTimer();
    }

    void KHardwareTimer::DoTask() {
        /* Handle the interrupt. */
        {
            KScopedSchedulerLock slk;
            KScopedSpinLock lk(this->GetLock());

            /* Disable the timer interrupt while we handle this. */
            DisableInterrupt();
            if (const s64 next_time = this->DoInterruptTaskImpl(GetTick()); 0 < next_time && next_time <= m_maximum_time) {
                /* We have a next time, so we should set the time to interrupt and turn the interrupt on. */
                SetCompareValue(next_time);
                EnableInterrupt();
            }
        }

        /* Clear the timer interrupt. */
        Kernel::GetInterruptManager().ClearInterrupt(KInterruptName_NonSecurePhysicalTimer, GetCurrentCoreId());

        #if defined(ATMOSPHERE_BOARD_QUALCOMM_SM8250)
        {
            static u32 s_probe_count = 0;
            static uintptr_t s_last_pc = 0;
            static u32 s_same_count = 0;
            static bool s_crash_dumped = false;
            if (::ams::kern::g_qlaunch_main_thread != nullptr) {
                if ((++s_probe_count % 100) == 0) {
                    const uintptr_t cur_pc = KDebug::GetProgramCounter(*::ams::kern::g_qlaunch_main_thread);
                    const auto state = ::ams::kern::g_qlaunch_main_thread->GetState();
                    const auto raw_state = ::ams::kern::g_qlaunch_main_thread->GetRawState();
                    auto *proc = ::ams::kern::g_qlaunch_main_thread->GetOwnerProcess();
                    const auto *plr = (proc != nullptr) ? static_cast<const ams::svc::aarch64::ProcessLocalRegion *>(proc->GetProcessLocalRegionHeapAddress()) : nullptr;
                    if (!s_crash_dumped && ((static_cast<int>(raw_state) & 0x40) || (plr != nullptr && plr->exception_info.pc != 0))) {
                        s_crash_dumped = true;
                        if (proc != nullptr) {
                            const uintptr_t entry = GetInteger(proc->GetEntryPoint());
                            if (plr != nullptr) {
                                const uintptr_t orig_pc = plr->exception_info.pc;
                                const uintptr_t orig_lr = plr->exception_info.lr;
                                const uintptr_t orig_far = plr->exception_info.far;
                                const uintptr_t orig_esr = plr->exception_info.esr;
                                const uintptr_t rel_pc = (orig_pc >= entry) ? (orig_pc - entry) : orig_pc;
                                const uintptr_t rel_lr = (orig_lr >= entry) ? (orig_lr - entry) : orig_lr;
                                const u64 ec = (orig_esr >> 26) & 0x3F;

                                char alert_buf[128];
                                util::SNPrintf(alert_buf, sizeof(alert_buf), "QLAUNCH ABORT: Base=0x%lx", static_cast<unsigned long>(entry));
                                debug::DrawRect(30, 1260, 1020, 150, 0xFF550000);
                                debug::DrawRectOutline(30, 1260, 1020, 150, 4, 0xFFFF3333);
                                debug::DrawText(50, 1275, alert_buf, 0xFFFFFFFF, 2);

                                util::SNPrintf(alert_buf, sizeof(alert_buf), "CRASH PC=0x%lx (+0x%lx)", static_cast<unsigned long>(orig_pc), static_cast<unsigned long>(rel_pc));
                                debug::DrawText(50, 1315, alert_buf, 0xFFFFFF00, 2);

                                util::SNPrintf(alert_buf, sizeof(alert_buf), "LR=0x%lx (+0x%lx) FAR=0x%lx EC=0x%x", static_cast<unsigned long>(orig_lr), static_cast<unsigned long>(rel_lr), static_cast<unsigned long>(orig_far), static_cast<unsigned int>(ec));
                                debug::DrawText(50, 1355, alert_buf, 0xFF00FFFF, 2);

                                MESOSPHERE_RELEASE_LOG("[QL_CRASH] orig_pc=0x%lx rel=+0x%lx lr=0x%lx far=0x%lx esr=0x%lx\n",
                                    static_cast<unsigned long>(orig_pc), static_cast<unsigned long>(rel_pc),
                                    static_cast<unsigned long>(orig_lr), static_cast<unsigned long>(orig_far),
                                    static_cast<unsigned long>(orig_esr));
                            }
                        }
                    } else if (!s_crash_dumped) {
                        auto *proc = ::ams::kern::g_qlaunch_main_thread->GetOwnerProcess();
                        if (proc != nullptr) {
                            const uintptr_t entry = GetInteger(proc->GetEntryPoint());
                            const uintptr_t rel_pc = (cur_pc >= entry) ? (cur_pc - entry) : cur_pc;
                            const auto *ectx = GetExceptionContext(::ams::kern::g_qlaunch_main_thread);
                            const uintptr_t lr = (ectx != nullptr) ? ectx->x[30] : 0;
                            const uintptr_t rel_lr = (lr >= entry) ? (lr - entry) : lr;

                            static u32 s_hud_ticks = 0;
                            if (++s_hud_ticks == 30) {
                                char hud_buf[32];
                                util::SNPrintf(hud_buf, sizeof(hud_buf), "Q:+%06lx L:+%06lx",
                                    static_cast<unsigned long>(rel_pc & 0xFFFFFFULL),
                                    static_cast<unsigned long>(rel_lr & 0xFFFFFFULL));
                                debug::DrawRect(582, 8, 448, 40, 0xFF141920);
                                debug::DrawText(588, 12, hud_buf, 0xFF00FF80, 2);
                            }
                        }

                        /* Non-flooding stall detector: updates HUD and prints 1 snapshot per distinct stalled PC */
                        static u32 s_ql_wait_dumps = 0;
                        static uintptr_t s_last_dumped_pc = 0;
                        if (cur_pc != s_last_pc) {
                            s_last_pc = cur_pc;
                            s_same_count = 0;
                        } else if (s_same_count < 12) {
                            s_same_count++;
                            if (s_same_count == 10 || (s_same_count == 12 && cur_pc != s_last_dumped_pc && s_ql_wait_dumps < 4)) {
                                const auto *ectx = GetExceptionContext(::ams::kern::g_qlaunch_main_thread);
                                const uintptr_t lr = (ectx != nullptr) ? ectx->x[30] : 0;
                                const uintptr_t entry = (proc != nullptr) ? GetInteger(proc->GetEntryPoint()) : 0;
                                const uintptr_t rel_lr = (lr >= entry) ? (lr - entry) : lr;
                                const uintptr_t rel_pc = (cur_pc >= entry) ? (cur_pc - entry) : cur_pc;

                                if (s_same_count == 10) {
                                    char hud_buf[32];
                                    util::SNPrintf(hud_buf, sizeof(hud_buf), "Q:+%06lx L:+%06lx",
                                        static_cast<unsigned long>(rel_pc & 0xFFFFFFULL),
                                        static_cast<unsigned long>(rel_lr & 0xFFFFFFULL));
                                    debug::DrawRect(582, 8, 448, 40, 0xFF141920);
                                    debug::DrawText(588, 12, hud_buf, 0xFFFFCC00, 2);
                                } else {
                                    s_last_dumped_pc = cur_pc;
                                    s_ql_wait_dumps++;

                                    MESOSPHERE_RELEASE_LOG("[QL_WAIT] pc=0x%lx (+0x%lx) lr=+0x%lx st=%d svc=0x%02x srv='%s' h=0x%x\n",
                                        static_cast<unsigned long>(cur_pc),
                                        static_cast<unsigned long>(rel_pc),
                                        static_cast<unsigned long>(rel_lr),
                                        static_cast<int>(state),
                                        static_cast<unsigned int>(::ams::kern::g_qlaunch_main_thread->GetSvcId()),
                                        ::ams::kern::g_ql_pending_srv[0] ? ::ams::kern::g_ql_pending_srv : "-",
                                        ::ams::kern::g_ql_pending_handle);

                                    if (proc != nullptr) {
                                        for (auto &t : proc->GetThreadList()) {
                                            const uintptr_t t_pc = KDebug::GetProgramCounter(t);
                                            const uintptr_t rel_t_pc = (t_pc >= entry) ? (t_pc - entry) : t_pc;
                                            const auto *t_ectx = GetExceptionContext(std::addressof(t));
                                            const uintptr_t t_lr = (t_ectx != nullptr) ? t_ectx->x[30] : 0;
                                            const uintptr_t rel_t_lr = (t_lr >= entry) ? (t_lr - entry) : t_lr;
                                            MESOSPHERE_RELEASE_LOG("  [THR] id=%lu prio=%d st=%d svc=0x%02x pc=+0x%lx lr=+0x%lx\n",
                                                t.GetId(), t.GetPriority(), static_cast<int>(t.GetState()),
                                                static_cast<unsigned int>(t.GetSvcId()),
                                                static_cast<unsigned long>(rel_t_pc),
                                                static_cast<unsigned long>(rel_t_lr));
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
        #endif
    }

}

extern "C" void MesospherePollHardwareTimer() {
    ams::kern::Kernel::GetHardwareTimer().DoTask();
}


