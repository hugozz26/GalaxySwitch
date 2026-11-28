/*
 * kern_k_memory_layout.board.qualcomm_sm8250.cpp
 * Qualcomm Snapdragon 865 (SM8250) Physical Memory Layout
 * Horizon OS Port Project
 */

#include <mesosphere.hpp>

namespace ams::kern::init {
    inline void DrawDebugStripe(int y, uint32_t color) {
        KVirtualAddress fb_virt = KMemoryLayout::GetLinearVirtualAddress(KPhysicalAddress(0x9C000000ULL));
        uintptr_t fb_addr = GetInteger(fb_virt) != 0 ? GetInteger(fb_virt) : 0x9C000000ULL;
        volatile uint32_t *fb = reinterpret_cast<volatile uint32_t *>(fb_addr + 1080 * y * 4);
        for (int i = 0; i < 1080 * 30; ++i) {
            fb[i] = color;
        }
    }
}

namespace ams::kern {

    namespace {

        constexpr size_t ReservedEarlyDramSize  = 0x60000;

        template<typename... T> requires (std::same_as<T, KMemoryRegionAttr> && ...)
        constexpr ALWAYS_INLINE KMemoryRegionType GetMemoryRegionType(KMemoryRegionType base, T... attr) {
            return util::FromUnderlying<KMemoryRegionType>(util::ToUnderlying(base) | (util::ToUnderlying<T>(attr) | ...));
        }

        void InsertPoolPartitionRegionIntoBothTrees(size_t start, size_t size, KMemoryRegionType phys_type, KMemoryRegionType virt_type, u32 &cur_attr) {
            const u32 attr = cur_attr++;
            const uintptr_t virt_start = GetInteger(KMemoryLayout::GetLinearVirtualAddress(KPhysicalAddress(start)));

            MESOSPHERE_INIT_ABORT_UNLESS(KMemoryLayout::GetPhysicalMemoryRegionTree().Insert(start, size, phys_type, attr));
            KMemoryRegion *phys = KMemoryLayout::GetPhysicalMemoryRegionTree().FindModifiable(start);
            if (phys != nullptr) {
                phys->SetPairAddress(virt_start);
            }

            MESOSPHERE_INIT_ABORT_UNLESS(KMemoryLayout::GetVirtualMemoryRegionTree().Insert(virt_start, size, virt_type, attr));
            KMemoryRegion *virt = KMemoryLayout::GetVirtualMemoryRegionTree().FindModifiable(virt_start);
            if (virt != nullptr) {
                virt->SetPairAddress(start);
            }
        }

    }

    namespace init {

        void SetupDevicePhysicalMemoryRegions() {
            /* Map GICD (Distributor) */
            MESOSPHERE_INIT_ABORT_UNLESS(KMemoryLayout::GetPhysicalMemoryRegionTree().Insert(
                0x17A00000, 0x10000,  
                GetMemoryRegionType(KMemoryRegionType_InterruptDistributor, KMemoryRegionAttr_ShouldKernelMap)
            ));

            /* Map GICR (Redistributors) using KMemoryRegionType_InterruptCpuInterface */
            MESOSPHERE_INIT_ABORT_UNLESS(KMemoryLayout::GetPhysicalMemoryRegionTree().Insert(
                0x17A60000, 0x100000, // 1MB for GICR
                GetMemoryRegionType(KMemoryRegionType_InterruptCpuInterface, KMemoryRegionAttr_ShouldKernelMap)
            ));

            /* Map UFS Host Controller (0x01D80000 - 0x01D90000) */
            MESOSPHERE_INIT_ABORT_UNLESS(KMemoryLayout::GetPhysicalMemoryRegionTree().Insert(
                0x01D80000, 0x10000,
                KMemoryRegionType_Uart
            ));
        }

        void SetupDramPhysicalMemoryRegions() {
            const size_t intended_memory_size                   = KSystemControl::Init::GetIntendedMemorySize();
            const KPhysicalAddress physical_memory_base_address = KSystemControl::Init::GetKernelPhysicalBaseAddress(ams::kern::MainMemoryAddress);

            /* Insert DRAM blocks into the tree. RAM base is 0x80000000 */
            MESOSPHERE_INIT_ABORT_UNLESS(KMemoryLayout::GetPhysicalMemoryRegionTree().Insert(GetInteger(physical_memory_base_address), intended_memory_size,  KMemoryRegionType_Dram));

            /* Protect lower DRAM containing kernel, stacks, slab, and page tables (0x80000000..0x9C000000) as DramReservedEarly */
            MESOSPHERE_INIT_ABORT_UNLESS(KMemoryLayout::GetPhysicalMemoryRegionTree().Insert(GetInteger(physical_memory_base_address), 0x1C000000, KMemoryRegionType_DramReservedEarly));

            /* Protect S20 FE Framebuffer Carveout (0x9C000000, 10MB) from being allocated as free pool RAM */
            /* Mark as LinearMapped + Uncached so linear mapping creates Non-Cacheable page tables in TTBR1 */
            /* This makes all CPU writes to the framebuffer go directly to DRAM, visible to DPU immediately */
            MESOSPHERE_INIT_ABORT_UNLESS(KMemoryLayout::GetPhysicalMemoryRegionTree().Insert(
                0x9C000000, 0x00A00000,
                GetMemoryRegionType(KMemoryRegionType_DramReservedEarly, KMemoryRegionAttr_LinearMapped, KMemoryRegionAttr_Uncached)
            ));
        }

        void SetupPoolPartitionMemoryRegions() {
            /* Stripe 1160 Yellow: Sanity Check for Flash Verification */
            DrawDebugStripe(1160, 0xFFFFFF00);

            /* Start by identifying the extents of the DRAM memory region. */
            const auto dram_extents = KMemoryLayout::GetMainMemoryPhysicalExtents();
            MESOSPHERE_INIT_ABORT_UNLESS(dram_extents.GetEndAddress() != 0);

            u32 next_pool_attr = 0;
            size_t total_overhead_size = 0;

            /* Find the main high DRAM pool partitions region (0x9CA00000..0x180000000). */
            const KMemoryRegion *pool_partitions_region = nullptr;
            for (const auto &region : KMemoryLayout::GetPhysicalMemoryRegionTree()) {
                if (region.GetType() == KMemoryRegionType_DramPoolPartition && region.GetEndAddress() == dram_extents.GetEndAddress()) {
                    pool_partitions_region = &region;
                    break;
                }
            }
            MESOSPHERE_INIT_ABORT_UNLESS(pool_partitions_region != nullptr);

            const uintptr_t pool_partitions_start = pool_partitions_region->GetAddress();
            const uintptr_t pool_end              = pool_partitions_region->GetEndAddress();

            /* Stripe 1170 Green: kernel_dram_region found */
            DrawDebugStripe(1170, 0xFF00FF00);

            /* Setup the pool partition layouts. */
            const size_t total_avail_pool_size = (pool_end > pool_partitions_start) ? (pool_end - pool_partitions_start) : 0;
            const size_t application_pool_size       = std::min<size_t>(KSystemControl::Init::GetApplicationPoolSize(), total_avail_pool_size - 128_MB);
            const size_t applet_pool_size            = KSystemControl::Init::GetAppletPoolSize();
            const size_t unsafe_system_pool_min_size = KSystemControl::Init::GetMinimumNonSecureSystemPoolSize();

            /* Decide on starting addresses for our pools. */
            const uintptr_t application_pool_start   = pool_end - application_pool_size;
            const uintptr_t applet_pool_start        = application_pool_start - applet_pool_size;
            const uintptr_t unsafe_system_pool_start = util::AlignDown(applet_pool_start - unsafe_system_pool_min_size, PageSize);
            const size_t    unsafe_system_pool_size  = applet_pool_start - unsafe_system_pool_start;

            /* Insert the application pool. */
            if (application_pool_size > 0) {
                InsertPoolPartitionRegionIntoBothTrees(application_pool_start, application_pool_size, KMemoryRegionType_DramApplicationPool, KMemoryRegionType_VirtualDramApplicationPool, next_pool_attr);
                total_overhead_size += KMemoryManager::CalculateManagementOverheadSize(application_pool_size);
            }

            /* Insert the applet pool. */
            if (applet_pool_size > 0) {
                InsertPoolPartitionRegionIntoBothTrees(applet_pool_start, applet_pool_size, KMemoryRegionType_DramAppletPool, KMemoryRegionType_VirtualDramAppletPool, next_pool_attr);
                total_overhead_size += KMemoryManager::CalculateManagementOverheadSize(applet_pool_size);
            }

            /* Insert the nonsecure system pool. */
            if (unsafe_system_pool_size > 0) {
                InsertPoolPartitionRegionIntoBothTrees(unsafe_system_pool_start, unsafe_system_pool_size, KMemoryRegionType_DramSystemNonSecurePool, KMemoryRegionType_VirtualDramSystemNonSecurePool, next_pool_attr);
                total_overhead_size += KMemoryManager::CalculateManagementOverheadSize(unsafe_system_pool_size);
            }

            /* Determine final total overhead size. */
            const size_t system_pool_raw_size = (unsafe_system_pool_start > pool_partitions_start) ? (unsafe_system_pool_start - pool_partitions_start) : 0;
            if (system_pool_raw_size > total_overhead_size) {
                total_overhead_size += KMemoryManager::CalculateManagementOverheadSize(system_pool_raw_size - total_overhead_size);
            }

            /* Insert the system pool. */
            const uintptr_t system_pool_start = pool_partitions_start + total_overhead_size;
            if (unsafe_system_pool_start > system_pool_start) {
                const size_t system_pool_size = unsafe_system_pool_start - system_pool_start;
                if (system_pool_size > 0) {
                    InsertPoolPartitionRegionIntoBothTrees(system_pool_start, system_pool_size, KMemoryRegionType_DramSystemPool, KMemoryRegionType_VirtualDramSystemPool, next_pool_attr);
                }
            }

            /* Insert the pool management region. */
            if (total_overhead_size > 0) {
                const uintptr_t pool_management_start = pool_partitions_start;
                const size_t    pool_management_size  = total_overhead_size;
                u32 pool_management_attr = 0;
                InsertPoolPartitionRegionIntoBothTrees(pool_management_start, pool_management_size, KMemoryRegionType_DramPoolManagement, KMemoryRegionType_VirtualDramPoolManagement, pool_management_attr);
            }

            /* Stripe 1180 Cyan: SetupPoolPartitionMemoryRegions Completed! */
            DrawDebugStripe(1180, 0xFF00FFFF);
        }

    }

}
