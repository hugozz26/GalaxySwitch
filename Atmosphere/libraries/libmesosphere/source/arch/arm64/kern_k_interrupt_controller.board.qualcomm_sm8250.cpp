/*
 * kern_k_interrupt_controller.board.qualcomm_sm8250.cpp
 * Qualcomm Snapdragon 865 (SM8250) GICv3 Interrupt Controller Implementation
 * Horizon OS Port Project
 */

#include <mesosphere.hpp>

namespace ams::kern::arch::arm64 {

    void KInterruptController::Initialize(s32 core_id) {
        uintptr_t gicd_vaddr = GetInteger(KMemoryLayout::GetDeviceVirtualAddress(KMemoryRegionType_InterruptDistributor));
        uintptr_t gicr_vaddr = GetInteger(KMemoryLayout::GetDeviceVirtualAddress(KMemoryRegionType_InterruptCpuInterface));

        if (core_id == 0) {
            debug::ScreenConsolePrintf(0xFF00FFFF, "[STEP 3.5] GICD=%lx GICR=%lx\n", gicd_vaddr, gicr_vaddr);
        }

        m_gicd = reinterpret_cast<volatile GicDistributor *>(gicd_vaddr);
        m_gicr = reinterpret_cast<volatile GicRedistributor *>(gicr_vaddr);

        /* 1. Wake up the core's Redistributor */
        volatile GicRedistributor *gicr = GetRedistributor(core_id);
        gicr->waker = gicr->waker & ~2u; // Clear ProcessorSleep bit to wake up
        for (int timeout = 0; timeout < 100000; ++timeout) {
            if ((gicr->waker & 4u) == 0) break;
        }
        if (core_id == 0) debug::ScreenConsolePrint("  [GIC 1] Waker OK\n", 0xFF00FF00);

        /* 2. Enable System Register Access (SRE) for GICv3 */
        uint64_t sre;
        __asm__ volatile("mrs %0, icc_sre_el1" : "=r"(sre));
        sre |= 1u; // Set SRE bit
        __asm__ volatile("msr icc_sre_el1, %0" :: "r"(sre));
        cpu::InstructionMemoryBarrier();
        if (core_id == 0) debug::ScreenConsolePrint("  [GIC 2] SRE OK\n", 0xFF00FF00);

        /* 3. Set Priority Mask and Binary Point registers */
        __asm__ volatile("msr icc_pmr_el1, %0" :: "r"(0xFFul)); // ICC_PMR_EL1 (Allow all priorities)
        __asm__ volatile("msr icc_bpr1_el1, %0" :: "r"(7ul));   // ICC_BPR1_EL1
        if (core_id == 0) debug::ScreenConsolePrint("  [GIC 3] PMR/BPR OK\n", 0xFF00FF00);

        /* 4. Configure local SGIs and PPIs in the core's Redistributor */
        gicr->igroupr0   = 0xFFFFFFFF; // Set all SGIs/PPIs to Group 1 (Non-Secure)
        gicr->icactiver0 = 0xFFFFFFFF; // Clear active states
        gicr->icpendr0   = 0xFFFFFFFF; // Clear pending states
        
        // Priority for SGIs/PPIs
        for (size_t i = 0; i < 32; i++) {
            gicr->ipriorityr0.bytes[i] = ToGicPriorityValue(PriorityLevel_Low);
        }

        // Enable SGIs (IRQs 0-15)
        gicr->isenabler0 = 0xFFFFFFFF;
        if (core_id == 0) debug::ScreenConsolePrint("  [GIC 4] Local SGIs/PPIs OK\n", 0xFF00FF00);

        /* 5. Enable Distributor and routing (on Core 0 only) */
        if (core_id == 0) {
            // Preserve existing ABL GICD configuration and ensure Group 1 / ARE enabled
            m_gicd->ctlr = m_gicd->ctlr | 0x33;
            debug::ScreenConsolePrint("  [GIC 5] Distributor CTLR OK\n", 0xFF00FF00);
        }

        /* 6. Enable Group 1 interrupts in CPU Interface */
        __asm__ volatile("msr icc_igrpen1_el1, %0" :: "r"(1ul));
        cpu::InstructionMemoryBarrier();
        if (core_id == 0) debug::ScreenConsolePrint("  [GIC 6] CPU Interface OK\n", 0xFF00FF00);
    }

    void KInterruptController::UpdateVirtualAddresses() {
        /* After MMU/TTBR1 page table activation, re-resolve GIC MMIO pointers */
        /* using proper kernel virtual addresses from KMemoryLayout. */
        uintptr_t gicd_vaddr = GetInteger(KMemoryLayout::GetDeviceVirtualAddress(KMemoryRegionType_InterruptDistributor));
        uintptr_t gicr_vaddr = GetInteger(KMemoryLayout::GetDeviceVirtualAddress(KMemoryRegionType_InterruptCpuInterface));

        /* Only update if we got valid virtual addresses */
        if (gicd_vaddr != 0) {
            m_gicd = reinterpret_cast<volatile GicDistributor *>(gicd_vaddr);
        }
        if (gicr_vaddr != 0) {
            m_gicr = reinterpret_cast<volatile GicRedistributor *>(gicr_vaddr);
        }
    }

    void KInterruptController::Finalize(s32 core_id) {
        /* Disable Group 1 interrupts in CPU interface */
        __asm__ volatile("msr icc_igrpen1_el1, %0" :: "r"(0ul));
        cpu::InstructionMemoryBarrier();

        volatile GicRedistributor *gicr = GetRedistributor(core_id);
        gicr->icenabler0 = 0xFFFFFFFF; // Disable all local interrupts

        if (core_id == 0) {
            m_gicd->ctlr = 0;
            m_gicd = nullptr;
            m_gicr = nullptr;
        }
    }

    void KInterruptController::Enable(s32 irq) const {
        if (irq < 32) {
            GetRedistributor(ams::kern::GetCurrentCoreId())->isenabler0 = (1u << irq);
        } else {
            m_gicd->isenabler[irq / 32] = (1u << (irq % 32));
        }
    }

    void KInterruptController::Disable(s32 irq) const {
        if (irq < 32) {
            GetRedistributor(ams::kern::GetCurrentCoreId())->icenabler0 = (1u << irq);
        } else {
            m_gicd->icenabler[irq / 32] = (1u << (irq % 32));
        }
    }

    void KInterruptController::Clear(s32 irq) const {
        if (irq < 32) {
            GetRedistributor(ams::kern::GetCurrentCoreId())->icpendr0 = (1u << irq);
        } else {
            m_gicd->icpendr[irq / 32] = (1u << (irq % 32));
        }
    }

    void KInterruptController::SetTarget(s32 irq, s32 core_id) const {
        if (irq >= 32) {
            // Write to GICD_IROUTERn to set affinity routing
            // In DynamIQ / SM8250, cores are routed using affinity values: Aff0 = core_id
            m_gicd->irouter[irq - 32] = static_cast<u64>(core_id);
        }
    }

    void KInterruptController::ClearTarget(s32 irq, s32 core_id) const {
        if (irq >= 32) {
            // Clear target routing (route away from core_id, default to 0)
            if (m_gicd->irouter[irq - 32] == static_cast<u64>(core_id)) {
                m_gicd->irouter[irq - 32] = 0;
            }
        }
    }

    void KInterruptController::SetPriorityLevel(s32 irq, s32 level) const {
        MESOSPHERE_ASSERT(PriorityLevel_High <= level && level <= PriorityLevel_Low);
        if (irq < 32) {
            GetRedistributor(ams::kern::GetCurrentCoreId())->ipriorityr0.bytes[irq] = ToGicPriorityValue(level);
        } else {
            m_gicd->ipriorityr.bytes[irq] = ToGicPriorityValue(level);
        }
    }

    s32 KInterruptController::GetPriorityLevel(s32 irq) const {
        if (irq < 32) {
            return FromGicPriorityValue(GetRedistributor(ams::kern::GetCurrentCoreId())->ipriorityr0.bytes[irq]);
        } else {
            return FromGicPriorityValue(m_gicd->ipriorityr.bytes[irq]);
        }
    }

    void KInterruptController::SetPriorityLevel(s32 level) const {
        MESOSPHERE_ASSERT(PriorityLevel_High <= level && level <= PriorityLevel_Low);
        __asm__ volatile("msr icc_pmr_el1, %0" :: "r"(static_cast<uint64_t>(ToGicPriorityValue(level))));
        cpu::InstructionMemoryBarrier();
    }

    void KInterruptController::SetEdge(s32 irq) const {
        if (irq >= 32) {
            m_gicd->icfgr[irq / 16] |= (2u << ((irq % 16) * 2));
        }
    }

    void KInterruptController::SetLevel(s32 irq) const {
        if (irq >= 32) {
            m_gicd->icfgr[irq / 16] &= ~(2u << ((irq % 16) * 2));
        }
    }

    void KInterruptController::SendInterProcessorInterrupt(s32 irq, u64 core_mask) {
        MESOSPHERE_ASSERT(IsSoftware(irq));
        if (core_mask != 0) {
            // Format: [27:24] = SGI ID, [15:0] = Target List
            uint64_t sgi_val = (static_cast<uint64_t>(irq) << 24) | (core_mask & 0xFFFFul);
            __asm__ volatile("msr icc_sgi1r_el1, %0" :: "r"(sgi_val));
            cpu::InstructionMemoryBarrier();
        }
    }

    void KInterruptController::SendInterProcessorInterrupt(s32 irq) {
        MESOSPHERE_ASSERT(IsSoftware(irq));
        // Format: [40] = IRM (1 = all routing except self)
        uint64_t sgi_val = (static_cast<uint64_t>(irq) << 24) | (1ULL << 40);
        __asm__ volatile("msr icc_sgi1r_el1, %0" :: "r"(sgi_val));
        cpu::InstructionMemoryBarrier();
    }

    void KInterruptController::SaveCoreLocal(LocalState *state) const {
        volatile GicRedistributor *gicr = GetRedistributor(ams::kern::GetCurrentCoreId());
        state->isenabler = gicr->isenabler0;
        
        for (size_t i = 0; i < 32; i++) {
            state->ipriorityr[i / 4] = gicr->ipriorityr0.words[i / 4];
        }
        
        state->icfgr[0] = gicr->icfgr0;
        state->icfgr[1] = gicr->icfgr1;
    }

    void KInterruptController::SaveGlobal(GlobalState *state) const {
        for (size_t i = 0; i < util::size(state->isenabler); ++i) {
            state->isenabler[i] = m_gicd->isenabler[i + 1];
        }

        for (size_t i = 0; i < util::size(state->ipriorityr); ++i) {
            state->ipriorityr[i] = m_gicd->ipriorityr.words[i + 8];
        }

        for (size_t i = 0; i < util::size(state->irouter); ++i) {
            state->irouter[i] = m_gicd->irouter[i];
        }

        for (size_t i = 0; i < util::size(state->icfgr); ++i) {
            state->icfgr[i] = m_gicd->icfgr[i + 2];
        }
    }

    void KInterruptController::RestoreCoreLocal(const LocalState *state) const {
        volatile GicRedistributor *gicr = GetRedistributor(ams::kern::GetCurrentCoreId());
        
        for (size_t i = 0; i < 32; i++) {
            gicr->ipriorityr0.words[i / 4] = state->ipriorityr[i / 4];
        }
        
        gicr->icfgr0 = state->icfgr[0];
        gicr->icfgr1 = state->icfgr[1];
        
        gicr->icenabler0 = ~state->isenabler;
        gicr->isenabler0 = state->isenabler;
    }

    void KInterruptController::RestoreGlobal(const GlobalState *state) const {
        for (size_t i = 0; i < util::size(state->ipriorityr); ++i) {
            m_gicd->ipriorityr.words[i + 8] = state->ipriorityr[i];
        }

        for (size_t i = 0; i < util::size(state->irouter); ++i) {
            m_gicd->irouter[i] = state->irouter[i];
        }

        for (size_t i = 0; i < util::size(state->icfgr); ++i) {
            m_gicd->icfgr[i + 2] = state->icfgr[i];
        }

        for (size_t i = 0; i < util::size(state->isenabler); ++i) {
            m_gicd->icenabler[i + 1] = ~state->isenabler[i];
            m_gicd->isenabler[i + 1] = state->isenabler[i];
        }
    }

}
