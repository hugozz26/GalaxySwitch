/*
 * nvservices_main.cpp
 * Qualcomm Snapdragon 865 (SM8250) Nvidia Tegra X1 HAL Sysmodule
 * Horizon OS Port for Samsung Galaxy S20 FE 5G
 */

#include <stratosphere.hpp>
#include "nvservices_ipc.hpp"
#include "nvservices_hal.hpp"
#include "nvservices_hid.hpp"

namespace ams {

    namespace nvservices {

        namespace {

            struct ServerOptions {
                static constexpr size_t PointerBufferSize   = 0x2000;
                static constexpr size_t MaxDomains          = 0x20;
                static constexpr size_t MaxDomainObjects    = 0x100;
                static constexpr bool CanDeferInvokeRequest = false;
                static constexpr bool CanManageMitmServers  = false;
            };

            constexpr sm::ServiceName NvDrvServiceName  = sm::ServiceName::Encode("nvdrv");
            constexpr sm::ServiceName NvDrvAServiceName = sm::ServiceName::Encode("nvdrv:a");
            constexpr sm::ServiceName NvDrvSServiceName = sm::ServiceName::Encode("nvdrv:s");
            constexpr sm::ServiceName NvDrvTServiceName = sm::ServiceName::Encode("nvdrv:t");

            constexpr size_t NvDrvMaxSessions  = 16;
            constexpr size_t NvDrvAMaxSessions = 16;
            constexpr size_t NvDrvSMaxSessions = 16;
            constexpr size_t NvDrvTMaxSessions = 4;

            constexpr size_t NumServers  = 4;
            constexpr size_t NumSessions = NvDrvMaxSessions + NvDrvAMaxSessions + NvDrvSMaxSessions + NvDrvTMaxSessions;

            u32 g_next_session_id = 1;

            class NvDrvServerManager final : public sf::hipc::ServerManager<NumServers, ServerOptions, NumSessions> {
                private:
                    virtual Result OnNeedsToAccept(int port_index, Server *server) override {
                        AMS_UNUSED(port_index);
                        const u32 sid = g_next_session_id++;
                        R_RETURN(this->AcceptImpl(server, sf::CreateSharedObjectEmplaced<nvservices::impl::INvDrvServices, nvservices::Service>(sid)));
                    }
            };

            NvDrvServerManager g_server_manager;

            alignas(os::ThreadStackAlignment) u8 g_vblank_thread_stack[0x4000];
            os::ThreadType g_vblank_thread;

            void VBlankThreadFunc(void *) {
                const char msg[] = "[NVDRV] VBlank generator thread active (60 Hz)\n";
                (void)svc::OutputDebugString(msg, sizeof(msg) - 1);
                while (true) {
                    os::SleepThread(TimeSpan::FromMilliSeconds(16));
                    SignalVBlankEvent();
                    hid::Tick60Hz();
                }
            }

            void InitializeAndLoopIpcServer() {
                /* Initialize HAL driver */
                hal::Initialize();

                /* Initialize SM8250 Native HID & HID:SYS server + 256 KB HidSharedMemory */
                hid::InitializeAndStart();

                /* Spawn 60 Hz VBlank & Touch thread on dedicated Core 1 so GPU rasterization on Core 3 never starves it */
                R_ABORT_UNLESS(os::CreateThread(std::addressof(g_vblank_thread), VBlankThreadFunc, nullptr, g_vblank_thread_stack, sizeof(g_vblank_thread_stack), 28, 1));
                os::StartThread(std::addressof(g_vblank_thread));

                /* Register all NVDRV services with per-client session instantiation */
                R_ABORT_UNLESS(g_server_manager.RegisterServer(0, NvDrvServiceName,  NvDrvMaxSessions));
                R_ABORT_UNLESS(g_server_manager.RegisterServer(1, NvDrvAServiceName, NvDrvAMaxSessions));
                R_ABORT_UNLESS(g_server_manager.RegisterServer(2, NvDrvSServiceName, NvDrvSMaxSessions));
                R_ABORT_UNLESS(g_server_manager.RegisterServer(3, NvDrvTServiceName, NvDrvTMaxSessions));

                const char msg[] = "[NVDRV] Tegra X1 -> SM8250 GPU/Display Translation Layer Active (nvdrv, nvdrv:a, nvdrv:s, nvdrv:t)\n";
                (void)svc::OutputDebugString(msg, sizeof(msg) - 1);

                /* Loop servicing requests from nvnflinger, vi, qlaunch, and games */
                g_server_manager.LoopProcess();
            }

        }

    }

    namespace init {

        alignas(4096) constinit u8 g_malloc_heap[4 * 1024 * 1024];

        void InitializeSystemModule() {
            const char msg[] = "[NVDRV] InitializeSystemModule entered\n";
            (void)svc::OutputDebugString(msg, sizeof(msg) - 1);

            /* Initialize 4 MB allocator for nvservices multi-client sessions & fallback buffers */
            init::InitializeAllocator(g_malloc_heap, sizeof(g_malloc_heap), false);

            /* Initialize connection to SM */
            R_ABORT_UNLESS(sm::Initialize());

            const char msg2[] = "[NVDRV] InitializeSystemModule OK\n";
            (void)svc::OutputDebugString(msg2, sizeof(msg2) - 1);
        }

        void FinalizeSystemModule() { /* ... */ }

        void Startup() { /* ... */ }

    }

    void Main() {
        const char msg[] = "[NVDRV] Main entered!\n";
        (void)svc::OutputDebugString(msg, sizeof(msg) - 1);

        /* Set thread name */
        os::SetThreadNamePointer(os::GetCurrentThread(), "nvservices:Main");

        /* Initialize and run NVDRV server */
        nvservices::InitializeAndLoopIpcServer();
    }

}
