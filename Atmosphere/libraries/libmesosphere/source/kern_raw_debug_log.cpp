/*
 * kern_raw_debug_log.cpp
 * Ultra-lightweight debug logging for Horizon OS / SM8250 port.
 *
 * DRAM buffer at physical 0x9C800000 (offset 8MB into framebuffer region).
 * This region corresponds to pixel rows ~1927+ of the 2400-tall display,
 * which is NOT used by any diagnostic stripes (Y=1200..1700) or text console (Y=0..450).
 *
 * The buffer is NOT used by:
 *   - Kernel BSS/Data (loaded at DRAM base 0x80000000 + kernel offset)
 *   - Page tables (allocated from pool partitions)
 *   - DTB / ramdisk (not loaded by our boot flow)
 *   - GIC MMIO (at 0x17A00000, not in DRAM)
 *   - Pool partitions (allocated from DRAM well above kernel)
 *
 * Buffer format: raw ASCII text with a 16-byte header.
 *   Offset 0x00: magic "HLOG" (4 bytes)
 *   Offset 0x04: write offset (4 bytes, little-endian)
 *   Offset 0x08: reserved (8 bytes)
 *   Offset 0x10: log text data (65520 bytes)
 */

#include <mesosphere.hpp>
#include <mesosphere/kern_raw_debug_log.hpp>
#include <mesosphere/kern_screen_console.hpp>

namespace ams::kern::debug {

    namespace {

        constexpr uintptr_t LogBufferPhysAddr = 0x9C800000ULL;
        constexpr size_t    LogBufferSize     = 0x10000; /* 64KB */
        constexpr size_t    LogHeaderSize     = 0x10;    /* 16-byte header */
        constexpr size_t    LogDataSize       = LogBufferSize - LogHeaderSize;

        bool     g_mmu_active = false;

        struct LogHeader {
            char     magic[4];  /* "HLOG" */
            uint32_t offset;    /* current write offset into data area */
            uint32_t reserved0;
            uint32_t reserved1;
        };

        ALWAYS_INLINE volatile void *GetLogBuffer() {
            KVirtualAddress virt = KMemoryLayout::GetLinearVirtualAddress(KPhysicalAddress(LogBufferPhysAddr));
            return reinterpret_cast<volatile void *>(GetInteger(virt));
        }

        ALWAYS_INLINE volatile LogHeader *GetHeader() {
            return reinterpret_cast<volatile LogHeader *>(GetLogBuffer());
        }

        ALWAYS_INLINE volatile char *GetDataArea() {
            return reinterpret_cast<volatile char *>(
                reinterpret_cast<volatile uint8_t *>(GetLogBuffer()) + LogHeaderSize
            );
        }

        /* Append a single character to the ring buffer. */
        void LogPutChar(char c) {
            volatile LogHeader *hdr = GetHeader();
            uint32_t off = hdr->offset;
            if (off >= LogDataSize) off = 0;

            volatile char *data = GetDataArea();
            data[off] = c;
            hdr->offset = off + 1;
        }

        /* Append a null-terminated string to the ring buffer. */
        void LogPutString(const char *s) {
            while (*s) {
                LogPutChar(*s++);
            }
        }

        /* Convert a 4-bit nibble to hex character. */
        char NibbleToHex(u8 n) {
            return (n < 10) ? ('0' + n) : ('a' + n - 10);
        }

        /* Format a u64 as "0x" + 16 hex digits into buf[18]. */
        void FormatHex64(char *buf, u64 val) {
            buf[0] = '0';
            buf[1] = 'x';
            for (int i = 15; i >= 0; --i) {
                buf[2 + (15 - i)] = NibbleToHex((val >> (i * 4)) & 0xF);
            }
            buf[18] = '\0';
        }

    }

    void RawDebugLogInit() {
        g_mmu_active = true;

        /* Write through kernel linear virtual mapping in TTBR1. */
        volatile LogHeader *hdr = GetHeader();
        hdr->magic[0] = 'H';
        hdr->magic[1] = 'L';
        hdr->magic[2] = 'O';
        hdr->magic[3] = 'G';
        hdr->offset   = 0;
        hdr->reserved0 = 0;
        hdr->reserved1 = 0;

        /* Zero-fill the data area. */
        volatile char *data = GetDataArea();
        for (size_t i = 0; i < LogDataSize; ++i) {
            data[i] = '\0';
        }

        __asm__ __volatile__("dsb sy" ::: "memory");
    }

    void RawDebugLogSetMmuActive() {
        g_mmu_active = true;
    }

    void RawDebugLog(const char *msg) {
        if (!msg) return;

        /* Channel 1: DRAM ring buffer (always available). */
        LogPutString(msg);
        __asm__ __volatile__("dsb sy" ::: "memory");

        /* Channel 2: Screen console (only when MMU is active). */
        if (g_mmu_active) {
            ScreenConsolePrint(msg, 0xFF00FFFF);
        }
    }

    void RawDebugLogHex(const char *prefix, u64 value) {
        char hex[19];
        FormatHex64(hex, value);

        /* Channel 1: DRAM buffer. */
        if (prefix) LogPutString(prefix);
        LogPutString(hex);
        LogPutChar('\n');
        __asm__ __volatile__("dsb sy" ::: "memory");

        /* Channel 2: Screen console. */
        if (g_mmu_active) {
            if (prefix) ScreenConsolePrint(prefix, 0xFFFFFF00);
            ScreenConsolePrint(hex, 0xFFFFFF00);
            ScreenConsolePrint("\n", 0xFFFFFF00);
        }
    }

    void RawExceptionDump(u64 esr, u64 far, u64 elr, u64 spsr) {
        RawDebugLog("[FAULT] === EXCEPTION ===\n");
        RawDebugLogHex("[FAULT] ESR_EL1  = ", esr);
        RawDebugLogHex("[FAULT] FAR_EL1  = ", far);
        RawDebugLogHex("[FAULT] ELR_EL1  = ", elr);
        RawDebugLogHex("[FAULT] SPSR_EL1 = ", spsr);

        /* Decode ESR exception class for quick identification */
        u32 ec = (esr >> 26) & 0x3F;
        const char *ec_name = "Unknown";
        switch (ec) {
            case 0x00: ec_name = "Unknown"; break;
            case 0x15: ec_name = "SVC64"; break;
            case 0x20: ec_name = "InstrAbort_EL0"; break;
            case 0x21: ec_name = "InstrAbort_EL1"; break;
            case 0x24: ec_name = "DataAbort_EL0"; break;
            case 0x25: ec_name = "DataAbort_EL1"; break;
            case 0x22: ec_name = "PC_Align"; break;
            case 0x26: ec_name = "SP_Align"; break;
            case 0x2F: ec_name = "SError"; break;
            default:   ec_name = "Other"; break;
        }
        RawDebugLog("[FAULT] EC = ");
        RawDebugLog(ec_name);
        RawDebugLog("\n");
    }

}
