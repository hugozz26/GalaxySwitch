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

namespace ams {

    namespace lm::srv {

        void StartLogServerProxy();
        void StopLogServerProxy();

        void InitializeFlushThread();
        void FinalizeFlushThread();

        void InitializeIpcServer();
        void LoopIpcServer();
        void FinalizeIpcServer();

    }

    namespace init {

        void InitializeSystemModule() {
            const char msg[] = "[LM] LogManager InitializeSystemModule...\n";
            svc::OutputDebugString(msg, sizeof(msg) - 1);

            /* Initialize our connection to sm. */
            R_ABORT_UNLESS(sm::Initialize());

            /* Verify that we can sanely execute. */
            ams::CheckApiVersion();
        }

        void FinalizeSystemModule() { /* ... */ }

        void Startup() { /* ... */ }

    }

    void Main() {
        /* Check thread priority. */
        AMS_ASSERT(os::GetThreadPriority(os::GetCurrentThread()) == AMS_GET_SYSTEM_THREAD_PRIORITY(LogManager, MainThread));

        /* Set thread name. */
        os::ChangeThreadPriority(os::GetCurrentThread(), AMS_GET_SYSTEM_THREAD_PRIORITY(lm, IpcServer));
        os::SetThreadNamePointer(os::GetCurrentThread(), AMS_GET_SYSTEM_THREAD_NAME(lm, IpcServer));

        /* Process IPC server. */
        const char msg_loop[] = "[LM] Entering IPC loop (serving 'lm' and 'lm:get')...\n";
        static_cast<void>(svc::OutputDebugString(msg_loop, sizeof(msg_loop) - 1));

        lm::srv::InitializeIpcServer();
        lm::srv::LoopIpcServer();
        lm::srv::FinalizeIpcServer();
    }

}
