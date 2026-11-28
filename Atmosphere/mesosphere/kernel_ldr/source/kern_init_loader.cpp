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
#include "kern_init_loader_board_setup.hpp"

/* Necessary for calculating kernelldr size/base for initial identity mapping */
extern "C" {

	extern const u8 __bin_start__[];
    extern const u8 __bin_end__[];

}

namespace ams::kern::init::loader {

    namespace {

        constexpr uintptr_t KernelBaseAlignment  = 0x200000;
        constexpr uintptr_t KernelBaseRangeStart = 0xFFFFFF8000000000;
        constexpr uintptr_t KernelBaseRangeEnd   = 0xFFFFFFFFFFE00000;
        constexpr uintptr_t KernelBaseRangeLast  = KernelBaseRangeEnd - 1;
        static_assert(util::IsAligned(KernelBaseRangeStart, KernelBaseAlignment));
        static_assert(util::IsAligned(KernelBaseRangeEnd, KernelBaseAlignment));
        static_assert(KernelBaseRangeStart <= KernelBaseRangeLast);

        static_assert(InitialProcessBinarySizeMax <= KernelResourceSize);

        constexpr size_t InitialPageTableRegionSizeMax = 2_MB;
        static_assert(InitialPageTableRegionSizeMax < KernelPageTableHeapSize + KernelInitialPageHeapSize);

        /* Global Allocator. */
        constinit KInitialPageAllocator g_initial_page_allocator;

        constinit KInitialPageAllocator::State g_final_page_allocator_state;
        constinit InitialProcessBinaryLayoutWithSize g_initial_process_binary_meta;

        constinit void *g_final_state[2];

        void draw_ldr_stripe(uint32_t y, uint32_t color) {
            volatile uint32_t *fb = reinterpret_cast<volatile uint32_t *>(0x9C000000 + y * 1080 * 4);
            for (int i = 0; i < 1080 * 30; ++i) {
                fb[i] = color;
            }
        }

        struct KernelLayoutInfo {
            char magic[4];
            KernelLayout layout;
        };
        #pragma GCC diagnostic push
        #pragma GCC diagnostic ignored "-Wunused-variable"
        constinit volatile KernelLayoutInfo g_kernel_layout_info = {
            {'L', 'Y', 'T', '1'},
            {}
        };
        #pragma GCC diagnostic pop

        void safe_copy_layout(KernelLayout *dst, const KernelLayout *src) {
            const volatile uint8_t *s = reinterpret_cast<const volatile uint8_t *>(src);
            volatile uint8_t *d = reinterpret_cast<volatile uint8_t *>(dst);
            for (size_t i = 0; i < sizeof(KernelLayout); ++i) {
                d[i] = s[i];
            }
        }

        void RelocateKernelPhysically(uintptr_t &base_address, KernelLayout *&layout, const uintptr_t &ini_base_address) {
            /* Draw Red-Orange at start */
            draw_ldr_stripe(312, 0xFFFF5500);

            /* Copy layout to a writable static variable to avoid modifying read-only kernel memory */
            static KernelLayout local_layout;
            safe_copy_layout(&local_layout, const_cast<const KernelLayout *>(&g_kernel_layout_info.layout));

            /* Redirect the layout pointer to our local writable copy */
            layout = &local_layout;

            /* Draw Orange-Yellow after layout adjustment */
            draw_ldr_stripe(314, 0xFFFFAA00);

            /* On Qualcomm SM8250 (S20), we never relocate the kernel physically. */
            /* We force correct_base to equal base_address to avoid any memmove. */
            const KPhysicalAddress correct_base = base_address;

            /* Draw Yellow-Green after correct_base setup */
            draw_ldr_stripe(316, 0xFFDDAA00);

            if (correct_base != base_address) {
                const uintptr_t diff = GetInteger(correct_base) - base_address;
                const size_t size = layout->rw_end_offset;

                /* Check that the new kernel doesn't overlap with us. */
                MESOSPHERE_INIT_ABORT_UNLESS((GetInteger(correct_base) >= reinterpret_cast<uintptr_t>(__bin_end__)) || (GetInteger(correct_base) + size <= reinterpret_cast<uintptr_t>(__bin_start__)));

                /* Check that the new kernel doesn't overlap with the initial process binary. */
                MESOSPHERE_INIT_ABORT_UNLESS((ini_base_address + InitialProcessBinarySizeMax <= GetInteger(correct_base)) || (GetInteger(correct_base) + size <= ini_base_address));

                /* Conversion from KPhysicalAddress to void * is safe here, because MMU is not set up yet. */
                std::memmove(reinterpret_cast<void *>(GetInteger(correct_base)), reinterpret_cast<void *>(base_address), size);
                base_address += diff;
                layout = reinterpret_cast<KernelLayout *>(reinterpret_cast<uintptr_t>(layout) + diff);
            }

            /* Draw Light Green at end */
            draw_ldr_stripe(318, 0xFF88FF00);
        }

        void SetupInitialIdentityMapping(KInitialPageTable &init_pt, uintptr_t base_address, uintptr_t kernel_size, uintptr_t page_table_region, size_t page_table_region_size, KInitialPageAllocator &allocator, KernelSystemRegisters *sysregs) {
            /* Map in an RWX identity mapping for the kernel. */
            constexpr PageTableEntry KernelRWXIdentityAttribute(PageTableEntry::Permission_KernelRWX, PageTableEntry::PageAttribute_NormalMemory, PageTableEntry::Shareable_InnerShareable, PageTableEntry::MappingFlag_Mapped);
            init_pt.Map(base_address, kernel_size, base_address, KernelRWXIdentityAttribute, allocator, 0);

            /* Map in an RWX identity mapping for kernel_ldr and kernel.bin. */
            constexpr PageTableEntry KernelLdrRWXIdentityAttribute(PageTableEntry::Permission_KernelRWX, PageTableEntry::PageAttribute_NormalMemory, PageTableEntry::Shareable_InnerShareable, PageTableEntry::MappingFlag_Mapped);
            const uintptr_t kernel_ldr_base = util::AlignDown(reinterpret_cast<uintptr_t>(__bin_start__), PageSize);
            const uintptr_t kernel_ldr_size = util::AlignUp(reinterpret_cast<uintptr_t>(__bin_end__), PageSize) - kernel_ldr_base;
            init_pt.Map(kernel_ldr_base, kernel_ldr_size, kernel_ldr_base, KernelLdrRWXIdentityAttribute, allocator, 0);

            /* Map in the page table region as RW- for ourselves. */
            constexpr PageTableEntry PageTableRegionRWAttribute(PageTableEntry::Permission_KernelRW, PageTableEntry::PageAttribute_NormalMemory, PageTableEntry::Shareable_InnerShareable, PageTableEntry::MappingFlag_Mapped);
            init_pt.Map(page_table_region, page_table_region_size, page_table_region, PageTableRegionRWAttribute, allocator, 0);

            /* Map in the physical framebuffer as RW- for diagnostics (bypassing caches) */
            constexpr PageTableEntry FramebufferRWAttribute(PageTableEntry::Permission_KernelRW, PageTableEntry::PageAttribute_NormalMemoryNotCacheable, PageTableEntry::Shareable_InnerShareable, PageTableEntry::MappingFlag_Mapped);
            init_pt.Map(0x9C000000, 0x00A00000, 0x9C000000, FramebufferRWAttribute, allocator, 0);

            /* Y=350: SetupInitialIdentityMapping concluído, antes de ativar MMU */
            draw_ldr_stripe(350, 0xFF00FFFF); // Cyan

            /* Sincronização arquitetural: garantir descritores na DRAM e TLB limpa */
            __asm__ __volatile__("dsb sy" ::: "memory");
            __asm__ __volatile__("tlbi vmalle1is" ::: "memory");
            __asm__ __volatile__("dsb ish; isb" ::: "memory");

            /* Place the L1 table addresses in the relevant system registers. */
            cpu::SetTtbr0El1(init_pt.GetTtbr0L1TableAddress());
            cpu::SetTtbr1El1(init_pt.GetTtbr1L1TableAddress());

            /* Setup MAIR_EL1, TCR_EL1. */
            constexpr u64 MairValue = 0x0000000044FF0400ul;
            constexpr u64 TcrValue  = 0x00000011B5193519ul;
            cpu::MemoryAccessIndirectionRegisterAccessor(MairValue).Store();
            cpu::TranslationControlRegisterAccessor(TcrValue).Store();

            /* Ensure that our configuration takes before proceeding. */
            cpu::EnsureInstructionConsistency();

            /* Perform board-specific setup. */
            PerformBoardSpecificSetup();

            /* Y=360: Imediatamente antes de escrever SCTLR_EL1 com M=1 */
            draw_ldr_stripe(360, 0xFFFFFF00); // Yellow

            /* Sincronização arquitetural: drenar escrita do FB antes de ativar MMU */
            __asm__ __volatile__("dsb sy; isb" ::: "memory");

            /* Setup SCTLR_EL1. */
            constexpr u64 SctlrValue = 0x0000000034D5D92Dul;
            cpu::SetSctlrEl1(SctlrValue);
            cpu::InstructionMemoryBarrier();

            /* Y=370: Imediatamente depois da ativação da MMU */
            draw_ldr_stripe(370, 0xFF00FF00); // Green

            /* Y=380: Primeiro acesso à memória após MMU */
            draw_ldr_stripe(380, 0xFFFFFFFF); // White

            /* Setup the system registers for other cores. */
            sysregs->ttbr0_el1 = init_pt.GetTtbr0L1TableAddress();
            sysregs->ttbr1_el1 = init_pt.GetTtbr1L1TableAddress();
            sysregs->tcr_el1   = TcrValue;
            sysregs->mair_el1  = MairValue;
            sysregs->sctlr_el1 = SctlrValue | 0x80000;

            /* Y=390: Acesso concluído */
            draw_ldr_stripe(390, 0xFF800080); // Purple
        }

        KVirtualAddress GetRandomKernelBaseAddress(KInitialPageTable &page_table, KPhysicalAddress phys_base_address, size_t kernel_size) {
            /* On Qualcomm SM8250 (S20), we bypass KASLR random generation to avoid SMC crashes. */
            MESOSPHERE_UNUSED(page_table);
            MESOSPHERE_UNUSED(kernel_size);
            const uintptr_t kernel_offset = GetInteger(phys_base_address) % KernelBaseAlignment;
            const KVirtualAddress kernel_region_start = KernelBaseRangeStart;
            return kernel_region_start + kernel_offset;
        }

    }

        struct MainResult {
            uintptr_t phys_to_virt_diff;
            void **final_state;
        };

        MainResult Main(uintptr_t base_address, KernelLayout *layout, uintptr_t ini_base_address) {
            /* Align base_address down to PageSize (4KB) to compensate for the 64-byte ARM64 Image header */
            base_address = util::AlignDown(base_address, PageSize);

            /* Y=310: entrada de loader::Main() */
            draw_ldr_stripe(310, 0xFFFF00FF); // Magenta

            /* Relocate the kernel to the correct physical base address. */
            RelocateKernelPhysically(base_address, layout, ini_base_address);

            /* Y=320: retorno de RelocateKernelPhysically() */
            draw_ldr_stripe(320, 0xFF00FF00); // Green

            /* Validate kernel layout. */
            const uintptr_t rx_offset      = layout->rx_offset;
            const uintptr_t rx_end_offset  = layout->rx_end_offset;
            const uintptr_t ro_offset      = layout->ro_offset;
            const uintptr_t ro_end_offset  = layout->ro_end_offset;
            const uintptr_t rw_offset      = layout->rw_offset;
            const uintptr_t bss_end_offset = layout->bss_end_offset;
            MESOSPHERE_INIT_ABORT_UNLESS(util::IsAligned(rx_offset,      PageSize));
            MESOSPHERE_INIT_ABORT_UNLESS(util::IsAligned(rx_end_offset,  PageSize));
            MESOSPHERE_INIT_ABORT_UNLESS(util::IsAligned(ro_offset,      PageSize));
            MESOSPHERE_INIT_ABORT_UNLESS(util::IsAligned(ro_end_offset,  PageSize));
            MESOSPHERE_INIT_ABORT_UNLESS(util::IsAligned(rw_offset,      PageSize));
            MESOSPHERE_INIT_ABORT_UNLESS(util::IsAligned(bss_end_offset, PageSize));
            const uintptr_t bss_offset            = layout->bss_offset;
            const uintptr_t resource_offset       = layout->resource_offset;
            const uintptr_t dynamic_offset        = layout->dynamic_offset;
            const uintptr_t init_array_offset     = layout->init_array_offset;
            const uintptr_t init_array_end_offset = layout->init_array_end_offset;
            const uintptr_t sysreg_offset         = layout->sysreg_offset;

            /* Y=330: validação de layout concluída */
            draw_ldr_stripe(330, 0xFF0000FF); // Blue

            /* Setup the INI1 header in memory for the kernel. */
            {
                const uintptr_t embedded_ini_phys_addr = (ini_base_address < base_address) ? (base_address + ini_base_address) : ini_base_address;
                const InitialProcessBinaryHeader *ini_header = reinterpret_cast<const InitialProcessBinaryHeader *>(embedded_ini_phys_addr);
                size_t ini_size = 0;
                if (ini_header->magic == InitialProcessBinaryMagic && (ini_size = ini_header->size) <= InitialProcessBinarySizeMax) {
                }
                const size_t aligned_ini_size = util::AlignUp(ini_size, PageSize);

                /* Determine destination: standard User Pool location at top of DRAM */
                InitialProcessBinaryLayout target_layout;
                KSystemControl::Init::GetInitialProcessBinaryLayout(&target_layout, base_address);
                const uintptr_t target_ini_phys_addr = target_layout.address;

                /* Copy embedded INI from kernel image to the top of user DRAM pool */
                if (aligned_ini_size > 0 && embedded_ini_phys_addr != target_ini_phys_addr) {
                    std::memmove(reinterpret_cast<void *>(target_ini_phys_addr), reinterpret_cast<const void *>(embedded_ini_phys_addr), aligned_ini_size);
                }

                g_initial_process_binary_meta.layout.address      = target_ini_phys_addr;
                g_initial_process_binary_meta.layout._08          = 0;
                g_initial_process_binary_meta.layout.kern_address = base_address;
                g_initial_process_binary_meta.size                = aligned_ini_size;
            }

            const size_t resource_region_size = KernelResourceSize;
            const uintptr_t resource_end_address  = base_address + resource_offset + resource_region_size;

            /* We want to start allocating page tables at the end of the resource region. */
            g_initial_page_allocator.Initialize(resource_end_address);

            /* Y=340: inicialização do page allocator concluída */
            draw_ldr_stripe(340, 0xFFFF8C00); // Dark Orange

            /* Make a new page table for TTBR1_EL1. */
            KInitialPageTable init_pt(KernelBaseRangeStart, KernelBaseRangeLast, g_initial_page_allocator);

            /* Setup initial identity mapping. TTBR1 table passed by reference. */
            SetupInitialIdentityMapping(init_pt, base_address, bss_end_offset, resource_end_address, InitialPageTableRegionSizeMax, g_initial_page_allocator, reinterpret_cast<KernelSystemRegisters *>(base_address + sysreg_offset));

            /* Generate a random slide for the kernel's base address. */
            const KVirtualAddress virtual_base_address = GetRandomKernelBaseAddress(init_pt, base_address, bss_end_offset);

            /* Y=400: início do mapeamento virtual do kernel */
            draw_ldr_stripe(400, 0xFF00FFFF); // Cyan

            /* Map kernel .text as R-X. */
            constexpr PageTableEntry KernelTextAttribute(PageTableEntry::Permission_KernelRX, PageTableEntry::PageAttribute_NormalMemory, PageTableEntry::Shareable_InnerShareable, PageTableEntry::MappingFlag_Mapped);
            init_pt.Map(virtual_base_address + rx_offset, rx_end_offset - rx_offset, base_address + rx_offset, KernelTextAttribute, g_initial_page_allocator, 0);

            /* Map kernel .rodata and .rwdata as RW-. */
            constexpr PageTableEntry KernelRoDataAttribute(PageTableEntry::Permission_KernelR, PageTableEntry::PageAttribute_NormalMemory, PageTableEntry::Shareable_InnerShareable, PageTableEntry::MappingFlag_Mapped);
            constexpr PageTableEntry KernelRwDataAttribute(PageTableEntry::Permission_KernelRW, PageTableEntry::PageAttribute_NormalMemory, PageTableEntry::Shareable_InnerShareable, PageTableEntry::MappingFlag_Mapped);
            init_pt.Map(virtual_base_address + ro_offset, ro_end_offset - ro_offset, base_address + ro_offset, KernelRwDataAttribute, g_initial_page_allocator, 0);
            init_pt.Map(virtual_base_address + rw_offset, bss_end_offset - rw_offset, base_address + rw_offset, KernelRwDataAttribute, g_initial_page_allocator, 0);

            /* Y=410: mapeamento virtual concluído */
            draw_ldr_stripe(410, 0xFFFFFF00); // Yellow

            /* Invalidate TLB to make sure new mappings are visible to the MMU. */
            cpu::DataSynchronizationBarrierInnerShareable();
            cpu::InvalidateEntireTlb();
            cpu::InstructionMemoryBarrier();

            /* Y=420: TLBI/DSB/ISB concluídos */
            draw_ldr_stripe(420, 0xFF00FF00); // Green

            /* Y=430: imediatamente antes de ApplyRelocations(kernel) */
            draw_ldr_stripe(430, 0xFFFFA500); // Orange

            /* Apply relocations to the kernel. */
            const Elf::Dyn *kernel_dynamic = reinterpret_cast<const Elf::Dyn *>(GetInteger(virtual_base_address) + dynamic_offset);
            Elf::ApplyRelocations(GetInteger(virtual_base_address), kernel_dynamic);

            /* Y=440: ApplyRelocations(kernel) concluído */
            draw_ldr_stripe(440, 0xFFFF00FF); // Magenta

            /* Y=450: imediatamente antes da limpeza do BSS */
            draw_ldr_stripe(450, 0xFF00FFFF); // Cyan

            /* Clear kernel .bss using a safe volatile u64 loop. */
            {
                volatile u64 *bss_ptr = reinterpret_cast<volatile u64 *>(GetVoidPointer(virtual_base_address + bss_offset));
                size_t bss_size_u64 = (bss_end_offset - bss_offset) / sizeof(u64);
                for (size_t i = 0; i < bss_size_u64; ++i) {
                    bss_ptr[i] = 0;
                }
            }

            /* Y=460: limpeza do BSS concluída */
            draw_ldr_stripe(460, 0xFFFFFFFF); // White

            /* Y=500: imediatamente antes de CallInitArrayFuncs() */
            draw_ldr_stripe(500, 0xFFFFA500); // Orange

            /* Call the kernel's init array functions with diagnostic tracking. */
            /* NOTE: The kernel does this after reprotecting .rodata, but we do it before. */
            /* This allows our global constructors to edit .rodata, which is valuable for editing the SVC tables to support older firmwares' ABIs. */
            {
                const uintptr_t init_array_start = GetInteger(virtual_base_address) + init_array_offset;
                const uintptr_t init_array_end   = GetInteger(virtual_base_address) + init_array_end_offset;
                size_t entry_idx = 0;
                for (uintptr_t cur_entry = init_array_start; cur_entry < init_array_end; cur_entry += sizeof(void *), ++entry_idx) {
                    if (entry_idx == 0) {
                        draw_ldr_stripe(510, 0xFF00FFFF); // Cyan (before entry 1)
                    } else if (entry_idx == 1) {
                        draw_ldr_stripe(530, 0xFFFFFF00); // Yellow (before entry 2)
                    }

                    (*(void (**)())(cur_entry))();

                    if (entry_idx == 0) {
                        draw_ldr_stripe(520, 0xFF00FF00); // Green (after entry 1)
                    } else if (entry_idx == 1) {
                        draw_ldr_stripe(540, 0xFFFFFFFF); // White (after entry 2)
                    }
                }
            }

            /* Reprotect .rodata as R-- */
            init_pt.Reprotect(virtual_base_address + ro_offset, ro_end_offset - ro_offset, KernelRwDataAttribute, KernelRoDataAttribute);

            /* Milestone 5: Init array and reprotect finished, about to return to assembly */
            draw_ldr_stripe(550, 0xFF800080); // Purple

            /* Return phys_to_virt_diff in x0 (g_final_state is captured by GetFinalState after stack allocation). */
            return { GetInteger(virtual_base_address) - base_address, nullptr };
        }

    KPhysicalAddress AllocateKernelInitStack() {
        return g_initial_page_allocator.Allocate(PageSize) + PageSize;
    }

    void **GetFinalState() {
        /* Get final page allocator state. */
        g_initial_page_allocator.GetFinalState(std::addressof(g_final_page_allocator_state));

        /* Setup final kernel loader state. */
        g_final_state[0] = std::addressof(g_final_page_allocator_state);
        g_final_state[1] = std::addressof(g_initial_process_binary_meta);

        return g_final_state;
    }

}