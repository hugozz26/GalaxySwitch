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
#include "boot_boot_reason.hpp"
#include "boot_change_voltage.hpp"
#include "boot_check_battery.hpp"
#include "boot_check_clock.hpp"
#include "boot_clock_initial_configuration.hpp"
#include "boot_driver_management.hpp"
#include "boot_fan_enable.hpp"
#include "boot_pinmux_initial_configuration.hpp"
#include "boot_repair_boot_images.hpp"
#include "boot_splash_screen.hpp"
#include "boot_power_utils.hpp"

namespace ams {

    namespace boot {

        namespace {

            constinit u8 g_exp_heap_memory[20_KB];
            constinit u8 g_unit_heap_memory[5_KB];
            constinit lmem::HeapHandle g_exp_heap_handle;
            constinit lmem::HeapHandle g_unit_heap_handle;

            constinit sf::ExpHeapMemoryResource  g_exp_heap_memory_resource;
            constinit sf::UnitHeapMemoryResource g_unit_heap_memory_resource;

            void *Allocate(size_t size) {
                void *mem = lmem::AllocateFromExpHeap(g_exp_heap_handle, size);
                return mem;
            }

            void Deallocate(void *p, size_t size) {
                AMS_UNUSED(size);
                lmem::FreeToExpHeap(g_exp_heap_handle, p);
            }

            void InitializeHeaps() {
                /* Create the heaps. */
                g_exp_heap_handle  = lmem::CreateExpHeap(g_exp_heap_memory, sizeof(g_exp_heap_memory), lmem::CreateOption_ThreadSafe);
                g_unit_heap_handle = lmem::CreateUnitHeap(g_unit_heap_memory, sizeof(g_unit_heap_memory), sizeof(ddsf::DeviceCodeEntryHolder), lmem::CreateOption_ThreadSafe);

                /* Attach the memory resources. */
                g_exp_heap_memory_resource.Attach(g_exp_heap_handle);
                g_unit_heap_memory_resource.Attach(g_unit_heap_handle);

                /* Register with ddsf. */
                ddsf::SetMemoryResource(std::addressof(g_exp_heap_memory_resource));
                ddsf::SetDeviceCodeEntryHolderMemoryResource(std::addressof(g_unit_heap_memory_resource));
            }

        }

    }

#define BOOT_LOG(msg) ams::svc::OutputDebugString(msg, sizeof(msg) - 1)

    namespace hos {

        void SetNonApproximateVersionInternal();

    }

    namespace init {

        void InitializeSystemModule() {
            BOOT_LOG("[BOOT-INIT] InitializeHeaps\n");
            boot::InitializeHeaps();

            BOOT_LOG("[BOOT-INIT] sm::Initialize\n");
            R_ABORT_UNLESS(sm::Initialize());

            BOOT_LOG("[BOOT-INIT] fs::InitializeForSystem\n");
            fs::InitializeForSystem();
            fs::SetAllocator(boot::Allocate, boot::Deallocate);
            fs::SetEnabledAutoAbort(false);

            BOOT_LOG("[BOOT-INIT] spl::Initialize\n");
            spl::Initialize();

            BOOT_LOG("[BOOT-INIT] SetNonApproximateVersionInternal\n");
            hos::SetNonApproximateVersionInternal();

            BOOT_LOG("[BOOT-INIT] CheckApiVersion\n");
            ams::CheckApiVersion();

            BOOT_LOG("[BOOT-INIT] Complete OK!\n");
        }

        void FinalizeSystemModule() { /* ... */ }

        void Startup() { /* ... */ }

    }

    void ExceptionHandler(FatalErrorContext *ctx) {
        /* We're boot sysmodule, so manually reboot to fatal error. */
        boot::RebootForFatalError(ctx);
    }

    void Main() {
        /* Set thread name. */
        os::SetThreadNamePointer(os::GetCurrentThread(), AMS_GET_SYSTEM_THREAD_NAME(boot, Main));
        AMS_ASSERT(os::GetThreadPriority(os::GetCurrentThread()) == AMS_GET_SYSTEM_THREAD_PRIORITY(boot, Main));

        BOOT_LOG("[BOOT] ENTERED MAIN\n");

        BOOT_LOG("[BOOT] Before InitializeForBoot\n");
        ams::InitializeForBoot();
        BOOT_LOG("[BOOT] After InitializeForBoot\n");

        #if !defined(ATMOSPHERE_BOARD_QUALCOMM_SM8250)
        BOOT_LOG("[BOOT] Before SetInitialRebootPayload\n");
        boot::SetInitialRebootPayload();
        BOOT_LOG("[BOOT] After SetInitialRebootPayload\n");

        BOOT_LOG("[BOOT] Before ChangeGpioVoltageTo1_8v\n");
        boot::ChangeGpioVoltageTo1_8v();
        BOOT_LOG("[BOOT] After ChangeGpioVoltageTo1_8v\n");

        #if defined(ATMOSPHERE_BOARD_NINTENDO_NX)
        BOOT_LOG("[BOOT] Before SetInitialGpioConfig\n");
        gpio::driver::SetInitialGpioConfig();
        BOOT_LOG("[BOOT] After SetInitialGpioConfig\n");
        #endif

        BOOT_LOG("[BOOT] Before InitializeGpioDriverLibrary\n");
        boot::InitializeGpioDriverLibrary();
        BOOT_LOG("[BOOT] After InitializeGpioDriverLibrary\n");

        BOOT_LOG("[BOOT] Before InitializeI2cDriverLibrary\n");
        boot::InitializeI2cDriverLibrary();
        BOOT_LOG("[BOOT] After InitializeI2cDriverLibrary\n");

        BOOT_LOG("[BOOT] Before spl::GetHardwareType\n");
        const auto hw_type = spl::GetHardwareType();
        BOOT_LOG("[BOOT] After spl::GetHardwareType\n");

        if (hw_type != spl::HardwareType::Calcio) {
            BOOT_LOG("[BOOT] Before powctl::Initialize\n");
            powctl::Initialize(false);
            BOOT_LOG("[BOOT] After powctl::Initialize\n");
        }

        BOOT_LOG("[BOOT] Before CheckClock\n");
        boot::CheckClock();
        BOOT_LOG("[BOOT] After CheckClock\n");

        BOOT_LOG("[BOOT] Before DetectBootReason\n");
        boot::DetectBootReason();
        BOOT_LOG("[BOOT] After DetectBootReason\n");

        if (hw_type != spl::HardwareType::Calcio) {
            BOOT_LOG("[BOOT] Before ShowSplashScreen\n");
            boot::ShowSplashScreen();
            BOOT_LOG("[BOOT] After ShowSplashScreen\n");

            BOOT_LOG("[BOOT] Before CheckBatteryCharge\n");
            boot::CheckBatteryCharge();
            BOOT_LOG("[BOOT] After CheckBatteryCharge\n");
        }

        BOOT_LOG("[BOOT] Before SetInitialPinmuxConfiguration\n");
        boot::SetInitialPinmuxConfiguration();
        BOOT_LOG("[BOOT] After SetInitialPinmuxConfiguration\n");

        #if defined(ATMOSPHERE_BOARD_NINTENDO_NX)
        BOOT_LOG("[BOOT] Before SetInitialWakePinConfig\n");
        gpio::driver::SetInitialWakePinConfig();
        BOOT_LOG("[BOOT] After SetInitialWakePinConfig\n");
        #endif

        if (hw_type != spl::HardwareType::Calcio) {
            BOOT_LOG("[BOOT] Before SetInitialClockConfiguration\n");
            boot::SetInitialClockConfiguration();
            BOOT_LOG("[BOOT] After SetInitialClockConfiguration\n");
        }

        BOOT_LOG("[BOOT] Before SetFanPowerEnabled\n");
        boot::SetFanPowerEnabled();
        BOOT_LOG("[BOOT] After SetFanPowerEnabled\n");

        BOOT_LOG("[BOOT] Before CheckAndRepairBootImages\n");
        boot::CheckAndRepairBootImages();
        BOOT_LOG("[BOOT] After CheckAndRepairBootImages\n");

        if (hw_type != spl::HardwareType::Calcio) {
            BOOT_LOG("[BOOT] Before powctl::Finalize\n");
            powctl::Finalize();
            BOOT_LOG("[BOOT] After powctl::Finalize\n");
        }

        BOOT_LOG("[BOOT] Before FinalizeI2cDriverLibrary\n");
        boot::FinalizeI2cDriverLibrary();
        BOOT_LOG("[BOOT] After FinalizeI2cDriverLibrary\n");

        BOOT_LOG("[BOOT] Before FinalizeGpioDriverLibrary\n");
        boot::FinalizeGpioDriverLibrary();
        BOOT_LOG("[BOOT] After FinalizeGpioDriverLibrary\n");
        #endif

        #if defined(ATMOSPHERE_BOARD_QUALCOMM_SM8250)
        BOOT_LOG("[BOOT] Waiting for pm:shell...\n");
        while (true) {
            bool has_pm = false;
            if (R_SUCCEEDED(sm::HasService(std::addressof(has_pm), sm::ServiceName::Encode("pm:shell"))) && has_pm) {
                break;
            }
            os::SleepThread(TimeSpan::FromMilliSeconds(10));
        }
        #endif
        BOOT_LOG("[BOOT] Before pmshellInitialize\n");
        R_ABORT_UNLESS(pmshellInitialize());
        BOOT_LOG("[BOOT] After pmshellInitialize\n");

        /* Render the dashboard UI BEFORE boot2 runs, so boot2 launch results
         * appear in the live log terminal instead of being overwritten. */
        BOOT_LOG("[BOOT] ALL BOOT STEPS COMPLETE! Rendering dashboard...\n");

        BOOT_LOG("[BOOT] Before pmshellNotifyBootFinished\n");
        R_ABORT_UNLESS(pmshellNotifyBootFinished());
        BOOT_LOG("[BOOT] After pmshellNotifyBootFinished\n");

        while (true) {
            os::SleepThread(TimeSpan::FromSeconds(10));
        }
    }

}

/* Override operator new. */
void *operator new(size_t size) {
    return ams::boot::Allocate(size);
}

void *operator new(size_t size, const std::nothrow_t &) {
    return ams::boot::Allocate(size);
}

void operator delete(void *p) {
    return ams::boot::Deallocate(p, 0);
}

void operator delete(void *p, size_t size) {
    return ams::boot::Deallocate(p, size);
}

void *operator new[](size_t size) {
    return ams::boot::Allocate(size);
}

void *operator new[](size_t size, const std::nothrow_t &) {
    return ams::boot::Allocate(size);
}

void operator delete[](void *p) {
    return ams::boot::Deallocate(p, 0);
}

void operator delete[](void *p, size_t size) {
    return ams::boot::Deallocate(p, size);
}
