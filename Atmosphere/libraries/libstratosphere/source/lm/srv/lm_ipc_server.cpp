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
#include "../lm_service_name.hpp"
#include "lm_log_service_impl.hpp"
#include "lm_log_getter.hpp"

namespace ams::lm::srv {

    namespace {

        constexpr inline size_t LogSessionCountMax   = 42;
        constexpr inline size_t LogGetterSessionCountMax = 1;

        constexpr inline size_t SessionCountMax = LogSessionCountMax + LogGetterSessionCountMax;

        constexpr inline size_t PortCountMax = 2;

        struct ServerManagerOptions {
            static constexpr size_t PointerBufferSize   = 0x400;
            static constexpr size_t MaxDomains          = 31;
            static constexpr size_t MaxDomainObjects    = 61;
            static constexpr bool CanDeferInvokeRequest = false;
            static constexpr bool CanManageMitmServers  = false;
        };

        using ServerManager = sf::hipc::ServerManager<PortCountMax, ServerManagerOptions, SessionCountMax>;

        constinit util::TypedStorage<ServerManager> g_server_manager_storage = {};
        constinit ServerManager *g_server_manager = nullptr;

        /* Service objects. */
        constinit sf::UnmanagedServiceObject<lm::ILogService, lm::srv::LogServiceImpl> g_log_service_object;
        constinit sf::UnmanagedServiceObject<lm::ILogGetter, lm::srv::LogGetter> g_log_getter_service_object;

        constinit std::atomic<bool> g_is_sleeping = false;

    }

    bool IsSleeping() {
        return g_is_sleeping;
    }

    void InitializeIpcServer() {
        /* Check that we're not already initialized. */
        AMS_ABORT_UNLESS(g_server_manager == nullptr);

        /* Create the server manager. */
        g_server_manager = util::ConstructAt(g_server_manager_storage);

        /* Create services. */
        const char msg[] = "[LM] Registering lm service with SM...\n";
        static_cast<void>(svc::OutputDebugString(msg, sizeof(msg) - 1));

        R_ABORT_UNLESS(g_server_manager->RegisterObjectForServer(g_log_service_object.GetShared(),        LogServiceName, LogSessionCountMax));
        R_ABORT_UNLESS(g_server_manager->RegisterObjectForServer(g_log_getter_service_object.GetShared(), LogGetterServiceName, LogGetterSessionCountMax));

        const char msg2[] = "[LM] lm service registered successfully!\n";
        static_cast<void>(svc::OutputDebugString(msg2, sizeof(msg2) - 1));

        /* Start the server manager. */
        g_server_manager->ResumeProcessing();
    }

    void LoopIpcServer() {
        /* Check that we're initialized. */
        AMS_ABORT_UNLESS(g_server_manager != nullptr);

        /* Loop forever, servicing IPC requests. */
        while (true) {
            auto *signaled_holder = g_server_manager->WaitSignaled();
            R_ABORT_UNLESS(g_server_manager->Process(signaled_holder));
        }
    }

    void StopIpcServer() {
        /* Check that we're initialized. */
        AMS_ABORT_UNLESS(g_server_manager != nullptr);

        /* Stop the server manager. */
        g_server_manager->RequestStopProcessing();
    }

    void FinalizeIpcServer() {
        /* Check that we're initialized. */
        AMS_ABORT_UNLESS(g_server_manager != nullptr);

        /* Destroy the server manager. */
        std::destroy_at(g_server_manager);
        g_server_manager = nullptr;
    }

}
