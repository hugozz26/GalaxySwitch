/*
 * nvservices_hal.hpp
 * Qualcomm Snapdragon 865 (SM8250) Nvidia Tegra X1 GPU & Display Translation Layer
 * Horizon OS Port for Samsung Galaxy S20 FE 5G
 */

#pragma once
#include <stratosphere.hpp>

namespace ams::nvservices::hal {

    /* Nvidia Tegra X1 GM20B GPU Characteristics (0xA0 bytes exact) */
    struct GpuCharacteristics {
        u32 arch;                           // 0x120 (NVGPU_GPU_ARCH_GM200)
        u32 impl;                           // 0xB   (NVGPU_GPU_IMPL_GM20B)
        u32 rev;                            // 0xA1  (Revision A1)
        u32 num_gpc;                        // 0x1
        u64 L2_cache_size;                  // 0x40000
        u64 on_board_video_memory_size;     // 0x0
        u32 num_tpc_per_gpc;                // 0x2
        u32 bus_type;                       // 0x20 (AXI)
        u32 big_page_size;                  // 0x20000
        u32 compression_page_size;          // 0x20000
        u32 pde_coverage_bit_count;         // 0x1B
        u32 available_big_page_sizes;       // 0x30000
        u32 gpc_mask;                       // 0x1
        u32 sm_arch_sm_version;             // 0x503 (Maxwell 5.0.3)
        u32 sm_arch_spa_version;            // 0x503
        u32 sm_arch_warp_count;             // 0x80
        u32 gpu_va_bit_count;               // 0x28 (40-bit)
        u32 reserved;                       // 0
        u64 flags;                          // 0x55
        u32 twod_class;                     // 0x902D (FERMI_TWOD_A)
        u32 threed_class;                   // 0xB197 (MAXWELL_B)
        u32 compute_class;                  // 0xB1C0 (MAXWELL_COMPUTE_B)
        u32 gpfifo_class;                   // 0xB06F (MAXWELL_CHANNEL_GPFIFO_A)
        u32 inline_to_memory_class;         // 0xA140 (KEPLER_INLINE_TO_MEMORY_B)
        u32 dma_copy_class;                 // 0xB0B5 (MAXWELL_DMA_COPY_A)
        u32 max_fbps_count;                 // 0x1
        u32 fbp_en_mask;                    // 0x0
        u32 max_ltc_per_fbp;                // 0x2
        u32 max_lts_per_ltc;                // 0x1
        u32 max_tex_per_tpc;                // 0x0
        u32 max_gpc_count;                  // 0x1
        u32 rop_l2_en_mask_0;               // 0x21D70
        u32 rop_l2_en_mask_1;               // 0x0
        u64 chipname;                       // 0x6230326D67 ("gm20b")
        u64 gr_compbit_store_base_hw;       // 0x0
    };
    static_assert(sizeof(GpuCharacteristics) == 0xA0);

    struct ZcullInfo {
        u32 width_align_pixels;            // 32
        u32 height_align_pixels;           // 32
        u32 pixel_squares_by_aliquots;     // 1024
        u32 aliquot_total;                 // 2048
        u32 region_byte_multiplier;        // 32
        u32 region_header_size;            // 32
        u32 subregion_header_size;         // 192
        u32 subregion_width_align_pixels;  // 32
        u32 subregion_height_align_pixels; // 64
        u32 subregion_count;               // 16
    };
    static_assert(sizeof(ZcullInfo) == 0x28);

    struct VaRegion {
        u64 offset;
        u32 page_size;
        u32 pad;
        u64 pages;
    };
    static_assert(sizeof(VaRegion) == 0x18);

    struct ZbcSlotMask {
        u32 slot;
        u32 mask;
    };

    struct NvFence {
        u32 id;
        u32 value;
    };
    static_assert(sizeof(NvFence) == 0x08);

    struct NvMapEntry {
        bool in_use;
        u32  refcount;
        u32  owner_session;
        u32  handle;
        u32  id;
        u32  size;
        u32  align;
        u32  heapmask;
        u32  flags;
        u8   kind;
        bool heap_owned;
        bool proc_mapped;
        bool tmem_mapped;
        u64  client_cpu_addr;
        u64  aligned_client_addr;
        uintptr_t mapped_base;
        size_t    mapped_size;
        os::NativeHandle mapped_proc_h;
        void *mapped_ptr;
        os::NativeHandle tmem_handle;
    };

    struct NvDispMode {
        u32 mode_id;       // +0x00 (0)
        u32 hActive;       // +0x04 (1280)
        u32 vActive;       // +0x08 (720)
        u32 hSyncWidth;    // +0x0C (40)
        u32 vSyncWidth;    // +0x10 (5)
        u32 hFrontPorch;   // +0x14 (110)
        u32 vFrontPorch;   // +0x18 (5)
        u32 hBackPorch;    // +0x1C (220)
        u32 vBackPorch;    // +0x20 (20)
        u32 pclkKHz;       // +0x24 (74250 -> 1650*750*1e6/74250 = 16666666 ns = 60.00 Hz)
        u32 hRefToSync;    // +0x28 (1)
        u32 flags;         // +0x2C (0)
        u32 vRefToSync;    // +0x30 (1)
        u32 vmode;         // +0x34 (0)
        u32 bitsPerPixel;  // +0x38 (32)
    };
    static_assert(sizeof(NvDispMode) == 0x3C);

    enum DeviceType {
        DeviceType_None = 0,
        DeviceType_NvMap,
        DeviceType_NvHostCtrl,
        DeviceType_NvHostCtrlGpu,
        DeviceType_NvHostAsGpu,
        DeviceType_NvHostGpu,
        DeviceType_NvDispCtrl,
        DeviceType_NvDisp0,
        DeviceType_NvSchedCtrl,
    };

    /* HAL Lifecycle & Session Management */
    void Initialize();
    void InitializeClient(u32 session_id, u32 tmem_size, os::NativeHandle proc_h, os::NativeHandle tmem_h);
    void SetClientPid(u32 session_id, u64 pid, u64 aruid);
    void MapSharedMem(u32 session_id, u32 fd, u32 nvmap_handle, os::NativeHandle tmem_h);
    u32  Open(u32 session_id, const char *path, u32 *out_fd);
    u32  Close(u32 session_id, u32 fd);
    bool IsDispDevice(u32 fd);
    bool IsGpuDevice(u32 fd);
    void RecordQueryEvent(bool is_disp, u32 event_id);
    u32  Ioctl(u32 session_id, u32 fd, u32 request, const void *in_buf, size_t in_size, void *out_buf, size_t out_size);
    u32  Ioctl2(u32 session_id, u32 fd, u32 request, const void *in1, size_t in1_size, const void *in2, size_t in2_size, void *out, size_t out_size);
    u32  Ioctl3(u32 session_id, u32 fd, u32 request, const void *in, size_t in_size, void *out1, size_t out1_size, void *out2, size_t out2_size);

    /* Direct 16:9 Viewport Blitter (Y = 56..663, 1080x608) */
    void BlitSurfaceToViewport(const u8 *src_base, size_t src_avail, u32 src_w, u32 src_h, u32 src_pitch_bytes, u32 layout, u8 kind, u32 block_height_log2, u32 color_format);

}
