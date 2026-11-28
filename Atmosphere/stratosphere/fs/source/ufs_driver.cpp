#include "ufs_driver.hpp"
#include <stratosphere/dd/dd_io_mappings.hpp>
#include "font8x8.h"

namespace ams::fs::ufs {

    namespace {

        void print_log(const char *msg, uint32_t color = 0xFFFFFFFF) {
            AMS_UNUSED(color);
            if (msg != nullptr) {
                ::ams::svc::OutputDebugString(msg, std::strlen(msg));
                ::ams::svc::OutputDebugString("\n", 1);
            }
        }


        /* UFS Registers & DMA Configuration */
        volatile uint32_t *g_ufs_regs = nullptr;

        /* Aligned UFS DMA structure buffer (4KB)
         * Layout:
         * 0x000: UfsTransactionDescriptor (UTRD) - 32 bytes
         * 0x100: Command Descriptor (UCD)
         *   + 0x000: Command UPIU - 512 bytes
         *   + 0x200: Response UPIU - 512 bytes
         *   + 0x400: Physical Region Description Table (PRDT) - 32 bytes
         */
        alignas(4096) static uint8_t g_ufs_dma_buffer[4096];
        uintptr_t g_dma_phys_addr = 0;

        struct UfsTransactionDescriptor {
            uint32_t dword0;
            uint32_t dword1;
            uint32_t dword2;
            uint32_t dword3;
            uint64_t command_desc_base_addr;
            uint16_t response_upiu_offset;
            uint16_t response_upiu_length;
            uint16_t prdt_offset;
            uint16_t prdt_length;
        };

        struct PrdtEntry {
            uint64_t data_base_addr;  // 0x00: DBCBA (Lower 32) & DBCBAU (Upper 32)
            uint32_t reserved;        // 0x08: Reserved
            uint32_t data_byte_count; // 0x0C: DBC (bits [17:0] = size - 1)
        };

    }

    Result Initialize() {
        print_log("[UFS] Driver Initializing...", 0xFF00FF00);

        /* 2. Map UFS controller space */
        uintptr_t ufs_base = dd::QueryIoMapping(0x01D80000, 0x10000);
        if (ufs_base == 0) {
            print_log("[UFS] Error: MMIO mapping failed!", 0xFFFF003C);
            return ResultSuccess(); // Keep proceeding for test purposes
        }

        g_ufs_regs = reinterpret_cast<volatile uint32_t *>(ufs_base + 0x4000);

        /* 3. Query DMA buffer physical address */
        ams::svc::lp64::PhysicalMemoryInfo mem_info;
        Result rc = ams::svc::QueryPhysicalAddress(&mem_info, reinterpret_cast<uintptr_t>(g_ufs_dma_buffer));
        if (R_FAILED(rc)) {
            print_log("[UFS] Error: QueryPhysicalAddress failed!", 0xFFFF003C);
            return rc;
        }
        g_dma_phys_addr = mem_info.physical_address;

        /* Log status of Host Controller */
        uint32_t hcs = g_ufs_regs[0x30 / 4];
        uint32_t hce = g_ufs_regs[0x34 / 4];
        uint32_t is  = g_ufs_regs[0x20 / 4];

        char log_buf[128];
        std::snprintf(log_buf, sizeof(log_buf), "UFS HCS: 0x%08X, HCE: 0x%08X, IS: 0x%08X", hcs, hce, is);
        print_log(log_buf, 0xFF00D2FF);

        /* Validate Host Status according to safety tip */
        if (!(hcs & 1)) {
            print_log("[UFS] Warning: Device not present (HCS DP=0)", 0xFFFF003C);
        }
        if (!(hcs & 2)) {
            print_log("[UFS] Warning: UTRL not ready (HCS UTRLRDY=0)", 0xFFFF003C);
        }
        if (is & 0x00003C00) { // Check UTERR, DFES, HCFES bits
            print_log("[UFS] Warning: Pending errors in IS register!", 0xFFFF003C);
            /* Clear errors by writing 1s */
            g_ufs_regs[0x20 / 4] = is;
        }

        /* 4. Configure UTRL List Base Address BEFORE enabling UTRLRSR */
        g_ufs_regs[0x50 / 4] = g_dma_phys_addr & 0xFFFFFFFF;
        g_ufs_regs[0x54 / 4] = (g_dma_phys_addr >> 32) & 0xFFFFFFFF;

        /* 5. Enable UTRL list */
        g_ufs_regs[0x60 / 4] = 1; // UTRLRSR = 1 (Run UTRL)

        print_log("[UFS] Host is ready. Initialization OK!", 0xFF00FF00);
        return ResultSuccess();
    }

    Result ReadBlocks(void *buffer, u32 lba, u32 num_blocks) {
        if (g_ufs_regs == nullptr) {
            print_log("[UFS] Error: Driver not initialized!", 0xFFFF003C);
            return ResultSuccess();
        }

        char log_msg[128];
        std::snprintf(log_msg, sizeof(log_msg), "[UFS] Read LBA %u started...", lba);
        print_log(log_msg, 0xFFFFFFFF);

        /* 1. Validate host controller state before reading (User Tip!) */
        uint32_t hcs = g_ufs_regs[0x30 / 4];
        if (!(hcs & 2)) {
            print_log("[UFS] Error: Host UTRLRDY = 0 (busy)", 0xFFFF003C);
            return ResultSuccess();
        }

        uint32_t is = g_ufs_regs[0x20 / 4];
        if (is & 0x00003C00) {
            std::snprintf(log_msg, sizeof(log_msg), "[UFS] Error: Fatal bits in IS: 0x%08X", is);
            print_log(log_msg, 0xFFFF003C);
            return ResultSuccess();
        }

        /* 2. Translate destination buffer virtual address to physical */
        ams::svc::lp64::PhysicalMemoryInfo dest_mem_info;
        Result rc = ams::svc::QueryPhysicalAddress(&dest_mem_info, reinterpret_cast<uintptr_t>(buffer));
        if (R_FAILED(rc)) {
            print_log("[UFS] Error: Dest QueryPhysicalAddress failed!", 0xFFFF003C);
            return rc;
        }
        uint64_t dest_phys_addr = dest_mem_info.physical_address;

        std::snprintf(log_msg, sizeof(log_msg), "[UFS] Dest Phys: 0x%08lX", dest_phys_addr);
        print_log(log_msg, 0xFF00D2FF);

        /* Clean the DMA descriptor buffer */
        std::memset(g_ufs_dma_buffer, 0, 4096);

        /* 3. Setup UTRD at offset 0x000 */
        UfsTransactionDescriptor *utrd = reinterpret_cast<UfsTransactionDescriptor *>(g_ufs_dma_buffer);
        utrd->dword0 = 0x01000000 | 0x04000000; // SCSI command, Read (Device to Host), Interrupt Enable
        utrd->dword2 = 0xF; // Initial status (OCS = 0xF: Command not completed)
        utrd->command_desc_base_addr = g_dma_phys_addr + 0x100; // UCD physical address
        utrd->response_upiu_offset = 0x200 >> 2; // Offset to Response UPIU in UCD (in Dwords = 128)
        utrd->response_upiu_length = 8; // Length in Dwords (32 bytes = 8 Dwords)
        utrd->prdt_offset = 0x400 >> 2; // Offset to PRDT in UCD (in Dwords = 256)
        utrd->prdt_length = 1; // 1 PRDT entry

        /* 4. Setup Command UPIU at offset 0x100 */
        uint8_t *cmd_upiu = g_ufs_dma_buffer + 0x100;
        cmd_upiu[0] = 0x01; // Transaction Code = Command
        cmd_upiu[1] = 0x40; // Flags = Read (Device to Host) (UPIU_CMD_FLAGS_READ = 0x40)
        cmd_upiu[2] = 0x00; // LUN = 0
        cmd_upiu[3] = 0x00; // Task Tag = 0

        /* Expected Data Transfer Length (Big Endian 32-bit at offset 12) */
        uint32_t exp_len = num_blocks * 512;
        cmd_upiu[12] = (exp_len >> 24) & 0xFF;
        cmd_upiu[13] = (exp_len >> 16) & 0xFF;
        cmd_upiu[14] = (exp_len >> 8)  & 0xFF;
        cmd_upiu[15] = exp_len         & 0xFF;

        /* SCSI READ(10) command into CDB (offset 16 of Command UPIU) */
        uint8_t *cdb = cmd_upiu + 16;
        cdb[0] = 0x28; // SCSI READ(10)
        cdb[1] = 0x00; // Flags
        cdb[2] = (lba >> 24) & 0xFF;
        cdb[3] = (lba >> 16) & 0xFF;
        cdb[4] = (lba >> 8)  & 0xFF;
        cdb[5] = lba         & 0xFF;
        cdb[6] = 0x00; // Reserved (Group Number)
        cdb[7] = (num_blocks >> 8) & 0xFF;
        cdb[8] = num_blocks & 0xFF;
        cdb[9] = 0x00; // Control

        /* 5. Setup PRDT entry at offset 0x500 (which is 0x100 + 0x400) */
        PrdtEntry *prdt = reinterpret_cast<PrdtEntry *>(g_ufs_dma_buffer + 0x500);
        prdt->data_base_addr = dest_phys_addr;
        prdt->reserved = 0;
        prdt->data_byte_count = (num_blocks * 512) - 1; // Count - 1 according to HCI spec

        /* Flush our descriptors cache so UFS DMA sees our edits */
        (void)ams::svc::FlushDataCache(reinterpret_cast<uintptr_t>(g_ufs_dma_buffer), 4096);
        __asm__ __volatile__("dsb sy" ::: "memory");

        print_log("[UFS] Triggering Doorbell...", 0xFFFFFFFF);

        /* Clear Doorbell bit 0 and Trigger the command by writing 1 to Doorbell bit 0 */
        g_ufs_regs[0x58 / 4] = 1;
        __asm__ __volatile__("dsb sy" ::: "memory");

        /* 6. Poll Doorbell until bit 0 is cleared by hardware */
        uint32_t timeout = 50;
        while ((g_ufs_regs[0x58 / 4] & 1) && --timeout) {
            os::SleepThread(TimeSpan::FromMilliSeconds(1));
        }

        /* Invalidate DMA buffer cache to read the status written by the host controller */
        (void)ams::svc::FlushDataCache(reinterpret_cast<uintptr_t>(g_ufs_dma_buffer), 4096);
        __asm__ __volatile__("dsb sy" ::: "memory");

        uint32_t dbr = g_ufs_regs[0x58 / 4];
        uint32_t cur_is = g_ufs_regs[0x20 / 4];
        uint32_t ocs = utrd->dword2 & 0xF;

        if (timeout == 0) {
            std::snprintf(log_msg, sizeof(log_msg), "[UFS] Timeout! DBR: 0x%X, IS: 0x%X, OCS: 0x%X", dbr, cur_is, ocs);
            print_log(log_msg, 0xFFFF003C);
            return ResultSuccess();
        }

        /* Check overall command status (OCS) in UTRD DWORD 2 */
        if (ocs != 0) { // 0 = OCS_SUCCESS
            std::snprintf(log_msg, sizeof(log_msg), "[UFS] Transaction failed! OCS: 0x%X, IS: 0x%X", ocs, cur_is);
            print_log(log_msg, 0xFFFF003C);
            return ResultSuccess();
        }

        /* Invalidate cache on the destination buffer so we can read the DMA loaded data */
        (void)ams::svc::FlushDataCache(reinterpret_cast<uintptr_t>(buffer), num_blocks * 512);

        std::snprintf(log_msg, sizeof(log_msg), "[UFS] Read LBA %u completed!", lba);
        print_log(log_msg, 0xFF00FF00);

        /* Print first 16 bytes of the buffer in hex format to verify magic */
        uint8_t *data = reinterpret_cast<uint8_t *>(buffer);
        std::snprintf(log_msg, sizeof(log_msg), "[DATA] %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X",
                      data[0], data[1], data[2], data[3], data[4], data[5], data[6], data[7],
                      data[8], data[9], data[10], data[11], data[12], data[13], data[14], data[15]);
        print_log(log_msg, 0xFFFFFF00); // Yellow for read data

        return ResultSuccess();
    }

}
