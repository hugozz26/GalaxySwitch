/*
 * kern_raw_debug_log.hpp
 * Ultra-lightweight debug logging for Horizon OS / SM8250 port.
 * Zero dependencies on heap, scheduler, IPC, or any kernel subsystem.
 *
 * Two output channels:
 *   1. In-memory DRAM ring buffer at physical 0x9C800000 (64KB)
 *   2. On-screen ScreenConsole text rendering (when MMU is active)
 *
 * Safe to call from ANY context: early boot, exception handlers, EL1/EL0 traps.
 */

#pragma once

#include <mesosphere/kern_common.hpp>

namespace ams::kern::debug {

    /* Initialize the raw debug log buffer. Call once at early boot. */
    void RawDebugLogInit();

    /* Notify the logger that the MMU / linear virtual mapping is now active. */
    void RawDebugLogSetMmuActive();

    /* Append a plain ASCII string to the log buffer AND to the screen console. */
    void RawDebugLog(const char *msg);

    /* Format and log a 64-bit hex value: "prefix: 0x<hex16>\n" */
    void RawDebugLogHex(const char *prefix, u64 value);

    /* Emergency register dump for ARM64 exceptions. Writes to both channels. */
    void RawExceptionDump(u64 esr, u64 far, u64 elr, u64 spsr);

}
