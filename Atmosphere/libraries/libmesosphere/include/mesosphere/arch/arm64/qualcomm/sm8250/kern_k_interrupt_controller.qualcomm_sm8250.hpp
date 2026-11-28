/*
 * kern_k_interrupt_controller.qualcomm_sm8250.hpp
 * Qualcomm Snapdragon 865 (SM8250) GICv3 Interrupt Controller Header
 * Horizon OS Port Project
 */

#pragma once
#include <vapours.hpp>
#include <mesosphere/kern_select_cpu.hpp>
#include <mesosphere/kern_k_typed_address.hpp>

namespace ams::kern::arch::arm64::qualcomm::sm8250 {

    struct GicDistributor {
        u32 ctlr;          // 0x0000
        u32 typer;         // 0x0004
        u32 iidr;          // 0x0008
        u32 reserved_0C[29];
        u32 igroupr[32];   // 0x0080
        u32 isenabler[32]; // 0x0100
        u32 icenabler[32]; // 0x0180
        u32 ispendr[32];   // 0x0200
        u32 icpendr[32];   // 0x0280
        u32 isactiver[32]; // 0x0300
        u32 icactiver[32]; // 0x0380
        union {
            u32 words[255];
            u8  bytes[1020];
        } ipriorityr;      // 0x0400
        u32 reserved_7E8[257];
        u32 icfgr[64];     // 0x0C00
        u32 reserved_D00[3264]; // Align to 0x4000
        u64 irouter[1024];  // 0x6000 (GICv3 Routing registers)
    };
    static_assert(sizeof(GicDistributor) <= 0x10000);

    struct GicRedistributor {
        // RD_base (first 64KB)
        u32 ctlr;          // 0x0000
        u32 iidr;          // 0x0004
        u64 typer;         // 0x0008
        u32 statusr;       // 0x0010
        u32 reserved_14[3];
        u32 waker;         // 0x0020
        u32 reserved_24[16375]; // Align to 64KB
        
        // SGI_base (second 64KB)
        u32 reserved_sgi_0[32];
        u32 igroupr0;      // 0x0080
        u32 reserved_sgi_84[31];
        u32 isenabler0;    // 0x0100
        u32 reserved_sgi_104[31];
        u32 icenabler0;    // 0x0180
        u32 reserved_sgi_184[31];
        u32 ispendr0;      // 0x0200
        u32 reserved_sgi_204[31];
        u32 icpendr0;      // 0x0280
        u32 reserved_sgi_284[31];
        u32 isactiver0;    // 0x0300
        u32 reserved_sgi_304[31];
        u32 icactiver0;    // 0x0380
        u32 reserved_sgi_384[31];
        union {
            u32 words[8];
            u8  bytes[32];
        } ipriorityr0;     // 0x0400
        u32 reserved_sgi_420[504];
        u32 icfgr0;        // 0x0C00
        u32 icfgr1;        // 0x0C04
        u32 reserved_sgi_C08[15614]; // Align to 64KB (Total 128KB)
    };
    static_assert(sizeof(GicRedistributor) == 0x20000); // 128KB per core

    struct KInterruptController {
        NON_COPYABLE(KInterruptController);
        NON_MOVEABLE(KInterruptController);
        public:
            static constexpr s32 NumSoftwareInterrupts = 16;
            static constexpr s32 NumLocalInterrupts = NumSoftwareInterrupts + 16;
            static constexpr s32 NumGlobalInterrupts = 988;
            static constexpr s32 NumInterrupts = NumLocalInterrupts + NumGlobalInterrupts;
            static constexpr s32 NumPriorityLevels = 4;
        public:
            struct LocalState {
                u32 isenabler;
                u32 ipriorityr[NumLocalInterrupts / 4];
                u32 icfgr[NumLocalInterrupts / 16];
            };

            struct GlobalState {
                u32 isenabler[NumGlobalInterrupts / 32];
                u32 ipriorityr[NumGlobalInterrupts / 4];
                u64 irouter[NumGlobalInterrupts];
                u32 icfgr[NumGlobalInterrupts / 16];
            };

            enum PriorityLevel : u8 {
                PriorityLevel_High      = 0,
                PriorityLevel_Low       = NumPriorityLevels - 1,
                PriorityLevel_Timer     = 1,
                PriorityLevel_Scheduler = 2,
            };
        private:
            volatile GicDistributor   *m_gicd;
            volatile GicRedistributor *m_gicr; // Pointed to by KMemoryRegionType_InterruptCpuInterface
        public:
            constexpr KInterruptController() : m_gicd(nullptr), m_gicr(nullptr) {}

            void Initialize(s32 core_id);
            void Finalize(s32 core_id);

            void SaveCoreLocal(LocalState *state) const;
            void SaveGlobal(GlobalState *state) const;
            void RestoreCoreLocal(const LocalState *state) const;
            void RestoreGlobal(const GlobalState *state) const;
        public:
            u32 GetIrq() const {
                // Read from GICv3 system register
                uint64_t iar;
                __asm__ volatile("mrs %0, icc_iar1_el1" : "=r"(iar));
                return static_cast<u32>(iar);
            }

            static constexpr s32 ConvertRawIrq(u32 irq) {
                return (irq >= 1020) ? -1 : static_cast<s32>(irq);
            }

            void Enable(s32 irq) const;
            void Disable(s32 irq) const;
            void Clear(s32 irq) const;

            void SetTarget(s32 irq, s32 core_id) const;
            void ClearTarget(s32 irq, s32 core_id) const;

            void SetPriorityLevel(s32 irq, s32 level) const;
            s32 GetPriorityLevel(s32 irq) const;
            void SetPriorityLevel(s32 level) const;

            void SetEdge(s32 irq) const;
            void SetLevel(s32 irq) const;

            void SendInterProcessorInterrupt(s32 irq, u64 core_mask);
            void SendInterProcessorInterrupt(s32 irq);

            void EndOfInterrupt(u32 irq) const {
                // Write to GICv3 system register
                __asm__ volatile("msr icc_eoir1_el1, %0" :: "r"(static_cast<uint64_t>(irq)));
            }

            bool IsInterruptDefined(s32 irq) const {
                const s32 num_interrupts = std::min(32 + 32 * (m_gicd->typer & 0x1F), static_cast<u32>(NumInterrupts));
                return (0 <= irq && irq < num_interrupts);
            }
        public:
            static constexpr ALWAYS_INLINE bool IsSoftware(s32 id) {
                MESOSPHERE_ASSERT(0 <= id && id < NumInterrupts);
                return id < NumSoftwareInterrupts;
            }

            static constexpr ALWAYS_INLINE bool IsLocal(s32 id) {
                MESOSPHERE_ASSERT(0 <= id && id < NumInterrupts);
                return id < NumLocalInterrupts;
            }

            static constexpr ALWAYS_INLINE bool IsGlobal(s32 id) {
                MESOSPHERE_ASSERT(0 <= id && id < NumInterrupts);
                return NumLocalInterrupts <= id;
            }

            static constexpr size_t GetGlobalInterruptIndex(s32 id) {
                MESOSPHERE_ASSERT(IsGlobal(id));
                return id - NumLocalInterrupts;
            }

            static constexpr size_t GetLocalInterruptIndex(s32 id) {
                MESOSPHERE_ASSERT(IsLocal(id));
                return id;
            }
        private:
            static constexpr size_t PriorityShift = BITSIZEOF(u8) - util::CountTrailingZeros(NumPriorityLevels);
            static_assert(PriorityShift < BITSIZEOF(u8));
            static_assert(util::IsPowerOfTwo(NumPriorityLevels));

            static constexpr ALWAYS_INLINE u8 ToGicPriorityValue(s32 level) {
                return (level << PriorityShift) | ((1 << PriorityShift) - 1);
            }

            static constexpr ALWAYS_INLINE s32 FromGicPriorityValue(u8 priority) {
                return (priority >> PriorityShift) & (NumPriorityLevels - 1);
            }

        public:
            void UpdateVirtualAddresses();
        private:
            volatile GicRedistributor *GetRedistributor(s32 core_id) const {
                return m_gicr + core_id;
            }
    };

}
