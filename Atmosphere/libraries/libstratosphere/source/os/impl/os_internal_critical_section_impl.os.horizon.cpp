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
#include <stratosphere.hpp>
#include "os_timeout_helper.hpp"
#include "os_thread_manager.hpp"

namespace ams::os::impl {

    #if defined(ATMOSPHERE_ARCH_ARM64)

        #if defined(ATMOSPHERE_BOARD_NINTENDO_NX)

        /* On Nintendo NX, use the libnx mutex implementation directly. */
        void InternalCriticalSectionImpl::Enter() {
            AMS_ASSERT(svc::GetThreadLocalRegion()->disable_count == 0);

            /* Use the libnx impl. */
            static_assert(std::is_same<decltype(m_thread_handle), ::Mutex>::value);
            return ::mutexLock(std::addressof(m_thread_handle));
        }

        bool InternalCriticalSectionImpl::TryEnter() {
            AMS_ASSERT(svc::GetThreadLocalRegion()->disable_count == 0);

            /* Use the libnx impl. */
            static_assert(std::is_same<decltype(m_thread_handle), ::Mutex>::value);
            return ::mutexTryLock(std::addressof(m_thread_handle));
        }

        void InternalCriticalSectionImpl::Leave() {
            AMS_ASSERT(svc::GetThreadLocalRegion()->disable_count == 0);

            /* Use the libnx impl. */
            static_assert(std::is_same<decltype(m_thread_handle), ::Mutex>::value);
            return ::mutexUnlock(std::addressof(m_thread_handle));
        }

        bool InternalCriticalSectionImpl::IsLockedByCurrentThread() const {
            /* Use the libnx impl. */
            static_assert(std::is_same<decltype(m_thread_handle), ::Mutex>::value);
            return ::mutexIsLockedByCurrentThread(std::addressof(m_thread_handle));
        }

        #else

        /* On non-NX Horizon boards (e.g., Qualcomm SM8250), implement mutex
         * operations directly using SVC ArbitrateLock/ArbitrateUnlock,
         * which is what libnx's mutex functions do under the hood. */

        void InternalCriticalSectionImpl::Enter() {
            AMS_ASSERT(svc::GetThreadLocalRegion()->disable_count == 0);

            const u32 cur_handle = static_cast<u32>(impl::GetCurrentThreadHandle()) & ~svc::HandleWaitMask;
            u32 value;

            while (true) {
                value = __atomic_load_n(std::addressof(m_thread_handle), __ATOMIC_RELAXED);

                /* If the mutex is unlocked, try to acquire it. */
                if (value == svc::InvalidHandle) {
                    u32 expected = svc::InvalidHandle;
                    if (__atomic_compare_exchange_n(std::addressof(m_thread_handle), std::addressof(expected), cur_handle, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
                        /* Successfully acquired. */
                        return;
                    }
                    continue;
                }

                /* The mutex is locked by someone else. Mark it as having a waiter and arbitrate. */
                if ((value & svc::HandleWaitMask) == 0) {
                    u32 expected = value;
                    if (!__atomic_compare_exchange_n(std::addressof(m_thread_handle), std::addressof(expected), value | svc::HandleWaitMask, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
                        continue;
                    }
                }

                /* Wait via SVC. ArbitrateLock will block until we own the lock. */
                R_ABORT_UNLESS(svc::ArbitrateLock(value & ~svc::HandleWaitMask, reinterpret_cast<uintptr_t>(std::addressof(m_thread_handle)), cur_handle));

                /* After ArbitrateLock returns, check if we now own the mutex. */
                value = __atomic_load_n(std::addressof(m_thread_handle), __ATOMIC_RELAXED);
                if ((value & ~svc::HandleWaitMask) == cur_handle) {
                    return;
                }
            }
        }

        bool InternalCriticalSectionImpl::TryEnter() {
            AMS_ASSERT(svc::GetThreadLocalRegion()->disable_count == 0);

            const u32 cur_handle = static_cast<u32>(impl::GetCurrentThreadHandle()) & ~svc::HandleWaitMask;

            /* Try to atomically acquire the mutex only if it's currently free. */
            u32 expected = svc::InvalidHandle;
            return __atomic_compare_exchange_n(std::addressof(m_thread_handle), std::addressof(expected), cur_handle, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED);
        }

        void InternalCriticalSectionImpl::Leave() {
            AMS_ASSERT(svc::GetThreadLocalRegion()->disable_count == 0);

            const u32 cur_handle = static_cast<u32>(impl::GetCurrentThreadHandle()) & ~svc::HandleWaitMask;

            /* Try to release the mutex. If no waiters, just clear it. */
            u32 expected = cur_handle;
            if (__atomic_compare_exchange_n(std::addressof(m_thread_handle), std::addressof(expected), svc::InvalidHandle, false, __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {
                /* No waiters, mutex released successfully. */
                return;
            }

            /* There are waiters (HandleWaitMask was set). Use ArbitrateUnlock to wake one. */
            R_ABORT_UNLESS(svc::ArbitrateUnlock(reinterpret_cast<uintptr_t>(std::addressof(m_thread_handle))));
        }

        bool InternalCriticalSectionImpl::IsLockedByCurrentThread() const {
            const u32 cur_handle = static_cast<u32>(impl::GetCurrentThreadHandle()) & ~svc::HandleWaitMask;
            const u32 value = __atomic_load_n(std::addressof(m_thread_handle), __ATOMIC_RELAXED);
            return (value & ~svc::HandleWaitMask) == cur_handle;
        }

        #endif

    #else

        #error "Architecture not yet supported for os::InternalCriticalSectionImpl"

    #endif

}
