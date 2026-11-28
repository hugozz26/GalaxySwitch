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
#include <mesosphere/kern_raw_debug_log.hpp>

namespace ams::kern {

    namespace {

        template<typename F>
        ALWAYS_INLINE void DoOnEachCoreInOrder(s32 core_id, F f) {
            cpu::SynchronizeAllCores();
            for (size_t i = 0; i < cpu::NumCores; i++) {
                if (static_cast<s32>(i) == core_id) {
                    f();
                }
                cpu::SynchronizeAllCores();
            }
        }

    }

    /* UNIQUE BUILD MARKER FOR ARTIFACT CHAIN VERIFICATION */
    const char g_build_marker[] = "BUILD_MARKER_20260809_PT_WALK_TEST";

    ALWAYS_INLINE void FlushFb(volatile uint32_t *fb, size_t num_pixels) {
        uintptr_t p = reinterpret_cast<uintptr_t>(fb);
        for (uintptr_t addr = p; addr < p + num_pixels * sizeof(uint32_t); addr += 64) {
            __asm__ __volatile__("dc cvac, %[a]" :: [a]"r"(addr) : "memory");
        }
        __asm__ __volatile__("dsb sy" ::: "memory");
    }

    NORETURN void HorizonKernelMain(s32 core_id) {
        if (core_id == 0) {
            /* Init DRAM log buffer at physical 0x9C800000 (before MMU). */
            debug::RawDebugLogInit();
            debug::RawDebugLog("[EL1] HorizonKernelMain entered\n");

            /* Reset screen console for clear, un-overlapped Horizon logs */
            debug::ScreenConsoleInit();
            debug::ScreenConsolePrint("[MAIN] HorizonKernelMain Entered OK!\n", 0xFF00FFFF);
        }

        /* Setup the Core Local Region, and note that we're initializing. */
        Kernel::InitializeCoreLocalRegion(core_id);
        Kernel::SetState(Kernel::State::Initializing);

        if (core_id == 0) {
            debug::RawDebugLog("[EL1] CoreLocalRegion OK\n");
            debug::ScreenConsolePrint("[MAIN] Step 2: CoreLocalRegion OK\n", 0xFF00FF00);
        }

        /* Ensure that all cores get to this point before proceeding. */
        cpu::SynchronizeAllCores();

        /* Initialize the main and idle thread for each core. */
        DoOnEachCoreInOrder(core_id, [=]() ALWAYS_INLINE_LAMBDA {
            Kernel::InitializeMainAndIdleThreads(core_id);
        });

        if (core_id == 0) {
            debug::RawDebugLog("[EL1] Main+Idle threads OK\n");
            debug::ScreenConsolePrint("[MAIN] Step 3: Main+Idle Threads OK\n", 0xFFFFFF00);
        }

        if (core_id == 0) {
            /* Initialize the carveout and the system resource limit. */
            KSystemControl::InitializePhase1();

            debug::ScreenConsolePrint("[MAIN] Step 4: KSystemControl Phase1 OK\n", 0xFF0000FF);

            /* Synchronize all cores before proceeding, to ensure access to the global rng is consistent. */
            cpu::SynchronizeAllCores();

            /* Initialize the memory manager and the KPageBuffer slabheap. */
            {
                const auto &management_region = KMemoryLayout::GetPoolManagementRegion();
                MESOSPHERE_ABORT_UNLESS(management_region.GetEndAddress() != 0);
                static_assert(util::size(MinimumMemoryManagerAlignmentShifts) == KMemoryManager::Pool_Count);

                Kernel::GetMemoryManager().Initialize(management_region.GetAddress(), management_region.GetSize(), MinimumMemoryManagerAlignmentShifts);
            }

            debug::ScreenConsolePrint("[MAIN] Step 5: MemoryManager OK\n", 0xFFFF00FF);

            /* Copy the Initial Process Binary to safe memory. */
            CopyInitialProcessBinaryToKernelMemory();

            debug::ScreenConsolePrint("[MAIN] Step 6: Initial Process Binary Copied OK\n", 0xFF00FFFF);

            /* Print out information about the kernel. */
            Kernel::PrintLayout();

            /* Initialize the KObject Slab Heaps. */
            init::InitializeSlabHeaps();

            debug::ScreenConsolePrint("[MAIN] Step 7: SlabHeaps OK\n", 0xFFFFFFFF);

            /* Initialize the Dynamic Slab Heaps. */
            {
                const auto &pt_heap_region = KMemoryLayout::GetPageTableHeapRegion();
                MESOSPHERE_ABORT_UNLESS(pt_heap_region.GetEndAddress() != 0);

                Kernel::InitializeResourceManagers(pt_heap_region.GetAddress(), pt_heap_region.GetSize());
            }

            debug::ScreenConsolePrint("[MAIN] Step 8: ResourceManagers OK\n", 0xFFFFA500);
        } else {
            /* Synchronize all cores before proceeding, to ensure access to the global rng is consistent. */
            cpu::SynchronizeAllCores();
        }

        /* Initialize the supervisor page table for each core. */
        DoOnEachCoreInOrder(core_id, [=]() ALWAYS_INLINE_LAMBDA {
            KPageTable::Initialize(core_id);
            Kernel::GetKernelPageTable().Initialize(core_id);
        });

        if (core_id == 0) {
            debug::ScreenConsolePrint("[MAIN] Step 9: PageTable Init OK\n", 0xFF00FF80);
        }

        /* Activate the supervisor page table for each core. */
        DoOnEachCoreInOrder(core_id, [=]() ALWAYS_INLINE_LAMBDA {
            Kernel::GetKernelPageTable().ActivateForInit();
        });

        /* CRITICAL FIX: Update GIC interrupt controller MMIO pointers to use */
        /* proper kernel virtual addresses now that page tables are active. */
        DoOnEachCoreInOrder(core_id, [=]() ALWAYS_INLINE_LAMBDA {
            Kernel::GetInterruptManager().UpdateControllerVirtualAddresses();
            cpu::SetExceptionThreadStackTop(GetInteger(KMemoryLayout::GetExceptionStackTopAddress(static_cast<s32>(core_id))) - sizeof(KThread::StackParameters));
        });

        if (core_id == 0) {
            /* MMU is now active. Switch log to virtual addresses. */
            debug::RawDebugLogSetMmuActive();
            debug::RawDebugLog("[EL1] MMU Active. GIC Updated.\n");

            debug::ScreenConsolePrint("[MAIN] Step 10: PageTable Active + GIC + Stack OK\n", 0xFF00FF80);
        }

        /* Register the main/idle threads and initialize the interrupt task manager. */
        DoOnEachCoreInOrder(core_id, [=]() ALWAYS_INLINE_LAMBDA {
            KThread::Register(std::addressof(Kernel::GetMainThread(core_id)));
            KThread::Register(std::addressof(Kernel::GetIdleThread(core_id)));
        });

        if (core_id == 0) {
            debug::RawDebugLog("[EL1] Threads Registered\n");
            debug::ScreenConsolePrint("[MAIN] Step 11: Threads Registered\n", 0xFF00FFFF);
        }

        /* Activate the scheduler and enable interrupts. */
        DoOnEachCoreInOrder(core_id, [=]() ALWAYS_INLINE_LAMBDA {
            Kernel::GetScheduler().Activate();
            KInterruptManager::EnableInterrupts();
        });

        if (core_id == 0) {
            debug::RawDebugLog("[EL1] Scheduler+IRQ Active\n");
            debug::ScreenConsolePrint("[MAIN] Step 12: Scheduler + IRQ Active\n", 0xFFFFFF00);
        }

        /* Initialize cpu interrupt threads. */
        cpu::InitializeInterruptThreads(core_id);

        /* Initialize the DPC manager. */
        KDpcManager::Initialize();
        cpu::SynchronizeAllCores();

        /* Perform more core-0 specific initialization. */
        if (core_id == 0) {
            /* Initialize the exit worker managers. */
            Kernel::GetWorkerTaskManager(KWorkerTaskManager::WorkerType_ExitThread).Initialize(KWorkerTaskManager::ExitWorkerPriority);
            Kernel::GetWorkerTaskManager(KWorkerTaskManager::WorkerType_ExitProcess).Initialize(KWorkerTaskManager::ExitWorkerPriority);

            /* Setup so that we may sleep later, and reserve memory for secure applets. */
            KSystemControl::InitializePhase2();

            /* Initialize the SMMU. */
            KDeviceAddressSpace::Initialize();

            debug::RawDebugLog("[EL1] CreateAndRunInitialProcesses...\n");
            debug::ScreenConsolePrint("[MAIN] Step 13: Loading Initial Processes (Stratosphere KIPs)...\n", 0xFFFFA500);

            /* Load the initial processes. */
            CreateAndRunInitialProcesses();

            /* We're done initializing! */
            Kernel::SetState(Kernel::State::Initialized);

            /* Resume all threads suspended while we initialized. */
            KThread::ResumeThreadsSuspendedForInit();

            /* Validate that all reserved dram blocks are valid. */
            for (const auto &region : KMemoryLayout::GetPhysicalMemoryRegionTree()) {
                if (region.IsDerivedFrom(KMemoryRegionType_DramReservedBase) && region.GetSize() > 0) {
                    MESOSPHERE_ABORT_UNLESS(region.GetEndAddress() != 0);
                }
            }
        }

        /* Exit the main thread. */
        {
            debug::RawDebugLog("[EL1] main_thread.Exit() -> scheduler\n");
            auto &main_thread = Kernel::GetMainThread(core_id);
            main_thread.Open();
            main_thread.Exit();
        }

        /* Main() is done, and we should never get to this point. */
        MESOSPHERE_PANIC("Main Thread continued after exit.");
        AMS_INFINITE_LOOP();
    }

}
