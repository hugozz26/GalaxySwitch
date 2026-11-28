/*
 * kern_debug_log_impl.board.qualcomm_sm8250.cpp
 * Qualcomm Snapdragon 865 (SM8250) Debug Logger Implementation
 * Horizon OS Port Project
 */

#include <mesosphere.hpp>
#include "kern_debug_log_impl.hpp"

#include <mesosphere/kern_screen_console.hpp>

namespace ams::kern {

    /* We write logs to a static ring buffer in RAM so we can inspect them later */
    namespace {
        constexpr size_t LogBufferSize = 64 * 1024; // 64KB log buffer
        char s_log_buffer[LogBufferSize];
        size_t s_log_index = 0;

        void LogWriteChar(char c) {
            s_log_buffer[s_log_index] = c;
            s_log_index = (s_log_index + 1) % LogBufferSize;
        }
    }

    bool KDebugLogImpl::Initialize() {
        // Clear buffer
        for (size_t i = 0; i < LogBufferSize; i++) {
            s_log_buffer[i] = '\0';
        }
        s_log_index = 0;
        return true;
    }

    void KDebugLogImpl::PutChar(char c) {
        LogWriteChar(c);
        char buf[2] = {c, '\0'};
        debug::ScreenConsolePrint(buf, 0xFF00FFFF);
    }

    void KDebugLogImpl::Flush() {
        /* No-op - writing directly to RAM buffer */
    }

    void KDebugLogImpl::Save() {
        /* No-op */
    }

    void KDebugLogImpl::Restore() {
        /* No-op */
    }

}
