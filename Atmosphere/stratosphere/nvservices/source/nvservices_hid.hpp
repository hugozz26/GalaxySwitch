/*
 * nvservices_hid.hpp
 * Qualcomm Snapdragon 865 (SM8250) Native HID & HID:SYS Translation Layer
 * Replaces Tegra X1 bus-dependent retail hid (0100000000000013) so am & qlaunch
 * receive valid 256 KB HidSharedMemory, Handheld controller state, and events.
 */

#pragma once
#include <stratosphere.hpp>

namespace ams::nvservices::hid {

    /* Creates 0x40000-byte HidSharedMemory, registers hid / hid:sys / hid:dbg, and spawns server threads */
    void InitializeAndStart();

    /* Advances lock-free Handheld Npad & TouchScreen Lifo sampling numbers at 60 Hz */
    void Tick60Hz();

}
