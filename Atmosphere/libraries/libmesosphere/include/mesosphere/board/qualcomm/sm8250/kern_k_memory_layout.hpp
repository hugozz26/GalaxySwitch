/*
 * kern_k_memory_layout.hpp
 * Qualcomm Snapdragon 865 (SM8250) Physical Memory Layout Constants
 * Horizon OS Port Project
 */

#pragma once
#include <mesosphere/kern_common.hpp>
#include <mesosphere/kern_k_typed_address.hpp>

namespace ams::kern {

    /* Snapdragon 865 DRAM base is 0x80000000 */
    constexpr inline KPhysicalAddress MainMemoryAddress = 0x80000000;

    constexpr inline size_t MainMemorySize    = 4_GB;
    constexpr inline size_t MainMemorySizeMax = 16_GB;

    constexpr inline u32 MinimumMemoryManagerAlignmentShifts[] = {
        0, 0, 0, 0
    };

}
