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

namespace ams::kern::svc {

    /* =============================    Common    ============================= */

    namespace {

        #if defined(ATMOSPHERE_BOARD_QUALCOMM_SM8250)
        ALWAYS_INLINE bool IsSettingsProcess() {
            if (GetCurrentProcessPointer() == nullptr) {
                return false;
            }
            if (GetCurrentProcess().GetId() == 83) {
                return true;
            }
            const char *name = GetCurrentProcess().GetName();
            if (name == nullptr) {
                return false;
            }
            return name[0] == 's' && name[1] == 'e' && name[2] == 't' && name[3] == 't' && name[4] == 'i' && name[5] == 'n' && name[6] == 'g' && name[7] == 's';
        }
        #endif

        Result CloseHandle(ams::svc::Handle handle) {
            #if defined(ATMOSPHERE_BOARD_QUALCOMM_SM8250)
            const bool is_settings = IsSettingsProcess();
            if (is_settings) {
                MESOSPHERE_RELEASE_LOG("[MESO:settings] CloseHandle(0x%x)\n", handle);
            }
            {
                const auto &proc = GetCurrentProcess();
                if (proc.GetId() == 97) {
                    MESOSPHERE_RELEASE_LOG("[%s:HANDLE] CloseHandle(0x%x)\n", proc.GetName(), handle);
                }
            }
            #endif
            /* Remove the handle. */
            const bool removed = GetCurrentProcess().GetHandleTable().Remove(handle);
            #if defined(ATMOSPHERE_BOARD_QUALCOMM_SM8250)
            if (is_settings) {
                if (!removed) {
                    MESOSPHERE_RELEASE_LOG("[MESO:settings] CloseHandle(0x%x) FAILED!\n", handle);
                } else {
                    MESOSPHERE_RELEASE_LOG("[MESO:settings] CloseHandle(0x%x) OK\n", handle);
                }
            }
            #endif
            R_UNLESS(removed, svc::ResultInvalidHandle());
            R_SUCCEED();
        }

        Result ResetSignal(ams::svc::Handle handle) {
            /* Get the current handle table. */
            auto &handle_table = GetCurrentProcess().GetHandleTable();

            /* Try to reset as readable event. */
            {
                KScopedAutoObject readable_event = handle_table.GetObject<KReadableEvent>(handle);
                if (readable_event.IsNotNull()) {
                    if (auto * const interrupt_event = readable_event->DynamicCast<KInterruptEvent *>(); interrupt_event != nullptr) {
                        R_RETURN(interrupt_event->Reset());
                    } else {
                        R_RETURN(readable_event->Reset());
                    }
                }
            }

            /* Try to reset as writable event. */
            {
                KScopedAutoObject event = handle_table.GetObject<KEvent>(handle);
                if (event.IsNotNull()) {
                    R_RETURN(event->GetReadableEvent().Reset());
                }
            }

            /* Try to reset as process. */
            {
                KScopedAutoObject process = handle_table.GetObject<KProcess>(handle);
                if (process.IsNotNull()) {
                    R_RETURN(process->Reset());
                }
            }

            R_THROW(svc::ResultInvalidHandle());
        }

        Result WaitSynchronizationImpl(int32_t *out_index, KSynchronizationObject **objs, int32_t num_handles, int64_t timeout_ns) {
            /* Convert the timeout from nanoseconds to ticks. */
            s64 timeout;
            if (timeout_ns > 0) {
                u64 ticks = KHardwareTimer::GetTick();
                ticks += ams::svc::Tick(TimeSpan::FromNanoSeconds(timeout_ns));
                ticks += 2;

                timeout = ticks;
            } else {
                timeout = timeout_ns;
            }

            R_RETURN(KSynchronizationObject::Wait(out_index, objs, num_handles, timeout));
        }

        Result WaitSynchronization(int32_t *out_index, KUserPointer<const ams::svc::Handle *> user_handles, int32_t num_handles, int64_t timeout_ns) {
            /* Ensure number of handles is valid. */
            R_UNLESS(0 <= num_handles && num_handles <= ams::svc::ArgumentHandleCountMax, svc::ResultOutOfRange());

            /* Get the synchronization context. */
            auto &handle_table = GetCurrentProcess().GetHandleTable();
            KSynchronizationObject **objs = GetCurrentThread().GetSynchronizationObjectBuffer();
            ams::svc::Handle *handles = GetCurrentThread().GetHandleBuffer();

            /* Copy user handles. */
            if (num_handles > 0) {
                /* Ensure that we can try to get the handles. */
                R_UNLESS(GetCurrentProcess().GetPageTable().Contains(KProcessAddress(user_handles.GetUnsafePointer()), num_handles * sizeof(ams::svc::Handle)), svc::ResultInvalidPointer());

                /* Get the handles. */
                R_TRY(user_handles.CopyArrayTo(handles, num_handles));

                /* Convert the handles to objects. */
                R_UNLESS(handle_table.GetMultipleObjects<KSynchronizationObject>(objs, handles, num_handles), svc::ResultInvalidHandle());

#if defined(ATMOSPHERE_BOARD_QUALCOMM_SM8250)
                const auto &proc = GetCurrentProcess();
                const bool is_tracked = (proc.GetId() == 96 || proc.GetId() == 97) && (timeout_ns != 0);
                static u32 s_wait_log_count = 0;
                if (is_tracked) {
                    const u32 wc = ++s_wait_log_count;
                    if (wc <= 8 || wc == 100 || wc == 101) {
                        const uintptr_t entry = GetInteger(GetCurrentProcess().GetEntryPoint());
                        const auto *ectx = GetExceptionContext(GetCurrentThreadPointer());
                        uintptr_t fp = (ectx != nullptr) ? ectx->x[29] : 0;
                        uintptr_t lr0 = (ectx != nullptr) ? ectx->x[30] : 0;
                        uintptr_t r0 = (lr0 >= entry) ? (lr0 - entry) : lr0;
                        uintptr_t bt[5] = {};
                        auto &pt = GetCurrentProcess().GetPageTable();
                        for (int bi = 0; bi < 5; ++bi) {
                            if (fp == 0 || (fp & 7) != 0) break;
                            if (!pt.Contains(KProcessAddress(fp), 2 * sizeof(uintptr_t))) break;
                            const uintptr_t *ufp = reinterpret_cast<const uintptr_t *>(fp);
                            const uintptr_t next_fp = ufp[0];
                            const uintptr_t next_lr = ufp[1];
                            bt[bi] = (next_lr >= entry) ? (next_lr - entry) : next_lr;
                            if (next_fp <= fp) break;
                            fp = next_fp;
                        }
                        MESOSPHERE_RELEASE_LOG("[%s:WAIT#%u] h0=0x%x n=%d bt=+0x%lx->+0x%lx->+0x%lx->+0x%lx->+0x%lx->+0x%lx\n",
                            proc.GetName(), wc, handles[0], num_handles,
                            static_cast<unsigned long>(r0),
                            static_cast<unsigned long>(bt[0]),
                            static_cast<unsigned long>(bt[1]),
                            static_cast<unsigned long>(bt[2]),
                            static_cast<unsigned long>(bt[3]),
                            static_cast<unsigned long>(bt[4]));
                    }
                }
#endif
            }

            /* Ensure handles are closed when we're done. */
            ON_SCOPE_EXIT {
                for (auto i = 0; i < num_handles; ++i) {
                    objs[i]->Close();
                }
            };

            /* Wait on the objects. */
            R_TRY_CATCH(WaitSynchronizationImpl(out_index, objs, num_handles, timeout_ns)) {
                R_CONVERT(svc::ResultSessionClosed, ResultSuccess())
            } R_END_TRY_CATCH;

            R_SUCCEED();
        }

        Result CancelSynchronization(ams::svc::Handle handle) {
            /* Get the thread from its handle. */
            KScopedAutoObject thread = GetCurrentProcess().GetHandleTable().GetObject<KThread>(handle);
            R_UNLESS(thread.IsNotNull(), svc::ResultInvalidHandle());

            /* Cancel the thread's wait. */
            thread->WaitCancel();
            R_SUCCEED();
        }

        void SynchronizePreemptionState() {
            /* Lock the scheduler. */
            KScopedSchedulerLock sl;

            /* If the current thread is pinned, unpin it. */
            KProcess *cur_process = GetCurrentProcessPointer();
            if (cur_process->GetPinnedThread(GetCurrentCoreId()) == GetCurrentThreadPointer()) {
                /* Clear the current thread's interrupt flag. */
                GetCurrentThread().ClearInterruptFlag();

                /* Unpin the current thread. */
                cur_process->UnpinCurrentThread();
            }
        }

    }

    /* =============================    64 ABI    ============================= */

    Result CloseHandle64(ams::svc::Handle handle) {
        R_RETURN(CloseHandle(handle));
    }

    Result ResetSignal64(ams::svc::Handle handle) {
        R_RETURN(ResetSignal(handle));
    }

    Result WaitSynchronization64(int32_t *out_index, KUserPointer<const ams::svc::Handle *> handles, int32_t num_handles, int64_t timeout_ns) {
        R_RETURN(WaitSynchronization(out_index, handles, num_handles, timeout_ns));
    }

    Result CancelSynchronization64(ams::svc::Handle handle) {
        R_RETURN(CancelSynchronization(handle));
    }

    void SynchronizePreemptionState64() {
        return SynchronizePreemptionState();
    }

    /* ============================= 64From32 ABI ============================= */

    Result CloseHandle64From32(ams::svc::Handle handle) {
        R_RETURN(CloseHandle(handle));
    }

    Result ResetSignal64From32(ams::svc::Handle handle) {
        R_RETURN(ResetSignal(handle));
    }

    Result WaitSynchronization64From32(int32_t *out_index, KUserPointer<const ams::svc::Handle *> handles, int32_t num_handles, int64_t timeout_ns) {
        R_RETURN(WaitSynchronization(out_index, handles, num_handles, timeout_ns));
    }

    Result CancelSynchronization64From32(ams::svc::Handle handle) {
        R_RETURN(CancelSynchronization(handle));
    }

    void SynchronizePreemptionState64From32() {
        return SynchronizePreemptionState();
    }

}
