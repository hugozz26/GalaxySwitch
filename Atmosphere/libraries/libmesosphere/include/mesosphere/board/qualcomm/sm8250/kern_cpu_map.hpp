/*
 * kern_cpu_map.hpp
 * Qualcomm Snapdragon 865 (SM8250) CPU Map Header
 * Horizon OS Port Project
 */

#pragma once
#include <mesosphere/kern_common.hpp>

namespace ams::kern::board::qualcomm::sm8250::impl::cpu {

    /* Virtual to Physical core map. 
     * On Qualcomm SM8250 single-core bringup, map ALL virtual cores (0..63) 
     * to Physical Core 0 so that all Horizon userland processes (loader, sm, pm, boot, spl, fs)
     * are queued on Core 0 and scheduled immediately.
     */
    constexpr inline const s32 VirtualToPhysicalCoreMap[BITSIZEOF(u64)] = {
        0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0,
    };

}
