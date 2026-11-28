/*
 * nvservices_hal.cpp
 * Qualcomm Snapdragon 865 (SM8250) Nvidia Tegra X1 GPU & Display Translation Layer
 * Horizon OS Port for Samsung Galaxy S20 FE 5G
 */

#include "nvservices_hal.hpp"
#include "nvservices_ipc.hpp"
#include <cstring>
#include <algorithm>
#include <cstdlib>

namespace ams::nvservices::hal {

    namespace {

        /* Physical & Virtual AMOLED Framebuffer Constants (Samsung Galaxy S20 FE 5G) */
        constexpr uintptr_t FramebufferPhysAddr = 0x9C000000ULL;
        constexpr size_t    FramebufferSize     = 0x00A00000; // 10 MB
        constexpr int       DisplayWidth        = 1080;
        constexpr int       DisplayHeight       = 2400;

        /* Top 16:9 Dedicated Nintendo Switch Display Viewport (1080x608, Y = 56..663) */
        constexpr int       ViewportX           = 0;
        constexpr int       ViewportY           = 56;
        constexpr int       ViewportW           = 1080;
        constexpr int       ViewportH           = 608;

        volatile u32 *g_framebuffer = nullptr;

        /* nvservices ASLR (AliasCode) region used for zero-copy cross-process MapProcessMemory */
        uintptr_t g_aslr_base          = 0;
        size_t    g_aslr_size          = 0;
        uintptr_t g_heap_base          = 0;
        size_t    g_heap_size          = 0;
        uintptr_t g_alias_base         = 0;
        size_t    g_alias_size         = 0;
        uintptr_t g_stack_base         = 0;
        size_t    g_stack_size         = 0;
        uintptr_t g_next_shared_map_va = 0;

        /* Multi-Client Session Table (isolates nvnflinger, vi, qlaunch, games) */
        constexpr size_t MaxClients = 32;
        struct ClientState {
            bool active;
            u32  session_id;
            u64  pid;
            u64  aruid;
            u32  tmem_size;
            os::NativeHandle proc_h;
            os::NativeHandle tmem_h;
            void *tmem_base;
            os::TransferMemory tmem_obj;
            bool has_tmem_obj;
        };
        ClientState g_clients[MaxClients] = {};

        /* Open File Descriptors */
        constexpr size_t MaxFds = 128;
        struct OpenFd {
            bool in_use;
            u32  owner_session;
            DeviceType type;
            u32  bound_as_fd;
            u32  nvmap_fd;
            char path[64];
        };
        OpenFd g_fds[MaxFds] = {};

        /* Global NvMap Buffer Table (shared across FROM_ID / BufferQueue transfers) */
        constexpr size_t MaxNvMaps = 512;
        NvMapEntry g_nvmaps[MaxNvMaps] = {};
        os::TransferMemory g_nvmap_tmem_objs[64];
        u32  g_nvmap_tmem_handles[64] = {};
        bool g_nvmap_tmem_used[64] = {};
        u32  g_next_nvmap_handle = 100;

        /* GPU Virtual Address Space Mappings (nvhost-as-gpu MAP_BUFFER_EX + REMAP) */
        constexpr size_t MaxGpuVaMappings = 1024;
        struct GpuVaMapping {
            bool in_use;
            u32  as_fd;
            u64  gpu_va;
            u64  size;
            u32  nvmap_handle;
            u64  buffer_offset;
            u8   kind;
        };
        GpuVaMapping g_gpu_va_mappings[MaxGpuVaMappings] = {};
        u64 g_next_gpu_va = 0x100000000ULL;

        /* Hardware Syncpoint Registers (0..63) */
        u32 g_syncpts[64] = {};
        u32 g_flip_counter = 0;
        u32 g_gpfifo_counter = 0;
        u32 g_cnt_0213 = 0, g_cnt_021e = 0, g_cnt_021b = 0, g_cnt_021c = 0;
        u32 g_cnt_020f = 0, g_cnt_0216 = 0, g_last_pwr_val = 0;
        u32 g_pwr_hist[4] = { 99U, 99U, 99U, 99U };
        u32 g_cnt_qe0 = 0, g_cnt_qe1 = 0, g_cnt_qe2 = 0, g_cnt_qe_other = 0;
        u32 g_cnt_clr = 0, g_cnt_drw = 0, g_cnt_sem = 0;
        u64 g_prof_r8_t = 0, g_prof_mq_t = 0, g_prof_tex_t = 0, g_prof_sld_t = 0, g_prof_blit_t = 0;
        u32 g_prof_r8_n = 0, g_prof_r8_px = 0, g_prof_mq_n = 0, g_prof_mq_px = 0, g_prof_tex_px = 0;
        u64 g_prof_frame_t0 = 0;
        u32 g_cnt_0586 = 0, g_cnt_035e = 0, g_cnt_05fd = 0, g_cnt_0584 = 0;
        u32 g_cnt_mme_load = 0, g_cnt_mme_call = 0, g_cnt_mme_emit = 0, g_cnt_rt_set = 0, g_cnt_0674 = 0;

        /* Maxwell Method Macro Engine (MME) RAM & Call State */
        u32  g_mme_code[2048]  = {};
        u32  g_mme_start[128]  = {};
        u32  g_mme_regs[4096]  = {};
        u32  g_mme_code_ptr    = 0;
        u32  g_mme_start_ptr   = 0;
        bool g_mme_pending     = false;
        bool g_in_mme          = false;
        u32  g_mme_pend_subch  = 0;
        u32  g_mme_pend_idx    = 0;
        u32  g_mme_params[256] = {};
        u32  g_mme_param_count = 0;

        void Log(const char *fmt, ...);
        void DispatchMaxwellMethod(u32 subch, u32 method, u32 val);

        void RunMmeMacro(u32 subch, u32 macro_idx, const u32 *params, u32 param_count) {
            if (g_in_mme || macro_idx >= 128U) return;
            g_in_mme = true;

            u32 pc = g_mme_start[macro_idx];
            u32 regs[8] = {};
            regs[1] = (param_count > 0U) ? params[0] : 0U;
            u32 p_idx = 1U;
            bool carry = false;
            u32 maddr = 0;
            u32 minc = 0;
            bool delayed_exit = false;
            bool branch_pending = false;
            u32 branch_target = 0;

            auto fetch_param = [&]() -> u32 {
                return (p_idx < param_count) ? params[p_idx++] : 0U;
            };
            auto set_reg = [&](u32 r, u32 v) {
                if ((r & 7U) != 0U) regs[r & 7U] = v;
            };
            auto set_maddr = [&](u32 v) {
                maddr = v & 0xFFFU;
                minc  = (v >> 12) & 0x3FU;
            };
            auto send_val = [&](u32 v) {
                g_cnt_mme_emit++;
                DispatchMaxwellMethod(subch, maddr, v);
                maddr = (maddr + minc) & 0xFFFU;
            };

            for (u32 step = 0; step < 4096U && pc < 2048U; ++step) {
                const u32 ins = g_mme_code[pc];
                const bool is_exit_now     = delayed_exit;
                const bool take_branch_now = branch_pending;
                const u32  next_branch_pc  = branch_target;
                branch_pending = false;

                const u32 op       = ins & 0x7U;
                const u32 res_op   = (ins >> 4) & 0x7U;
                const bool exit_bit = ((ins >> 7) & 1U) != 0;
                const u32 dst      = (ins >> 8) & 0x7U;
                const u32 src_a    = (ins >> 11) & 0x7U;
                const u32 src_b    = (ins >> 14) & 0x7U;
                const s32 imm18    = static_cast<s32>(ins) >> 14;
                const u32 a        = regs[src_a];
                const u32 b        = regs[src_b];

                if (op == 7U) {
                    const bool cond_nz = ((ins >> 4) & 1U) != 0;
                    const bool annul   = ((ins >> 5) & 1U) != 0;
                    const bool taken   = cond_nz ? (a != 0U) : (a == 0U);
                    if (taken) {
                        const u32 target = static_cast<u32>(static_cast<s32>(pc) + imm18);
                        if (annul) {
                            pc = target;
                            continue;
                        }
                        branch_pending = true;
                        branch_target  = target;
                    }
                } else {
                    u32 res = 0;
                    switch (op) {
                        case 0U: {
                            const u32 alu_op = (ins >> 17) & 0x1FU;
                            switch (alu_op) {
                                case 0U: {
                                    const u64 s = static_cast<u64>(a) + static_cast<u64>(b);
                                    res = static_cast<u32>(s);
                                    carry = (s > 0xFFFFFFFFULL);
                                    break;
                                }
                                case 1U: {
                                    const u64 s = static_cast<u64>(a) + static_cast<u64>(b) + (carry ? 1ULL : 0ULL);
                                    res = static_cast<u32>(s);
                                    carry = (s > 0xFFFFFFFFULL);
                                    break;
                                }
                                case 2U: {
                                    const u64 d = static_cast<u64>(a) - static_cast<u64>(b);
                                    res = static_cast<u32>(d);
                                    carry = (a >= b);
                                    break;
                                }
                                case 3U: {
                                    const u64 bp = static_cast<u64>(b) + (carry ? 0ULL : 1ULL);
                                    const u64 d  = static_cast<u64>(a) - bp;
                                    res = static_cast<u32>(d);
                                    carry = (static_cast<u64>(a) >= bp);
                                    break;
                                }
                                case 8U:  res = a ^ b; break;
                                case 9U:  res = a | b; break;
                                case 10U: res = a & b; break;
                                case 11U: res = a & ~b; break;
                                case 12U: res = ~(a & b); break;
                                default:  res = 0; break;
                            }
                            break;
                        }
                        case 1U:
                            res = static_cast<u32>(static_cast<s32>(a) + imm18);
                            break;
                        case 2U: {
                            const u32 bf_src = (ins >> 17) & 0x1FU;
                            const u32 bf_sz  = (ins >> 22) & 0x1FU;
                            const u32 bf_dst = (ins >> 27) & 0x1FU;
                            const u32 mask   = (1U << bf_sz) - 1U;
                            const u32 extracted = (b >> bf_src) & mask;
                            res = (a & ~(mask << bf_dst)) | (extracted << bf_dst);
                            break;
                        }
                        case 3U: {
                            const u32 bf_sz  = (ins >> 22) & 0x1FU;
                            const u32 bf_dst = (ins >> 27) & 0x1FU;
                            const u32 mask   = (1U << bf_sz) - 1U;
                            res = ((b >> (a & 0x1FU)) & mask) << bf_dst;
                            break;
                        }
                        case 4U: {
                            const u32 bf_src = (ins >> 17) & 0x1FU;
                            const u32 bf_sz  = (ins >> 22) & 0x1FU;
                            const u32 mask   = (1U << bf_sz) - 1U;
                            res = ((b >> bf_src) & mask) << (a & 0x1FU);
                            break;
                        }
                        case 5U: {
                            const u32 reg_addr = static_cast<u32>(static_cast<s32>(a) + imm18) & 0xFFFU;
                            res = g_mme_regs[reg_addr];
                            break;
                        }
                        default:
                            break;
                    }

                    switch (res_op) {
                        case 0U: set_reg(dst, fetch_param()); break;
                        case 1U: set_reg(dst, res); break;
                        case 2U: set_reg(dst, res); set_maddr(res); break;
                        case 3U: set_reg(dst, fetch_param()); send_val(res); break;
                        case 4U: set_reg(dst, res); send_val(res); break;
                        case 5U: set_reg(dst, fetch_param()); set_maddr(res); break;
                        case 6U: set_reg(dst, res); set_maddr(res); send_val(fetch_param()); break;
                        case 7U: set_reg(dst, res); set_maddr(res); send_val((res >> 12) & 0x3FU); break;
                        default: break;
                    }

                    if (exit_bit && !is_exit_now) {
                        delayed_exit = true;
                    }
                }

                if (is_exit_now) break;
                if (take_branch_now) pc = next_branch_pc;
                else pc++;
            }

            g_in_mme = false;
        }

        void FlushPendingMme() {
            if (!g_mme_pending || g_in_mme) return;
            g_mme_pending = false;
            if (g_gpfifo_counter == 40) {
                static bool s_cleared_f40 = false;
                if (!s_cleared_f40) {
                    s_cleared_f40 = true;
                    Log("CLEAR_TERMINAL\n");
                }
            }
            RunMmeMacro(g_mme_pend_subch, g_mme_pend_idx, g_mme_params, g_mme_param_count);
        }

        /* Maxwell GPU Channel Execution State (per channel or active submission) */
        struct ColorTargetState {
            u32 addr_hi;
            u32 addr_lo;
            u32 width;
            u32 height;
            u32 format;
            u32 memory_mode; // bit 12 = pitch, bits [7:4] or [3:0] = block_height_log2
        };

        struct MaxwellChannelState {
            u16 subch_class[8];

            /* Host Semaphore & Syncpoint */
            u32 host_sem_hi;
            u32 host_sem_lo;
            u32 host_sem_payload;
            u32 host_syncpt_payload;

            /* Kepler Inline-to-Memory (0xA140) */
            u32 i2m_line_len;
            u32 i2m_line_count;
            u32 i2m_dst_hi;
            u32 i2m_dst_lo;
            u32 i2m_pitch;
            u32 i2m_linear;
            u32 i2m_written;

            /* Maxwell DMA Copy (0xB0B5) */
            u32 dma_src_hi;
            u32 dma_src_lo;
            u32 dma_dst_hi;
            u32 dma_dst_lo;
            u32 dma_src_pitch;
            u32 dma_dst_pitch;
            u32 dma_line_len;
            u32 dma_line_count;
            u32 dma_dst_blk;
            u32 dma_dst_w;
            u32 dma_dst_h;
            u32 dma_dst_origin;
            u32 dma_src_blk;
            u32 dma_src_w;
            u32 dma_src_h;
            u32 dma_src_origin;
            u32 dma_sem_hi;
            u32 dma_sem_lo;
            u32 dma_sem_payload;

            /* Fermi 2D (0x902D) */
            u32 twod_dst_fmt;
            u32 twod_dst_linear;
            u32 twod_dst_blk;
            u32 twod_dst_pitch;
            u32 twod_dst_w;
            u32 twod_dst_h;
            u32 twod_dst_hi;
            u32 twod_dst_lo;
            u32 twod_src_fmt;
            u32 twod_src_linear;
            u32 twod_src_blk;
            u32 twod_src_pitch;
            u32 twod_src_w;
            u32 twod_src_h;
            u32 twod_src_hi;
            u32 twod_src_lo;
            u32 twod_prim_color;
            u32 twod_pt0_x;
            u32 twod_pt0_y;
            u32 twod_pt1_x;
            bool twod_has_pt0;
            u32 twod_blit_dx;
            u32 twod_blit_dy;
            u32 twod_blit_dw;
            u32 twod_blit_dh;

            /* Maxwell 3D (0xB197) */
            ColorTargetState rt[8];
            u32 clear_color[4]; // IEEE-754 floats R, G, B, A
            u32 viewport_scale_x;
            u32 viewport_scale_y;
            u32 viewport_offset_x;
            u32 viewport_offset_y;
            u32 scissor_horiz;  // [15:0]=x, [31:16]=x+w
            u32 scissor_vert;   // [15:0]=y, [31:16]=y+h
            bool scissor_enable;
            u32 sem3d_hi;
            u32 sem3d_lo;
            u32 sem3d_payload;

            /* Maxwell 3D Vertex / Index / TIC State for UI Quad & Compositor Draws */
            u32 vtx_ctrl[4];
            u32 vtx_hi[4];
            u32 vtx_lo[4];
            u32 vtx_attrib[8];
            u32 vtx_first;
            u32 vtx_count;
            u32 vtx_base;
            u32 base_instance;
            u32 instance_id;
            u32 idx_hi;
            u32 idx_lo;
            u32 idx_fmt;
            u32 idx_first;
            u32 idx_count;
            u32 prim_topology;
            u32 tic_pool_hi;
            u32 tic_pool_lo;
            u32 tic_max_idx;
            u32 last_draw_count;

            /* Maxwell 3D Constant Buffer Upload & Stage Bindings */
            u32 cb_size;
            u32 cb_hi;
            u32 cb_lo;
            u32 cb_pos;
            u64 vs_cb_va[16];
            u32 vs_cb_sz[16];
            u64 fs_cb_va[16];
            u32 fs_cb_sz[16];
            u32 vs_cb_mask;
            u32 fs_cb_mask;
        };

        MaxwellChannelState g_gpu = {};

        void Log(const char *fmt, ...) {
            char buf[256];
            std::va_list args;
            va_start(args, fmt);
            util::VSNPrintf(buf, sizeof(buf), fmt, args);
            va_end(args);
            (void)svc::OutputDebugString(buf, std::strlen(buf));
        }

        u64 GetGpuTimestampNs() {
            const u64 ticks = static_cast<u64>(os::GetSystemTick().GetInt64Value());
            return (ticks * 625ULL) / 12ULL; // 19.2 MHz -> ns
        }

        ClientState *GetOrAllocClient(u32 session_id) {
            if (session_id == 0) session_id = 1;
            for (size_t i = 0; i < MaxClients; ++i) {
                if (g_clients[i].active && g_clients[i].session_id == session_id) {
                    return std::addressof(g_clients[i]);
                }
            }
            for (size_t i = 0; i < MaxClients; ++i) {
                if (!g_clients[i].active) {
                    g_clients[i].active       = true;
                    g_clients[i].session_id   = session_id;
                    g_clients[i].pid          = 0;
                    g_clients[i].aruid        = 0;
                    g_clients[i].tmem_size    = 0;
                    g_clients[i].proc_h       = os::InvalidNativeHandle;
                    g_clients[i].tmem_h       = os::InvalidNativeHandle;
                    g_clients[i].tmem_base    = nullptr;
                    g_clients[i].has_tmem_obj = false;
                    return std::addressof(g_clients[i]);
                }
            }
            return std::addressof(g_clients[session_id % MaxClients]);
        }

        NvMapEntry *FindNvMapByHandle(u32 handle) {
            if (handle == 0) return nullptr;
            for (size_t i = 0; i < MaxNvMaps; ++i) {
                if (g_nvmaps[i].in_use && (g_nvmaps[i].handle == handle || g_nvmaps[i].id == handle)) {
                    return std::addressof(g_nvmaps[i]);
                }
            }
            return nullptr;
        }

        uintptr_t FindFreeAslrRange(size_t aligned_size) {
            if (g_aslr_size == 0 || aligned_size == 0) return 0;
            const uintptr_t region_end = g_aslr_base + g_aslr_size;
            auto SkipReservedSubRegion = [&](uintptr_t &va) -> bool {
                auto Overlaps = [&](uintptr_t r_base, size_t r_size) -> bool {
                    if (r_size == 0) return false;
                    const uintptr_t r_end = r_base + r_size;
                    if (va < r_end && va + aligned_size > r_base) {
                        va = util::AlignUp(r_end + 0x10000ULL, 0x10000ULL);
                        return true;
                    }
                    return false;
                };
                return Overlaps(g_heap_base, g_heap_size) ||
                       Overlaps(g_alias_base, g_alias_size) ||
                       Overlaps(g_stack_base, g_stack_size);
            };

            for (int pass = 0; pass < 2; ++pass) {
                uintptr_t cur = (pass == 0) ? g_next_shared_map_va : (g_aslr_base + 0x08000000ULL);
                if (cur < g_aslr_base) cur = g_aslr_base + 0x08000000ULL;
                while (cur + aligned_size <= region_end) {
                    if (SkipReservedSubRegion(cur)) {
                        continue;
                    }
                    if (cur + aligned_size > region_end) break;
                    svc::MemoryInfo mi{};
                    svc::PageInfo pi{};
                    if (R_FAILED(svc::QueryMemory(std::addressof(mi), std::addressof(pi), cur))) {
                        break;
                    }
                    const uintptr_t block_end = mi.base_address + mi.size;
                    if (mi.state == svc::MemoryState_Free && block_end >= cur + aligned_size) {
                        g_next_shared_map_va = util::AlignUp(cur + aligned_size + 0x4000ULL, 0x10000ULL);
                        return cur;
                    }
                    if (block_end <= cur) break;
                    cur = util::AlignUp(block_end, 0x10000ULL);
                }
            }
            return 0;
        }

        bool MapClientBufferIntoSelf(u32 session_id, NvMapEntry *entry) {
            if (!entry || entry->client_cpu_addr == 0 || entry->size == 0) return false;
            if (entry->mapped_ptr != nullptr) return true;

            const u64 page_off       = entry->client_cpu_addr & 0xFFFULL;
            const u64 aligned_src    = entry->client_cpu_addr & ~0xFFFULL;
            const size_t aligned_sz  = static_cast<size_t>(((entry->client_cpu_addr + entry->size + 0xFFFULL) & ~0xFFFULL) - aligned_src);

            const uintptr_t dst_va = FindFreeAslrRange(aligned_sz);
            if (dst_va == 0) {
                Log("[NVMAP] ERROR: No free ASLR VA for size=0x%lx\n", static_cast<unsigned long>(aligned_sz));
                return false;
            }

            /* Build candidate process handle list: exact session -> matching PID -> all active clients (newest first) */
            os::NativeHandle candidates[MaxClients];
            size_t num_cand = 0;
            auto AddCand = [&](os::NativeHandle h) {
                if (h == os::InvalidNativeHandle) return;
                for (size_t i = 0; i < num_cand; ++i) {
                    if (candidates[i] == h) return;
                }
                if (num_cand < MaxClients) candidates[num_cand++] = h;
            };

            ClientState *cs = GetOrAllocClient(session_id);
            if (cs) {
                AddCand(cs->proc_h);
                if (cs->pid != 0) {
                    for (size_t i = 0; i < MaxClients; ++i) {
                        if (g_clients[i].active && g_clients[i].pid == cs->pid) {
                            AddCand(g_clients[i].proc_h);
                        }
                    }
                }
            }
            for (int i = static_cast<int>(MaxClients) - 1; i >= 0; --i) {
                if (g_clients[i].active) {
                    AddCand(g_clients[i].proc_h);
                }
            }

            for (size_t i = 0; i < num_cand; ++i) {
                const os::NativeHandle ph = candidates[i];
                svc::MemoryInfo pmi{};
                svc::PageInfo ppi{};
                if (R_SUCCEEDED(svc::QueryProcessMemory(std::addressof(pmi), std::addressof(ppi), ph, aligned_src))) {
                    if (pmi.state == svc::MemoryState_Free) {
                        continue;
                    }
                }
                Result res = svc::MapProcessMemory(dst_va, ph, aligned_src, aligned_sz);
                if (R_SUCCEEDED(res)) {
                    entry->proc_mapped         = true;
                    entry->aligned_client_addr = aligned_src;
                    entry->mapped_base         = dst_va;
                    entry->mapped_size         = aligned_sz;
                    entry->mapped_proc_h       = ph;
                    entry->mapped_ptr          = reinterpret_cast<void *>(dst_va + page_off);
                    return true;
                }
            }

            Log("[NVMAP] WARN: MapProcessMemory failed for handle=%u src=0x%016lX sz=0x%x (cands=%lu)\n",
                entry->handle, entry->client_cpu_addr, entry->size, static_cast<unsigned long>(num_cand));
            return false;
        }

        /* Resolve a 40-bit GPU Virtual Address to nvservices EL0 pointer + remaining accessible bytes */
        u8 *ResolveGpuVa(u64 gpu_va, size_t *out_avail, NvMapEntry **out_entry = nullptr) {
            if (out_avail) *out_avail = 0;
            if (out_entry) *out_entry = nullptr;
            if (gpu_va == 0) return nullptr;

            /* Search most recent mappings first so REMAP overrides take precedence */
            for (int i = static_cast<int>(MaxGpuVaMappings) - 1; i >= 0; --i) {
                const GpuVaMapping &m = g_gpu_va_mappings[i];
                if (!m.in_use) continue;
                if (gpu_va >= m.gpu_va && gpu_va < m.gpu_va + m.size) {
                    NvMapEntry *e = FindNvMapByHandle(m.nvmap_handle);
                    if (!e) continue;
                    if (!e->mapped_ptr && e->client_cpu_addr != 0) {
                        MapClientBufferIntoSelf(e->owner_session, e);
                    }
                    if (!e->mapped_ptr) continue;
                    const u64 delta = (gpu_va - m.gpu_va) + m.buffer_offset;
                    if (delta >= e->size) continue;
                    if (out_avail) *out_avail = static_cast<size_t>(std::min<u64>(e->size - delta, (m.gpu_va + m.size) - gpu_va));
                    if (out_entry) *out_entry = e;
                    return reinterpret_cast<u8 *>(e->mapped_ptr) + delta;
                }
            }
            return nullptr;
        }

        /* Compute byte offset inside a Tegra Block-Linear GOB surface (64 bytes wide x 8 rows = 512 bytes) */
        ALWAYS_INLINE size_t ComputeBlockLinearOffsetFast(u32 byte_x, u32 y, u32 width_in_gobs, u32 bh_log2) {
            constexpr u32 GobSize       = 512;
            const u32 bh_mask           = (1U << bh_log2) - 1U;
            const u32 block_x           = byte_x >> 6; // / 64
            const u32 gob_y_total       = y >> 3;      // / 8
            const u32 block_y           = gob_y_total >> bh_log2;
            const u32 local_gob_y       = gob_y_total & bh_mask;
            const u32 line_in_gob       = y & 7U;
            const u32 xb                = byte_x & 63U;

            /* Exact Tegra X1 GOB swizzle: ((xb & 32) << 3) | ((y & 6) << 5) | ((xb & 16) << 1) | ((y & 1) << 4) | (xb & 15) */
            const u32 byte_in_gob = ((xb & 32U) << 3) | ((line_in_gob & 6U) << 5) | ((xb & 16U) << 1) | ((line_in_gob & 1U) << 4) | (xb & 15U);

            return ((static_cast<size_t>(block_y * width_in_gobs + block_x) << bh_log2) + local_gob_y) * GobSize + byte_in_gob;
        }

        ALWAYS_INLINE size_t ComputeBlockLinearOffset(u32 byte_x, u32 y, u32 width_in_gobs, u32 block_height_gobs) {
            const u32 bh_log2 = block_height_gobs ? static_cast<u32>(__builtin_ctz(block_height_gobs)) : 0U;
            return ComputeBlockLinearOffsetFast(byte_x, y, width_in_gobs, bh_log2);
        }

        void WriteGpuSemaphore(u32 hi, u32 lo, u32 payload, bool write_timestamp) {
            g_cnt_sem++;
            const u64 va = (static_cast<u64>(hi & 0xFFU) << 32) | static_cast<u64>(lo);
            size_t avail = 0;
            u8 *ptr = ResolveGpuVa(va, std::addressof(avail));
            if (g_cnt_sem <= 6 || g_gpfifo_counter == 40 || g_gpfifo_counter == 41) {
                Log("[GPU_SEM] #%u va=0x%010lx val=0x%08x ts=%d ptr=%d\n",
                    g_cnt_sem, static_cast<unsigned long>(va), payload, write_timestamp ? 1 : 0, ptr ? 1 : 0);
            }
            if (ptr && avail >= 4) {
                *reinterpret_cast<volatile u32 *>(ptr) = payload;
                if (write_timestamp && avail >= 16) {
                    *reinterpret_cast<volatile u32 *>(ptr + 4) = 0;
                    *reinterpret_cast<volatile u64 *>(ptr + 8) = GetGpuTimestampNs();
                }
                __asm__ __volatile__("dsb sy" ::: "memory");
            }
        }

        u32 FloatToU8(u32 ieee_bits) {
            float f = 0.0f;
            std::memcpy(std::addressof(f), std::addressof(ieee_bits), sizeof(float));
            if (!(f > 0.0f)) return 0;
            if (f >= 1.0f) return 255;
            return static_cast<u32>(f * 255.0f + 0.5f);
        }

        void Execute3DClearBuffers(u32 clear_cmd) {
            /* Bits [5:2] = RGBA mask; bits [9:6] = Render Target index */
            if ((clear_cmd & 0x3CU) == 0) return;
            const u32 rt_idx = (clear_cmd >> 6) & 0x7U;
            const ColorTargetState &rt = g_gpu.rt[rt_idx];
            if (rt.width == 0 || rt.height == 0) return;

            const u64 rt_va = (static_cast<u64>(rt.addr_hi & 0xFFU) << 32) | static_cast<u64>(rt.addr_lo);
            size_t avail = 0;
            NvMapEntry *entry = nullptr;
            u8 *dst = ResolveGpuVa(rt_va, std::addressof(avail), std::addressof(entry));
            if (!dst || avail < 16) return;

            const u32 r = FloatToU8(g_gpu.clear_color[0]);
            const u32 g = FloatToU8(g_gpu.clear_color[1]);
            const u32 b = FloatToU8(g_gpu.clear_color[2]);
            const u32 a = FloatToU8(g_gpu.clear_color[3]);

            /* Maxwell RT_FORMAT: 0xCF = BGRA8, 0xD5 = RGBA8 (default RGBA8 in memory: byte0=R, byte1=G, byte2=B, byte3=A) */
            const bool is_bgra = ((rt.format & 0xFFU) == 0xCFU || (rt.format & 0xFFU) == 0xCEU);
            const u32 packed = is_bgra
                ? ((a << 24) | (r << 16) | (g << 8) | b)
                : ((a << 24) | (b << 16) | (g << 8) | r);

            const bool is_pitch = ((rt.memory_mode & 0x1000U) != 0);
            const u32 width_px  = is_pitch ? (rt.width / 4U) : rt.width;
            const u32 height_px = rt.height;
            if (width_px == 0 || width_px > 4096 || height_px > 4096) return;

            g_cnt_clr++;
            if (g_cnt_clr == 25U || g_cnt_clr == 35U) {
                const u64 now_t = static_cast<u64>(os::GetSystemTick().GetInt64Value());
                const u64 tot_ms = g_prof_frame_t0 ? ((now_t - g_prof_frame_t0) / 19200ULL) : 0ULL;
                Log("[PROF] c=%u tot=%lums r8=%u/%upx/%lums mq=%u/%upx/%lums tx=%upx/%lums sl=%lums bl=%lums\n",
                    g_cnt_clr,
                    static_cast<unsigned long>(tot_ms),
                    g_prof_r8_n, g_prof_r8_px, static_cast<unsigned long>(g_prof_r8_t / 19200ULL),
                    g_prof_mq_n, g_prof_mq_px, static_cast<unsigned long>(g_prof_mq_t / 19200ULL),
                    g_prof_tex_px, static_cast<unsigned long>(g_prof_tex_t / 19200ULL),
                    static_cast<unsigned long>(g_prof_sld_t / 19200ULL),
                    static_cast<unsigned long>(g_prof_blit_t / 19200ULL));
            }
            g_prof_r8_t = g_prof_mq_t = g_prof_tex_t = g_prof_sld_t = g_prof_blit_t = 0;
            g_prof_r8_n = g_prof_r8_px = g_prof_mq_n = g_prof_mq_px = g_prof_tex_px = 0;
            g_prof_frame_t0 = static_cast<u64>(os::GetSystemTick().GetInt64Value());
            static u32 s_clear_logs = 0;
            ++s_clear_logs;
            if (s_clear_logs <= 4 || s_clear_logs == 20 || s_clear_logs == 21) {
                Log("[GPU_CLR] #%u rt=0x%010lx %ux%u pitch=%d col=0x%08x\n",
                    s_clear_logs, static_cast<unsigned long>(rt_va), width_px, height_px, is_pitch ? 1 : 0, packed);
            }

            u32 x0 = 0, y0 = 0, x1 = width_px, y1 = height_px;
            if (g_gpu.scissor_enable && g_gpu.scissor_horiz != 0 && g_gpu.scissor_vert != 0) {
                const u32 sx0 = g_gpu.scissor_horiz & 0xFFFFU;
                const u32 sx1 = (g_gpu.scissor_horiz >> 16) & 0xFFFFU;
                const u32 sy0 = g_gpu.scissor_vert & 0xFFFFU;
                const u32 sy1 = (g_gpu.scissor_vert >> 16) & 0xFFFFU;
                if (sx0 < sx1 && sy0 < sy1) {
                    x0 = std::min(sx0, width_px);
                    x1 = std::min(sx1, width_px);
                    y0 = std::min(sy0, height_px);
                    y1 = std::min(sy1, height_px);
                }
            }

            if (is_pitch) {
                const u32 pitch_bytes = rt.width;
                for (u32 y = y0; y < y1; ++y) {
                    const size_t row_off = static_cast<size_t>(y) * pitch_bytes;
                    if (row_off + x1 * 4U > avail) break;
                    u32 *row = reinterpret_cast<u32 *>(dst + row_off);
                    for (u32 x = x0; x < x1; ++x) {
                        row[x] = packed;
                    }
                }
            } else {
                u32 bh_log2 = (rt.memory_mode >> 4) & 0x7U;
                if (bh_log2 == 0 && (rt.memory_mode & 0x7U) != 0) {
                    bh_log2 = rt.memory_mode & 0x7U;
                }
                if (bh_log2 == 0 && height_px >= 720) {
                    bh_log2 = 4; // 16 GOBs (128 rows) standard for 1280x720
                }
                const u32 bh_gobs = 1U << bh_log2;
                const u32 w_gobs  = (width_px * 4U + 63U) >> 6;

                /* Fast full-surface clear if clearing the entire render target */
                if (x0 == 0 && y0 == 0 && x1 == width_px && y1 == height_px) {
                    const u32 blocks_y = (height_px + (bh_gobs * 8U) - 1U) / (bh_gobs * 8U);
                    const size_t total_bytes = std::min<size_t>(avail, static_cast<size_t>(blocks_y) * w_gobs * bh_gobs * 512U);
                    u64 *words64 = reinterpret_cast<u64 *>(dst);
                    const u64 packed64 = static_cast<u64>(packed) | (static_cast<u64>(packed) << 32);
                    const size_t count64 = total_bytes >> 3;
                    for (size_t i = 0; i < count64; ++i) {
                        words64[i] = packed64;
                    }
                } else {
                    for (u32 y = y0; y < y1; ++y) {
                        for (u32 x = x0; x < x1; ++x) {
                            const size_t off = ComputeBlockLinearOffset(x * 4U, y, w_gobs, bh_gobs);
                            if (off + 4U <= avail) {
                                *reinterpret_cast<u32 *>(dst + off) = packed;
                            }
                        }
                    }
                }
            }

            /* Early viewport preview before first NVDISP_FLIP if rendering to a >= 640x360 target */
            if (g_flip_counter == 0 && width_px >= 640 && height_px >= 360) {
                u32 bh_log2 = (rt.memory_mode >> 4) & 0x7U;
                if (bh_log2 == 0 && height_px >= 720) bh_log2 = 4;
                BlitSurfaceToViewport(dst, avail, width_px, height_px,
                    is_pitch ? rt.width : (width_px * 4U),
                    is_pitch ? 1U : 2U,
                    entry ? entry->kind : (is_pitch ? 0 : 0xFE),
                    bh_log2,
                    is_bgra ? 0x0AU : 0x0CU);
            }
        }

        void ExecuteDmaLaunch(u32 launch) {
            /* Release DMA semaphore if requested (bits [4:3] != 0) */
            const u32 sem_type = (launch >> 3) & 0x3U;
            if (sem_type != 0) {
                WriteGpuSemaphore(g_gpu.dma_sem_hi, g_gpu.dma_sem_lo, g_gpu.dma_sem_payload, sem_type == 2);
            }

            if ((launch & 0x3U) == 0 || g_gpu.dma_line_len == 0) return;

            const u64 src_va = (static_cast<u64>(g_gpu.dma_src_hi & 0xFFU) << 32) | g_gpu.dma_src_lo;
            const u64 dst_va = (static_cast<u64>(g_gpu.dma_dst_hi & 0xFFU) << 32) | g_gpu.dma_dst_lo;
            size_t src_avail = 0, dst_avail = 0;
            u8 *src = ResolveGpuVa(src_va, std::addressof(src_avail));
            u8 *dst = ResolveGpuVa(dst_va, std::addressof(dst_avail));
            if (!src || !dst) return;

            const bool multi_line = ((launch & (1U << 2)) != 0);
            const bool src_pitch  = ((launch & (1U << 7)) != 0);
            const bool dst_pitch  = ((launch & (1U << 8)) != 0);
            const u32 lines       = multi_line ? std::max<u32>(1U, g_gpu.dma_line_count) : 1U;
            const u32 line_bytes  = g_gpu.dma_line_len;

            if (!multi_line || (src_pitch && dst_pitch)) {
                for (u32 y = 0; y < lines; ++y) {
                    const size_t s_off = multi_line ? (static_cast<size_t>(y) * g_gpu.dma_src_pitch) : 0;
                    const size_t d_off = multi_line ? (static_cast<size_t>(y) * g_gpu.dma_dst_pitch) : 0;
                    if (s_off + line_bytes > src_avail || d_off + line_bytes > dst_avail) break;
                    std::memcpy(dst + d_off, src + s_off, line_bytes);
                }
            } else {
                const u32 dst_bh_gobs = 1U << ((g_gpu.dma_dst_blk >> 4) & 0x7U);
                const u32 src_bh_gobs = 1U << ((g_gpu.dma_src_blk >> 4) & 0x7U);
                const u32 dst_w_gobs  = (std::max<u32>(line_bytes, g_gpu.dma_dst_w) + 63U) >> 6;
                const u32 src_w_gobs  = (std::max<u32>(line_bytes, g_gpu.dma_src_w) + 63U) >> 6;
                const u32 dst_ox      = g_gpu.dma_dst_origin & 0xFFFFU;
                const u32 dst_oy      = (g_gpu.dma_dst_origin >> 16) & 0xFFFFU;
                const u32 src_ox      = g_gpu.dma_src_origin & 0xFFFFU;
                const u32 src_oy      = (g_gpu.dma_src_origin >> 16) & 0xFFFFU;

                for (u32 y = 0; y < lines; ++y) {
                    for (u32 bx = 0; bx < line_bytes; ++bx) {
                        const size_t s_off = src_pitch
                            ? (static_cast<size_t>(y) * g_gpu.dma_src_pitch + bx)
                            : ComputeBlockLinearOffset(src_ox + bx, src_oy + y, src_w_gobs, src_bh_gobs);
                        const size_t d_off = dst_pitch
                            ? (static_cast<size_t>(y) * g_gpu.dma_dst_pitch + bx)
                            : ComputeBlockLinearOffset(dst_ox + bx, dst_oy + y, dst_w_gobs, dst_bh_gobs);
                        if (s_off < src_avail && d_off < dst_avail) {
                            dst[d_off] = src[s_off];
                        }
                    }
                }
            }
        }

        void Execute2DSolidRect(u32 x0, u32 y0, u32 x1, u32 y1) {
            if (x1 <= x0 || y1 <= y0 || g_gpu.twod_dst_w == 0 || g_gpu.twod_dst_h == 0) return;
            const u64 dst_va = (static_cast<u64>(g_gpu.twod_dst_hi & 0xFFU) << 32) | g_gpu.twod_dst_lo;
            size_t avail = 0;
            u8 *dst = ResolveGpuVa(dst_va, std::addressof(avail));
            if (!dst) return;

            x1 = std::min(x1, g_gpu.twod_dst_w);
            y1 = std::min(y1, g_gpu.twod_dst_h);
            const u32 color = g_gpu.twod_prim_color;
            const bool is_pitch = (g_gpu.twod_dst_linear != 0);
            const u32 bh_gobs   = 1U << ((g_gpu.twod_dst_blk >> 4) & 0x7U);
            const u32 w_gobs    = (g_gpu.twod_dst_w * 4U + 63U) >> 6;

            for (u32 y = y0; y < y1; ++y) {
                for (u32 x = x0; x < x1; ++x) {
                    const size_t off = is_pitch
                        ? (static_cast<size_t>(y) * g_gpu.twod_dst_pitch + x * 4U)
                        : ComputeBlockLinearOffset(x * 4U, y, w_gobs, bh_gobs);
                    if (off + 4U <= avail) {
                        *reinterpret_cast<u32 *>(dst + off) = color;
                    }
                }
            }
        }

        void Execute2DBlit(u32 src_x0, u32 src_y0) {
            if (g_gpu.twod_blit_dw == 0 || g_gpu.twod_blit_dh == 0) return;
            const u64 src_va = (static_cast<u64>(g_gpu.twod_src_hi & 0xFFU) << 32) | g_gpu.twod_src_lo;
            const u64 dst_va = (static_cast<u64>(g_gpu.twod_dst_hi & 0xFFU) << 32) | g_gpu.twod_dst_lo;
            size_t src_avail = 0, dst_avail = 0;
            u8 *src = ResolveGpuVa(src_va, std::addressof(src_avail));
            u8 *dst = ResolveGpuVa(dst_va, std::addressof(dst_avail));
            if (!src || !dst) return;

            const bool s_pitch = (g_gpu.twod_src_linear != 0);
            const bool d_pitch = (g_gpu.twod_dst_linear != 0);
            const u32 s_bh     = 1U << ((g_gpu.twod_src_blk >> 4) & 0x7U);
            const u32 d_bh     = 1U << ((g_gpu.twod_dst_blk >> 4) & 0x7U);
            const u32 s_wg     = (std::max<u32>(1U, g_gpu.twod_src_w) * 4U + 63U) >> 6;
            const u32 d_wg     = (std::max<u32>(1U, g_gpu.twod_dst_w) * 4U + 63U) >> 6;

            const u32 copy_w = std::min(g_gpu.twod_blit_dw, g_gpu.twod_dst_w > g_gpu.twod_blit_dx ? (g_gpu.twod_dst_w - g_gpu.twod_blit_dx) : 0U);
            const u32 copy_h = std::min(g_gpu.twod_blit_dh, g_gpu.twod_dst_h > g_gpu.twod_blit_dy ? (g_gpu.twod_dst_h - g_gpu.twod_blit_dy) : 0U);

            for (u32 y = 0; y < copy_h; ++y) {
                for (u32 x = 0; x < copy_w; ++x) {
                    const u32 sx = src_x0 + x;
                    const u32 sy = src_y0 + y;
                    const u32 dx = g_gpu.twod_blit_dx + x;
                    const u32 dy = g_gpu.twod_blit_dy + y;
                    const size_t s_off = s_pitch ? (static_cast<size_t>(sy) * g_gpu.twod_src_pitch + sx * 4U) : ComputeBlockLinearOffset(sx * 4U, sy, s_wg, s_bh);
                    const size_t d_off = d_pitch ? (static_cast<size_t>(dy) * g_gpu.twod_dst_pitch + dx * 4U) : ComputeBlockLinearOffset(dx * 4U, dy, d_wg, d_bh);
                    if (s_off + 4U <= src_avail && d_off + 4U <= dst_avail) {
                        *reinterpret_cast<u32 *>(dst + d_off) = *reinterpret_cast<const u32 *>(src + s_off);
                    }
                }
            }
        }

        struct DecodedTic {
            const u8 *data;
            size_t avail;
            u32 fmt;
            u32 width;
            u32 height;
            u32 pitch;
            u32 bh_gobs;
            u32 bh_l2;
            u32 w_gobs;
            u32 swiz_x, swiz_y, swiz_z, swiz_w;
            bool is_pitch;
            bool valid;
        };

        ALWAYS_INLINE void DecodeBc4Channel(const u8 *blk, u32 lx, u32 ly, u8 &out_v) {
            const u32 a0 = blk[0];
            const u32 a1 = blk[1];
            const u32 bit_idx = (ly * 4U + lx) * 3U;
            const u32 byte_idx = 2U + (bit_idx >> 3);
            const u32 shift = bit_idx & 7U;
            u32 bits = blk[byte_idx];
            if (byte_idx + 1U < 8U) bits |= static_cast<u32>(blk[byte_idx + 1U]) << 8;
            const u32 code = (bits >> shift) & 7U;
            if (code == 0U) out_v = static_cast<u8>(a0);
            else if (code == 1U) out_v = static_cast<u8>(a1);
            else if (a0 > a1) {
                out_v = static_cast<u8>((((8U - code) * a0 + (code - 1U) * a1) * 37U) >> 8);
            } else {
                if (code == 6U) out_v = 0;
                else if (code == 7U) out_v = 255;
                else out_v = static_cast<u8>((((6U - code) * a0 + (code - 1U) * a1) * 51U) >> 8);
            }
        }

        ALWAYS_INLINE void DecodeBc1Color(const u8 *blk, u32 lx, u32 ly, bool allow_alpha, u8 &r, u8 &g, u8 &b, u8 &a) {
            const u32 c0 = static_cast<u32>(blk[0]) | (static_cast<u32>(blk[1]) << 8);
            const u32 c1 = static_cast<u32>(blk[2]) | (static_cast<u32>(blk[3]) << 8);
            const u32 r0_5 = (c0 >> 11) & 31U, g0_6 = (c0 >> 5) & 63U, b0_5 = c0 & 31U;
            const u32 r1_5 = (c1 >> 11) & 31U, g1_6 = (c1 >> 5) & 63U, b1_5 = c1 & 31U;
            const u32 r0 = (r0_5 << 3) | (r0_5 >> 2);
            const u32 g0 = (g0_6 << 2) | (g0_6 >> 4);
            const u32 b0 = (b0_5 << 3) | (b0_5 >> 2);
            const u32 r1 = (r1_5 << 3) | (r1_5 >> 2);
            const u32 g1 = (g1_6 << 2) | (g1_6 >> 4);
            const u32 b1 = (b1_5 << 3) | (b1_5 >> 2);
            const u32 code = (blk[4 + ly] >> (lx * 2U)) & 3U;
            a = 255;
            if (code == 0U) { r = static_cast<u8>(r0); g = static_cast<u8>(g0); b = static_cast<u8>(b0); }
            else if (code == 1U) { r = static_cast<u8>(r1); g = static_cast<u8>(g1); b = static_cast<u8>(b1); }
            else if (c0 > c1 || !allow_alpha) {
                if (code == 2U) { r = static_cast<u8>(((2U * r0 + r1) * 85U) >> 8); g = static_cast<u8>(((2U * g0 + g1) * 85U) >> 8); b = static_cast<u8>(((2U * b0 + b1) * 85U) >> 8); }
                else { r = static_cast<u8>(((r0 + 2U * r1) * 85U) >> 8); g = static_cast<u8>(((g0 + 2U * g1) * 85U) >> 8); b = static_cast<u8>(((b0 + 2U * b1) * 85U) >> 8); }
            } else {
                if (code == 2U) { r = static_cast<u8>((r0 + r1) >> 1); g = static_cast<u8>((g0 + g1) >> 1); b = static_cast<u8>((b0 + b1) >> 1); }
                else { r = 0; g = 0; b = 0; a = 0; }
            }
        }

        ALWAYS_INLINE u8 ApplyTicSwizzle(u32 src, u8 r, u8 g, u8 b, u8 a) {
            switch (src) {
                case 0U: return 0;
                case 2U: return r;
                case 3U: return g;
                case 4U: return b;
                case 5U: return a;
                case 7U: return 255;
                default: return 255;
            }
        }

        ALWAYS_INLINE bool SampleTicTexel(const DecodedTic &t, u32 tx, u32 ty, u8 &or_, u8 &og, u8 &ob, u8 &oa) {
            if (!t.valid) return false;
            if (tx >= t.width) tx = t.width - 1U;
            if (ty >= t.height) ty = t.height - 1U;
            u8 r = 255, g = 255, b = 255, a = 255;
            if (t.fmt == 0x08U) { // RGBA8
                const size_t off = t.is_pitch
                    ? (static_cast<size_t>(ty) * t.pitch + tx * 4U)
                    : ComputeBlockLinearOffsetFast(tx * 4U, ty, t.w_gobs, t.bh_l2);
                if (off + 4U > t.avail) return false;
                r = t.data[off]; g = t.data[off + 1]; b = t.data[off + 2]; a = t.data[off + 3];
            } else if (t.fmt == 0x32U || t.fmt == 0x1DU) { // R8 / R8_UNORM (Switch nn::font 1024x6144 glyph atlas!)
                const size_t off = t.is_pitch
                    ? (static_cast<size_t>(ty) * t.pitch + tx)
                    : ComputeBlockLinearOffsetFast(tx, ty, t.w_gobs, t.bh_l2);
                if (off + 1U > t.avail) return false;
                r = t.data[off]; g = 0; b = 0; a = 255;
            } else if (t.fmt == 0x30U) { // RG8
                const size_t off = t.is_pitch
                    ? (static_cast<size_t>(ty) * t.pitch + tx * 2U)
                    : ComputeBlockLinearOffsetFast(tx * 2U, ty, t.w_gobs, t.bh_l2);
                if (off + 2U > t.avail) return false;
                r = t.data[off]; g = t.data[off + 1]; b = 0; a = 255;
            } else if (t.fmt == 0x24U) { // BC1
                const u32 bx = tx >> 2, by = ty >> 2;
                const size_t off = t.is_pitch
                    ? (static_cast<size_t>(by) * t.pitch + bx * 8U)
                    : ComputeBlockLinearOffsetFast(bx * 8U, by, t.w_gobs, t.bh_l2);
                if (off + 8U > t.avail) return false;
                DecodeBc1Color(t.data + off, tx & 3U, ty & 3U, true, r, g, b, a);
            } else if (t.fmt == 0x26U) { // BC3
                const u32 bx = tx >> 2, by = ty >> 2;
                const size_t off = t.is_pitch
                    ? (static_cast<size_t>(by) * t.pitch + bx * 16U)
                    : ComputeBlockLinearOffsetFast(bx * 16U, by, t.w_gobs, t.bh_l2);
                if (off + 16U > t.avail) return false;
                u8 alpha = 255;
                DecodeBc4Channel(t.data + off, tx & 3U, ty & 3U, alpha);
                DecodeBc1Color(t.data + off + 8, tx & 3U, ty & 3U, false, r, g, b, a);
                a = alpha;
            } else if (t.fmt == 0x27U) { // BC4
                const u32 bx = tx >> 2, by = ty >> 2;
                const size_t off = t.is_pitch
                    ? (static_cast<size_t>(by) * t.pitch + bx * 8U)
                    : ComputeBlockLinearOffsetFast(bx * 8U, by, t.w_gobs, t.bh_l2);
                if (off + 8U > t.avail) return false;
                DecodeBc4Channel(t.data + off, tx & 3U, ty & 3U, r);
                g = 0; b = 0; a = 255;
            } else if (t.fmt == 0x28U) { // BC5 (2-channel: R + G, used for Switch UI circles & masks!)
                const u32 bx = tx >> 2, by = ty >> 2;
                const size_t off = t.is_pitch
                    ? (static_cast<size_t>(by) * t.pitch + bx * 16U)
                    : ComputeBlockLinearOffsetFast(bx * 16U, by, t.w_gobs, t.bh_l2);
                if (off + 16U > t.avail) return false;
                DecodeBc4Channel(t.data + off,     tx & 3U, ty & 3U, r);
                DecodeBc4Channel(t.data + off + 8, tx & 3U, ty & 3U, g);
                b = 0; a = 255;
            } else {
                return false;
            }
            or_ = ApplyTicSwizzle(t.swiz_x, r, g, b, a);
            og  = ApplyTicSwizzle(t.swiz_y, r, g, b, a);
            ob  = ApplyTicSwizzle(t.swiz_z, r, g, b, a);
            oa  = ApplyTicSwizzle(t.swiz_w, r, g, b, a);
            return true;
        }

        void Execute3DDraw() {
            const ColorTargetState &rt = g_gpu.rt[0];
            if (rt.width == 0 || rt.height == 0) return;

            const u64 rt_va = (static_cast<u64>(rt.addr_hi & 0xFFU) << 32) | static_cast<u64>(rt.addr_lo);
            size_t rt_avail = 0;
            u8 *dst = ResolveGpuVa(rt_va, std::addressof(rt_avail));
            if (!dst || rt_avail < 16) return;

            const bool is_pitch = ((rt.memory_mode & 0x1000U) != 0);
            const u32 width_px  = is_pitch ? (rt.width / 4U) : rt.width;
            const u32 height_px = rt.height;
            if (width_px == 0 || width_px > 4096 || height_px > 4096) return;

            g_cnt_drw++;
            g_gpu.last_draw_count++;

            const u32 stride = g_gpu.vtx_ctrl[0] & 0xFFFU;
            const bool is_indexed = (g_gpu.idx_count > 0);
            const u32 count = is_indexed ? g_gpu.idx_count : g_gpu.vtx_count;

            const u64 vtx_va = (static_cast<u64>(g_gpu.vtx_hi[0] & 0xFFU) << 32) | static_cast<u64>(g_gpu.vtx_lo[0]);
            size_t vtx_avail = 0;
            const u8 *vtx_base = ResolveGpuVa(vtx_va, std::addressof(vtx_avail));

            const u64 idx_va = (static_cast<u64>(g_gpu.idx_hi & 0xFFU) << 32) | static_cast<u64>(g_gpu.idx_lo);
            size_t idx_avail = 0;
            const u8 *idx_base = is_indexed ? ResolveGpuVa(idx_va, std::addressof(idx_avail)) : nullptr;

            float vp_sx = 0.0f, vp_sy = 0.0f, vp_ox = 0.0f, vp_oy = 0.0f;
            std::memcpy(std::addressof(vp_sx), std::addressof(g_gpu.viewport_scale_x), 4);
            std::memcpy(std::addressof(vp_sy), std::addressof(g_gpu.viewport_scale_y), 4);
            std::memcpy(std::addressof(vp_ox), std::addressof(g_gpu.viewport_offset_x), 4);
            std::memcpy(std::addressof(vp_oy), std::addressof(g_gpu.viewport_offset_y), 4);
            if (!(vp_sx > 1.0f || vp_sx < -1.0f)) {
                vp_sx = static_cast<float>(width_px) * 0.5f;
                vp_ox = vp_sx;
                vp_sy = static_cast<float>(height_px) * 0.5f;
                vp_oy = vp_sy;
            }

            auto read_index = [&](u32 n) -> u32 {
                if (!is_indexed) return g_gpu.vtx_first + n;
                if (!idx_base) return n;
                const u32 elem = g_gpu.idx_first + n;
                const u32 fmt = g_gpu.idx_fmt & 0x3U;
                if (fmt == 0U) {
                    if (elem < idx_avail) return static_cast<u32>(idx_base[elem]) + g_gpu.vtx_base;
                } else if (fmt == 1U) {
                    if (static_cast<size_t>(elem) * 2U + 2U <= idx_avail) {
                        u16 v = 0;
                        std::memcpy(std::addressof(v), idx_base + static_cast<size_t>(elem) * 2U, 2);
                        return static_cast<u32>(v) + g_gpu.vtx_base;
                    }
                } else {
                    if (static_cast<size_t>(elem) * 4U + 4U <= idx_avail) {
                        u32 v = 0;
                        std::memcpy(std::addressof(v), idx_base + static_cast<size_t>(elem) * 4U, 4);
                        return v + g_gpu.vtx_base;
                    }
                }
                return 0U;
            };

            const u32 pos_off_raw = (g_gpu.vtx_attrib[0] >> 7) & 0x3FFFU;
            const u32 pos_off = (stride >= 8 && pos_off_raw + 8U <= stride) ? pos_off_raw : 0U;

            const u32 *vs_cb3 = nullptr;
            size_t vs_cb3_avail = 0;
            if ((g_gpu.vs_cb_mask & (1U << 3)) != 0) {
                const u8 *p = ResolveGpuVa(g_gpu.vs_cb_va[3], std::addressof(vs_cb3_avail));
                if (p && vs_cb3_avail >= 128) vs_cb3 = reinterpret_cast<const u32 *>(p);
            }
            const u32 *fs_cb3 = nullptr;
            size_t fs_cb3_avail = 0;
            if ((g_gpu.fs_cb_mask & (1U << 3)) != 0) {
                const u8 *p = ResolveGpuVa(g_gpu.fs_cb_va[3], std::addressof(fs_cb3_avail));
                if (p && fs_cb3_avail >= 64) fs_cb3 = reinterpret_cast<const u32 *>(p);
            }
            const u32 *fs_cb2 = nullptr;
            size_t fs_cb2_avail = 0;
            if ((g_gpu.fs_cb_mask & (1U << 2)) != 0) {
                const u8 *p = ResolveGpuVa(g_gpu.fs_cb_va[2], std::addressof(fs_cb2_avail));
                if (p && fs_cb2_avail >= 36) fs_cb2 = reinterpret_cast<const u32 *>(p);
            }

            /* Resolve Maxwell TIC Texture Descriptor from FS CB s2[8] (bindless tex0 handle) */
            DecodedTic tic = {};
            const u32 tex_handle = fs_cb2 ? fs_cb2[8] : 0xFFFFFFFFU;
            if (tex_handle != 0xFFFFFFFFU && tex_handle != 0U) {
                const u32 tid = tex_handle & 0xFFFFFU;
                const u64 tic_pool = (static_cast<u64>(g_gpu.tic_pool_hi & 0xFFU) << 32) | g_gpu.tic_pool_lo;
                size_t tic_avail = 0;
                const u8 *tic_p = (tic_pool && tid < 16384U) ? ResolveGpuVa(tic_pool + static_cast<u64>(tid) * 32ULL, std::addressof(tic_avail)) : nullptr;
                if (tic_p && tic_avail >= 32) {
                    const u32 *tw = reinterpret_cast<const u32 *>(tic_p);
                    const u32 fmt = tw[0] & 0x7FU;
                    const u64 tex_va = (static_cast<u64>(tw[2] & 0xFFFFU) << 32) | static_cast<u64>(tw[1]);
                    const u32 hdr_ver = (tw[2] >> 21) & 0x7U;
                    const u32 tw_w = (tw[4] & 0xFFFFU) + 1U;
                    const u32 tw_h = (tw[5] & 0xFFFFU) + 1U;
                    const u32 bh_l2 = (tw[3] >> 3) & 0x7U;
                    if (tex_va != 0 && tw_w <= 8192 && tw_h <= 8192) {
                        size_t d_avail = 0;
                        const u8 *d_ptr = ResolveGpuVa(tex_va, std::addressof(d_avail));
                        if (d_ptr && d_avail >= 8) {
                            tic.data     = d_ptr;
                            tic.avail    = d_avail;
                            tic.fmt      = fmt;
                            tic.width    = tw_w;
                            tic.height   = tw_h;
                            tic.is_pitch = (hdr_ver == 1U);
                            tic.pitch    = (tw[3] & 0xFFFFU) << 5;
                            tic.bh_l2    = bh_l2;
                            tic.bh_gobs  = 1U << bh_l2;
                            tic.swiz_x   = (tw[0] >> 19) & 7U;
                            tic.swiz_y   = (tw[0] >> 22) & 7U;
                            tic.swiz_z   = (tw[0] >> 25) & 7U;
                            tic.swiz_w   = (tw[0] >> 28) & 7U;
                            u32 row_bytes = 0;
                            if (fmt == 0x08U) row_bytes = tw_w * 4U;
                            else if (fmt == 0x30U) row_bytes = tw_w * 2U;
                            else if (fmt == 0x32U || fmt == 0x1DU) row_bytes = tw_w;
                            else if (fmt == 0x24U || fmt == 0x27U) row_bytes = ((tw_w + 3U) >> 2) * 8U;
                            else if (fmt == 0x26U || fmt == 0x28U) row_bytes = ((tw_w + 3U) >> 2) * 16U;
                            if (row_bytes > 0 && !(tw_w == 1U && tw_h == 1U)) {
                                tic.w_gobs = (row_bytes + 63U) >> 6;
                                tic.valid  = true;
                            }
                        }
                    }
                }
            }

            /* =====================================================================
             * Nintendo Switch nn::font Built-In Instanced Shader Fast Path (BNSH #0)
             * Reads 64-byte PerCharacterParam from SSBO pointer at VS_CB0[0x110..0x114]
             * indexed by gl_InstanceID (tracked via 0x0586 VERTEX_BEGIN_GL bit 26).
             * ===================================================================== */
            if (tic.valid && (tic.fmt == 0x1DU || tic.fmt == 0x32U) && vs_cb3 && (g_gpu.vs_cb_mask & 1U) != 0) {
                float f_pr[16] = {};
                std::memcpy(f_pr, vs_cb3, 64);
                const bool is_font_proj = (f_pr[0] > 1e-5f && f_pr[0] < 0.1f && f_pr[5] < -1e-5f && f_pr[5] > -0.1f && f_pr[15] > 0.5f && f_pr[15] < 2.0f);
                if (is_font_proj) {
                    size_t cb0_avail = 0;
                    const u8 *cb0_p = ResolveGpuVa(g_gpu.vs_cb_va[0], std::addressof(cb0_avail));
                    if (cb0_p && cb0_avail >= 0x118U) {
                        const u32 *cb0_w = reinterpret_cast<const u32 *>(cb0_p);
                        const u64 ssbo_va = static_cast<u64>(cb0_w[0x110U / 4U]) | (static_cast<u64>(cb0_w[0x114U / 4U] & 0xFFU) << 32);
                        size_t ssbo_avail = 0;
                        const u8 *char_p = ssbo_va ? ResolveGpuVa(ssbo_va + static_cast<u64>(g_gpu.instance_id) * 64ULL, std::addressof(ssbo_avail)) : nullptr;
                        if (char_p && ssbo_avail >= 48U) {
                            const u64 r8_t0 = static_cast<u64>(os::GetSystemTick().GetInt64Value());
                            float cf[8] = {};
                            std::memcpy(cf, char_p, 32);
                            const float sx = cf[0], sy = cf[1], px_o = cf[2], py_o = cf[3];
                            const float cu0 = cf[4], cv0 = cf[5], cu1 = cf[6], cv1 = cf[7];
                            u32 col0 = 0, col1 = 0;
                            std::memcpy(std::addressof(col0), char_p + 32, 4);
                            std::memcpy(std::addressof(col1), char_p + 36, 4);

                            /* Transform (vx=0..1, vy=0..1) -> world (sx*vx + px_o, sy*vy + py_o) -> clip -> screen */
                            const float wx0 = px_o, wx1 = px_o + sx;
                            const float wy0 = py_o, wy1 = py_o + sy;
                            const float sx0_f = (wx0 * f_pr[0] + wy0 * f_pr[1] + f_pr[3]) * vp_sx + vp_ox;
                            const float sx1_f = (wx1 * f_pr[0] + wy1 * f_pr[1] + f_pr[3]) * vp_sx + vp_ox;
                            const float sy0_f = (wx0 * f_pr[4] + wy0 * f_pr[5] + f_pr[7]) * vp_sy + vp_oy;
                            const float sy1_f = (wx1 * f_pr[4] + wy1 * f_pr[5] + f_pr[7]) * vp_sy + vp_oy;

                            const float fmin_x = std::min(sx0_f, sx1_f), fmax_x = std::max(sx0_f, sx1_f);
                            const float fmin_y = std::min(sy0_f, sy1_f), fmax_y = std::max(sy0_f, sy1_f);
                            if (fmax_x > fmin_x && fmax_y > fmin_y && fmax_x > 0.0f && fmax_y > 0.0f &&
                                fmin_x < static_cast<float>(width_px) && fmin_y < static_cast<float>(height_px)) {
                                u32 gx0 = static_cast<u32>(std::max<int>(0, static_cast<int>(fmin_x)));
                                u32 gy0 = static_cast<u32>(std::max<int>(0, static_cast<int>(fmin_y)));
                                u32 gx1 = std::min<u32>(width_px,  static_cast<u32>(std::max<int>(0, static_cast<int>(fmax_x + 0.5f))));
                                u32 gy1 = std::min<u32>(height_px, static_cast<u32>(std::max<int>(0, static_cast<int>(fmax_y + 0.5f))));
                                if (g_gpu.scissor_enable) {
                                    const u32 scx0 = g_gpu.scissor_horiz & 0xFFFFU;
                                    const u32 scx1 = (g_gpu.scissor_horiz >> 16) & 0xFFFFU;
                                    const u32 scy0 = g_gpu.scissor_vert & 0xFFFFU;
                                    const u32 scy1 = (g_gpu.scissor_vert >> 16) & 0xFFFFU;
                                    if (scx1 > scx0 && scy1 > scy0) {
                                        gx0 = std::max(gx0, scx0); gy0 = std::max(gy0, scy0);
                                        gx1 = std::min(gx1, scx1); gy1 = std::min(gy1, scy1);
                                    }
                                }
                                if (gx1 > gx0 && gy1 > gy0 && (gx1 - gx0) <= 256U && (gy1 - gy0) <= 256U) {
                                    g_prof_r8_n++;
                                    g_prof_r8_px += (gx1 - gx0) * (gy1 - gy0);
                                    /* Extract color: oColor (col0 RGBA8) modulated by whiteColor/blackColor (vs_cb3[16..23]) */
                                    const u32 oc_r = col0 ? ( col0        & 0xFFU) : 255U;
                                    const u32 oc_g = col0 ? ((col0 >>  8) & 0xFFU) : 255U;
                                    const u32 oc_b = col0 ? ((col0 >> 16) & 0xFFU) : 255U;
                                    const u32 oc_a = col0 ? ((col0 >> 24) & 0xFFU) : 255U;
                                    const u32 wc_r = FloatToU8(vs_cb3[16]);
                                    const u32 wc_g = FloatToU8(vs_cb3[17]);
                                    const u32 wc_b = FloatToU8(vs_cb3[18]);
                                    const u32 wc_a = FloatToU8(vs_cb3[19]);
                                    const u32 bc_r = FloatToU8(vs_cb3[20]);
                                    const u32 bc_g = FloatToU8(vs_cb3[21]);
                                    const u32 bc_b = FloatToU8(vs_cb3[22]);
                                    /* In Switch Basic White theme, blackColor=#323232 & whiteColor=#CDCDCD; use oColor if dark, else bc/wc */
                                    u32 gr = (oc_r * ((bc_r + wc_r) > 255U ? bc_r : (wc_r ? wc_r : 255U))) >> 8;
                                    u32 gg = (oc_g * ((bc_g + wc_g) > 255U ? bc_g : (wc_g ? wc_g : 255U))) >> 8;
                                    u32 gb = (oc_b * ((bc_b + wc_b) > 255U ? bc_b : (wc_b ? wc_b : 255U))) >> 8;
                                    if ((oc_r < 240U || oc_g < 240U || oc_b < 240U) && col0 != 0U) {
                                        gr = oc_r; gg = oc_g; gb = oc_b;
                                    } else if (bc_r > 0U || bc_g > 0U || bc_b > 0U) {
                                        gr = bc_r; gg = bc_g; gb = bc_b;
                                    }
                                    const u32 ga = (oc_a * (wc_a ? wc_a : 255U)) >> 8;

                                    if (ga > 0U) {
                                        const bool is_bgra_f = ((rt.format & 0xFFU) == 0xCFU || (rt.format & 0xFFU) == 0xCEU);
                                        u32 f_bh_log2 = (rt.memory_mode >> 4) & 0x7U;
                                        if (f_bh_log2 == 0 && height_px >= 720) f_bh_log2 = 4;
                                        const u32 f_bh_gobs = 1U << f_bh_log2;
                                        const u32 f_w_gobs  = (width_px * 4U + 63U) >> 6;
                                        const u32 f_blk_stride = f_bh_gobs * 512U;

                                        const u32 tic_w = tic.width, tic_h = tic.height;
                                        const u32 tic_stride = tic.is_pitch ? tic.pitch : tic_w;
                                        const u8 *tic_data = tic.data;
                                        const size_t tic_avail = tic.avail;

                                        const float u_left  = (sx0_f <= sx1_f) ? cu0 : cu1;
                                        const float u_right = (sx0_f <= sx1_f) ? cu1 : cu0;
                                        const float v_top   = (sy0_f <= sy1_f) ? cv0 : cv1;
                                        const float v_bot   = (sy0_f <= sy1_f) ? cv1 : cv0;
                                        const float inv_gw  = 1.0f / std::max<float>(1.0f, fmax_x - fmin_x);
                                        const float inv_gh  = 1.0f / std::max<float>(1.0f, fmax_y - fmin_y);
                                        const float dtu     = (u_right - u_left) * inv_gw;
                                        const float dtv     = (v_bot - v_top) * inv_gh;

                                        for (u32 y = gy0; y < gy1; ++y) {
                                            float tv = v_top + (static_cast<float>(y) - fmin_y) * dtv;
                                            if (!(tv >= 0.0f)) tv = 0.0f; else if (tv > 0.9999f) tv = 0.9999f;
                                            u32 ty = static_cast<u32>(tv * tic_h);
                                            if (ty >= tic_h) ty = tic_h - 1U;
                                            /* nn::font 1024x6144 R8_UNORM glyph atlas is stored linearly (pitch = width) */
                                            const size_t t_row_base = static_cast<size_t>(ty) * tic_stride;
                                            const u32 gy_t = y >> 3;
                                            const size_t row_base = is_pitch
                                                ? (static_cast<size_t>(y) * rt.width)
                                                : (static_cast<size_t>((gy_t >> f_bh_log2) * f_w_gobs) * f_blk_stride
                                                   + static_cast<size_t>(gy_t & (f_bh_gobs - 1U)) * 512U
                                                   + (((y & 6U) << 5) | ((y & 1U) << 4)));
                                            float tu = u_left + (static_cast<float>(gx0) - fmin_x) * dtu;
                                            for (u32 x = gx0; x < gx1; ++x, tu += dtu) {
                                                float cl_u = (!(tu >= 0.0f)) ? 0.0f : ((tu > 0.9999f) ? 0.9999f : tu);
                                                u32 tx = static_cast<u32>(cl_u * tic_w);
                                                if (tx >= tic_w) tx = tic_w - 1U;
                                                const size_t toff = t_row_base + tx;
                                                if (toff >= tic_avail) continue;
                                                const u32 cov = tic_data[toff];
                                                if (cov == 0U) continue;
                                                const u32 sa = (cov * ga) >> 8;
                                                if (sa == 0U) continue;
                                                size_t off;
                                                if (is_pitch) {
                                                    off = row_base + x * 4U;
                                                } else {
                                                    const u32 bx = x << 2;
                                                    const u32 xb = bx & 63U;
                                                    off = row_base + static_cast<size_t>(bx >> 6) * f_blk_stride
                                                        + (((xb & 32U) << 3) | ((xb & 16U) << 1) | (xb & 15U));
                                                }
                                                if (off + 4U > rt_avail) continue;
                                                u8 *p_dst = dst + off;
                                                if (sa >= 254U) {
                                                    *reinterpret_cast<u32 *>(p_dst) = is_bgra_f
                                                        ? (0xFF000000U | (gr << 16) | (gg << 8) | gb)
                                                        : (0xFF000000U | (gb << 16) | (gg << 8) | gr);
                                                } else {
                                                    const u32 dp = *reinterpret_cast<const u32 *>(p_dst);
                                                    const u32 dr = is_bgra_f ? ((dp >> 16) & 0xFFU) : (dp & 0xFFU);
                                                    const u32 dg = (dp >> 8) & 0xFFU;
                                                    const u32 db = is_bgra_f ? (dp & 0xFFU) : ((dp >> 16) & 0xFFU);
                                                    const u32 ia = 255U - sa;
                                                    const u32 or_ = (gr * sa + dr * ia) >> 8;
                                                    const u32 og  = (gg * sa + dg * ia) >> 8;
                                                    const u32 ob  = (gb * sa + db * ia) >> 8;
                                                    *reinterpret_cast<u32 *>(p_dst) = is_bgra_f
                                                        ? (0xFF000000U | (or_ << 16) | (og << 8) | ob)
                                                        : (0xFF000000U | (ob  << 16) | (og << 8) | or_);
                                                }
                                            }
                                        }
                                    }
                                }
                            }
                            g_prof_r8_t += static_cast<u64>(os::GetSystemTick().GetInt64Value()) - r8_t0;
                            return;
                        }
                    }
                }
            }

            if (stride < 8 || count < 3 || count > 65536 || !vtx_base || vtx_avail < stride) return;
            if (is_indexed && !idx_base) return;

            /* Exact nn::ui2d VS CB s3 layout:
             * w[0..15]   = mat4   u_projMtx
             * w[16..27]  = mat3x4 u_mvMtx
             * w[28..35]  = mat2x4 u_texMtx0
             * w[132..135]= vec4   (pane_w, pane_h, origin_x, origin_y) */
            bool use_mvp = false;
            float pr[16] = {};
            float mv[12] = {};
            float pane_w = 1.0f, pane_h = 1.0f, orig_x = 0.0f, orig_y = 0.0f;
            bool has_pane_size = false;
            if (vs_cb3) {
                std::memcpy(pr, vs_cb3, 64);
                std::memcpy(mv, vs_cb3 + 16, 48);
                const bool pr_ok = (pr[0] > 1e-5f && pr[0] < 0.1f && pr[5] > 1e-5f && pr[5] < 0.1f && pr[15] > 0.5f && pr[15] < 2.0f);
                const float mv_mag = (mv[0] < 0 ? -mv[0] : mv[0]) + (mv[1] < 0 ? -mv[1] : mv[1])
                                   + (mv[4] < 0 ? -mv[4] : mv[4]) + (mv[5] < 0 ? -mv[5] : mv[5]);
                if (pr_ok && mv_mag > 1e-4f && mv_mag < 1e6f) {
                    use_mvp = true;
                    if (vs_cb3_avail >= 544) {
                        float pw = 0.0f, ph = 0.0f, ox = 0.0f, oy = 0.0f;
                        std::memcpy(std::addressof(pw), vs_cb3 + 132, 4);
                        std::memcpy(std::addressof(ph), vs_cb3 + 133, 4);
                        std::memcpy(std::addressof(ox), vs_cb3 + 134, 4);
                        std::memcpy(std::addressof(oy), vs_cb3 + 135, 4);
                        if (pw >= 1.0f && pw <= 4096.0f && ph >= 1.0f && ph <= 4096.0f &&
                            ox >= -4096.0f && ox <= 4096.0f && oy >= -4096.0f && oy <= 4096.0f) {
                            pane_w = pw;
                            pane_h = ph;
                            orig_x = ox;
                            orig_y = oy;
                            has_pane_size = true;
                        }
                    }
                }
            }

            const bool is_circle_btn = (!tic.valid && pane_w >= 68.0f && pane_w <= 76.0f && pane_h >= 68.0f && pane_h <= 76.0f);

            u32 bh_log2 = (rt.memory_mode >> 4) & 0x7U;
            if (bh_log2 == 0 && height_px >= 720) bh_log2 = 4;
            const u32 bh_gobs = 1U << bh_log2;
            const u32 w_gobs  = (width_px * 4U + 63U) >> 6;

            /* Multi-quad per-vertex UV fast path (nn::font text strings & 9-slice UI batches) */
            u32 uv_off = 0xFFFFFFFFU;
            if (tic.valid && is_indexed && count > 6U && (count % 6U) == 0U && count <= 3072U && stride >= 16U) {
                for (u32 a = 1U; a < 5U; ++a) {
                    const u32 attr = g_gpu.vtx_attrib[a];
                    const bool is_const = (attr & (1U << 6)) != 0;
                    const u32  a_off    = (attr >> 7) & 0x3FFFU;
                    const u32  a_sz     = (attr >> 21) & 0x3FU;
                    const u32  a_ty     = (attr >> 27) & 7U;
                    if (!is_const && a_ty == 7U && a_sz == 0x04U && a_off != pos_off && a_off + 8U <= stride) {
                        uv_off = a_off;
                        break;
                    }
                }
            }

            if (uv_off != 0xFFFFFFFFU) {
                const u64 mq_t0 = static_cast<u64>(os::GetSystemTick().GetInt64Value());
                g_prof_mq_n++;
                const bool is_bgra = ((rt.format & 0xFFU) == 0xCFU || (rt.format & 0xFFU) == 0xCEU);
                u32 fill_r = 255, fill_g = 255, fill_b = 255, fill_a = 255;
                u32 c0_r = 0, c0_g = 0, c0_b = 0, c1_r = 0, c1_g = 0, c1_b = 0;
                bool two_color_tev = false;
                if (fs_cb3) {
                    const u32 wr = FloatToU8(fs_cb3[4]);
                    const u32 wg = FloatToU8(fs_cb3[5]);
                    const u32 wb = FloatToU8(fs_cb3[6]);
                    const u32 br = FloatToU8(fs_cb3[0]);
                    const u32 bg = FloatToU8(fs_cb3[1]);
                    const u32 bb = FloatToU8(fs_cb3[2]);
                    const u32 ba = FloatToU8(fs_cb3[3]);
                    if ((wr | wg | wb) != 0 && (br | bg | bb) != 0) {
                        c0_r = br; c0_g = bg; c0_b = bb;
                        c1_r = wr; c1_g = wg; c1_b = wb;
                        fill_r = wr; fill_g = wg; fill_b = wb;
                        if (ba > 0) fill_a = ba;
                        two_color_tev = true;
                    } else if ((wr | wg | wb) != 0) {
                        fill_r = wr; fill_g = wg; fill_b = wb;
                    } else if ((br | bg | bb) != 0) {
                        fill_r = br; fill_g = bg; fill_b = bb;
                        if (ba > 0) fill_a = ba;
                    }
                }
                const u32 num_quads = count / 6U;
                const u32 blk_stride = bh_gobs * 512U;
                for (u32 q = 0; q < num_quads; ++q) {
                    float qmin_x = 1e9f, qmin_y = 1e9f, qmax_x = -1e9f, qmax_y = -1e9f;
                    float qmin_u = 1e9f, qmin_v = 1e9f, qmax_u = -1e9f, qmax_v = -1e9f;
                    bool qok = false;
                    for (u32 k = 0; k < 6U; ++k) {
                        const u32 vi = read_index(q * 6U + k);
                        const size_t base_v = static_cast<size_t>(vi) * stride;
                        if (base_v + stride > vtx_avail) continue;
                        float fx = 0.0f, fy = 0.0f, fu = 0.0f, fv = 0.0f;
                        std::memcpy(std::addressof(fx), vtx_base + base_v + pos_off, 4);
                        std::memcpy(std::addressof(fy), vtx_base + base_v + pos_off + 4, 4);
                        std::memcpy(std::addressof(fu), vtx_base + base_v + uv_off, 4);
                        std::memcpy(std::addressof(fv), vtx_base + base_v + uv_off + 4, 4);
                        if (!(fx > -1e5f && fx < 1e5f && fy > -1e5f && fy < 1e5f)) continue;
                        float px = fx, py = fy;
                        if (use_mvp) {
                            const float vx = mv[0] * fx + mv[1] * fy + mv[3];
                            const float vy = mv[4] * fx + mv[5] * fy + mv[7];
                            const float vz = mv[8] * fx + mv[9] * fy + mv[11];
                            const float cx = pr[0] * vx + pr[1] * vy + pr[2] * vz + pr[3];
                            const float cy = pr[4] * vx + pr[5] * vy + pr[6] * vz + pr[7];
                            const float cw = pr[12] * vx + pr[13] * vy + pr[14] * vz + pr[15];
                            const float inv_w = (cw > 1e-5f || cw < -1e-5f) ? (1.0f / cw) : 1.0f;
                            px = (cx * inv_w) * vp_sx + vp_ox;
                            py = (cy * inv_w) * vp_sy + vp_oy;
                        } else if (fx >= -2.0f && fx <= 2.0f && fy >= -2.0f && fy <= 2.0f) {
                            px = fx * vp_sx + vp_ox;
                            py = fy * vp_sy + vp_oy;
                        }
                        if (px < qmin_x) qmin_x = px;
                        if (px > qmax_x) qmax_x = px;
                        if (py < qmin_y) qmin_y = py;
                        if (py > qmax_y) qmax_y = py;
                        if (fu < qmin_u) qmin_u = fu;
                        if (fu > qmax_u) qmax_u = fu;
                        if (fv < qmin_v) qmin_v = fv;
                        if (fv > qmax_v) qmax_v = fv;
                        qok = true;
                    }
                    if (!qok || qmax_x <= qmin_x || qmax_y <= qmin_y) continue;
                    u32 qx0 = static_cast<u32>(std::max<int>(0, static_cast<int>(qmin_x)));
                    u32 qy0 = static_cast<u32>(std::max<int>(0, static_cast<int>(qmin_y)));
                    u32 qx1 = std::min<u32>(width_px,  static_cast<u32>(std::max<int>(0, static_cast<int>(qmax_x + 0.5f))));
                    u32 qy1 = std::min<u32>(height_px, static_cast<u32>(std::max<int>(0, static_cast<int>(qmax_y + 0.5f))));
                    if (g_gpu.scissor_enable) {
                        const u32 sx0 = g_gpu.scissor_horiz & 0xFFFFU;
                        const u32 sx1 = (g_gpu.scissor_horiz >> 16) & 0xFFFFU;
                        const u32 sy0 = g_gpu.scissor_vert & 0xFFFFU;
                        const u32 sy1 = (g_gpu.scissor_vert >> 16) & 0xFFFFU;
                        if (sx1 > sx0 && sy1 > sy0) {
                            qx0 = std::max(qx0, sx0); qy0 = std::max(qy0, sy0);
                            qx1 = std::min(qx1, sx1); qy1 = std::min(qy1, sy1);
                        }
                    }
                    if (qx1 <= qx0 || qy1 <= qy0) continue;
                    const bool is_r8_glyph = (tic.fmt == 0x1DU || tic.fmt == 0x32U);
                    if (is_r8_glyph && (qx1 - qx0) > 256U && (qy1 - qy0) > 256U) continue;
                    g_prof_mq_px += (qx1 - qx0) * (qy1 - qy0);
                    const float inv_qdx = 1.0f / std::max<float>(1.0f, qmax_x - qmin_x);
                    const float inv_qdy = 1.0f / std::max<float>(1.0f, qmax_y - qmin_y);
                    const float du = (qmax_u - qmin_u) * inv_qdx;
                    const float dv = (qmax_v - qmin_v) * inv_qdy;
                    for (u32 y = qy0; y < qy1; ++y) {
                        float tv = is_r8_glyph
                            ? (qmax_v - (static_cast<float>(y) - qmin_y) * dv)
                            : (qmin_v + (static_cast<float>(y) - qmin_y) * dv);
                        if (!(tv > 0.0f)) tv = 0.0f; else if (tv > 0.9999f) tv = 0.9999f;
                        const u32 ty = static_cast<u32>(tv * tic.height);
                        const u32 gob_y_total = y >> 3;
                        const size_t row_base = is_pitch
                            ? (static_cast<size_t>(y) * rt.width)
                            : (static_cast<size_t>((gob_y_total >> bh_log2) * w_gobs) * blk_stride
                               + static_cast<size_t>(gob_y_total & (bh_gobs - 1U)) * 512U
                               + (((y & 6U) << 5) | ((y & 1U) << 4)));
                        float tu = qmin_u + (static_cast<float>(qx0) - qmin_x) * du;
                        for (u32 x = qx0; x < qx1; ++x, tu += du) {
                            float cl_u = (!(tu > 0.0f)) ? 0.0f : ((tu > 0.9999f) ? 0.9999f : tu);
                            const u32 tx = static_cast<u32>(cl_u * tic.width);
                            u32 sr, sg, sb, sa;
                            if (is_r8_glyph) {
                                const size_t toff = tic.is_pitch
                                    ? (static_cast<size_t>(ty) * tic.pitch + tx)
                                    : ComputeBlockLinearOffsetFast(tx, ty, tic.w_gobs, tic.bh_l2);
                                if (toff >= tic.avail) continue;
                                const u32 cov = tic.data[toff];
                                if (cov == 0U) continue;
                                sa = (cov * fill_a) >> 8;
                                sr = fill_r; sg = fill_g; sb = fill_b;
                            } else {
                                u8 tr = 255, tg = 255, tb = 255, ta = 255;
                                if (!SampleTicTexel(tic, tx, ty, tr, tg, tb, ta)) continue;
                                if (two_color_tev) {
                                    sr = (c0_r * (255U - tr) + c1_r * tr) >> 8;
                                    sg = (c0_g * (255U - tg) + c1_g * tg) >> 8;
                                    sb = (c0_b * (255U - tb) + c1_b * tb) >> 8;
                                    sa = (ta * fill_a) >> 8;
                                } else {
                                    sr = (tr * fill_r) >> 8; sg = (tg * fill_g) >> 8; sb = (tb * fill_b) >> 8;
                                    sa = (ta * fill_a) >> 8;
                                }
                            }
                            if (sa == 0U) continue;
                            size_t off;
                            if (is_pitch) {
                                off = row_base + x * 4U;
                            } else {
                                const u32 bx = x << 2;
                                const u32 xb = bx & 63U;
                                off = row_base + static_cast<size_t>(bx >> 6) * blk_stride
                                    + (((xb & 32U) << 3) | ((xb & 16U) << 1) | (xb & 15U));
                            }
                            if (off + 4U > rt_avail) continue;
                            u8 *p_dst = dst + off;
                            if (sa >= 254U) {
                                *reinterpret_cast<u32 *>(p_dst) = is_bgra
                                    ? (0xFF000000U | (sr << 16) | (sg << 8) | sb)
                                    : (0xFF000000U | (sb << 16) | (sg << 8) | sr);
                            } else {
                                const u32 dp = *reinterpret_cast<const u32 *>(p_dst);
                                const u32 dr = is_bgra ? ((dp >> 16) & 0xFFU) : (dp & 0xFFU);
                                const u32 dg = (dp >> 8) & 0xFFU;
                                const u32 db = is_bgra ? (dp & 0xFFU) : ((dp >> 16) & 0xFFU);
                                const u32 ia = 255U - sa;
                                const u32 or_ = (sr * sa + dr * ia) >> 8;
                                const u32 og  = (sg * sa + dg * ia) >> 8;
                                const u32 ob  = (sb * sa + db * ia) >> 8;
                                *reinterpret_cast<u32 *>(p_dst) = is_bgra
                                    ? (0xFF000000U | (or_ << 16) | (og << 8) | ob)
                                    : (0xFF000000U | (ob  << 16) | (og << 8) | or_);
                            }
                        }
                    }
                }
                g_prof_mq_t += static_cast<u64>(os::GetSystemTick().GetInt64Value()) - mq_t0;
                return;
            }

            float min_x = 1e9f, min_y = 1e9f, max_x = -1e9f, max_y = -1e9f;
            bool valid_coords = false;
            const u32 max_scan = std::min<u32>(count, 1024U);

            for (u32 n = 0; n < max_scan; ++n) {
                const u32 vi = read_index(n);
                const size_t voff = static_cast<size_t>(vi) * stride + pos_off;
                if (voff + 8U > vtx_avail) continue;
                const u8 *vp = vtx_base + voff;
                float fx = 0.0f, fy = 0.0f;
                std::memcpy(std::addressof(fx), vp, 4);
                std::memcpy(std::addressof(fy), vp + 4, 4);
                if (!(fx > -1e5f && fx < 1e5f && fy > -1e5f && fy < 1e5f)) continue;

                float px = fx, py = fy;
                if (use_mvp) {
                    float lx = fx, ly = fy;
                    if (has_pane_size && fx >= -1.01f && fx <= 1.01f && fy >= -1.01f && fy <= 1.01f) {
                        lx =  fx * pane_w + orig_x;
                        ly = -fy * pane_h + orig_y;
                    }
                    const float vx = mv[0] * lx + mv[1] * ly + mv[3];
                    const float vy = mv[4] * lx + mv[5] * ly + mv[7];
                    const float vz = mv[8] * lx + mv[9] * ly + mv[11];
                    const float cx = pr[0] * vx + pr[1] * vy + pr[2] * vz + pr[3];
                    const float cy = pr[4] * vx + pr[5] * vy + pr[6] * vz + pr[7];
                    const float cw = pr[12] * vx + pr[13] * vy + pr[14] * vz + pr[15];
                    const float inv_w = (cw > 1e-5f || cw < -1e-5f) ? (1.0f / cw) : 1.0f;
                    px = (cx * inv_w) * vp_sx + vp_ox;
                    py = (cy * inv_w) * vp_sy + vp_oy;
                } else if (fx >= -2.0f && fx <= 2.0f && fy >= -2.0f && fy <= 2.0f) {
                    px = fx * vp_sx + vp_ox;
                    py = fy * vp_sy + vp_oy;
                }
                if (px < min_x) min_x = px;
                if (px > max_x) max_x = px;
                if (py < min_y) min_y = py;
                if (py > max_y) max_y = py;
                valid_coords = true;
            }

            if (!valid_coords || max_x <= min_x || max_y <= min_y) return;
            u32 x0 = static_cast<u32>(std::max<int>(0, static_cast<int>(min_x)));
            u32 y0 = static_cast<u32>(std::max<int>(0, static_cast<int>(min_y)));
            u32 x1 = std::min<u32>(width_px,  static_cast<u32>(std::max<int>(0, static_cast<int>(max_x))));
            u32 y1 = std::min<u32>(height_px, static_cast<u32>(std::max<int>(0, static_cast<int>(max_y))));
            if (g_gpu.scissor_enable) {
                const u32 sx0 = g_gpu.scissor_horiz & 0xFFFFU;
                const u32 sx1 = (g_gpu.scissor_horiz >> 16) & 0xFFFFU;
                const u32 sy0 = g_gpu.scissor_vert & 0xFFFFU;
                const u32 sy1 = (g_gpu.scissor_vert >> 16) & 0xFFFFU;
                if (sx1 > sx0 && sy1 > sy0) {
                    x0 = std::max(x0, sx0);
                    y0 = std::max(y0, sy0);
                    x1 = std::min(x1, sx1);
                    y1 = std::min(y1, sy1);
                }
            }
            if (x1 <= x0 || y1 <= y0 || (x1 - x0) > width_px || (y1 - y0) > height_px) return;

            /* Extract real material colors from FS CB s3 (Color0 = w[0..3], Color1 = w[4..7]) */
            const bool is_bgra = ((rt.format & 0xFFU) == 0xCFU || (rt.format & 0xFFU) == 0xCEU);
            u32 fill_r = 255, fill_g = 255, fill_b = 255, fill_a = 255;
            u32 c0_r = 0, c0_g = 0, c0_b = 0, c1_r = 0, c1_g = 0, c1_b = 0;
            bool two_color_tev = false;
            if (fs_cb3) {
                const u32 wr = FloatToU8(fs_cb3[4]);
                const u32 wg = FloatToU8(fs_cb3[5]);
                const u32 wb = FloatToU8(fs_cb3[6]);
                const u32 br = FloatToU8(fs_cb3[0]);
                const u32 bg = FloatToU8(fs_cb3[1]);
                const u32 bb = FloatToU8(fs_cb3[2]);
                const u32 ba = FloatToU8(fs_cb3[3]);
                if ((wr | wg | wb) != 0 && (br | bg | bb) != 0) {
                    c0_r = br; c0_g = bg; c0_b = bb;
                    c1_r = wr; c1_g = wg; c1_b = wb;
                    fill_r = wr; fill_g = wg; fill_b = wb;
                    if (ba > 0) fill_a = ba;
                    two_color_tev = true;
                } else if ((wr | wg | wb) != 0) {
                    fill_r = wr; fill_g = wg; fill_b = wb;
                } else if ((br | bg | bb) != 0) {
                    fill_r = br; fill_g = bg; fill_b = bb;
                    if (ba > 0) fill_a = ba;
                }
            }

            float tm[8] = { 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, -1.0f, 0.0f, 1.0f };
            float u00 = 0.0f, v00 = 0.0f, u10 = 1.0f, v10 = 0.0f;
            float u01 = 0.0f, v01 = 1.0f, u11 = 1.0f, v11 = 1.0f;
            if (vs_cb3) {
                std::memcpy(tm, vs_cb3 + 28, 32);
                float c_u00 = 0.0f, c_v00 = 0.0f, c_u10 = 0.0f, c_v10 = 0.0f;
                float c_u01 = 0.0f, c_v01 = 0.0f, c_u11 = 0.0f, c_v11 = 0.0f;
                std::memcpy(std::addressof(c_u00), vs_cb3 + 56, 4);
                std::memcpy(std::addressof(c_v00), vs_cb3 + 57, 4);
                std::memcpy(std::addressof(c_u10), vs_cb3 + 60, 4);
                std::memcpy(std::addressof(c_v10), vs_cb3 + 61, 4);
                std::memcpy(std::addressof(c_u01), vs_cb3 + 64, 4);
                std::memcpy(std::addressof(c_v01), vs_cb3 + 65, 4);
                std::memcpy(std::addressof(c_u11), vs_cb3 + 68, 4);
                std::memcpy(std::addressof(c_v11), vs_cb3 + 69, 4);
                const float du = (c_u10 - c_u00 < 0 ? -(c_u10 - c_u00) : (c_u10 - c_u00))
                               + (c_u11 - c_u01 < 0 ? -(c_u11 - c_u01) : (c_u11 - c_u01));
                const float dv = (c_v01 - c_v00 < 0 ? -(c_v01 - c_v00) : (c_v01 - c_v00))
                               + (c_v11 - c_v10 < 0 ? -(c_v11 - c_v10) : (c_v11 - c_v10));
                if (du > 0.01f && dv > 0.01f && du < 64.0f && dv < 64.0f) {
                    u00 = c_u00; v00 = c_v00; u10 = c_u10; v10 = c_v10;
                    u01 = c_u01; v01 = c_v01; u11 = c_u11; v11 = c_v11;
                }
            }
            const float inv_dx = 1.0f / std::max<float>(1.0f, max_x - min_x);
            const float inv_dy = 1.0f / std::max<float>(1.0f, max_y - min_y);

            auto write_blended_pixel = [&](u8 *p_dst, u32 sr, u32 sg, u32 sb, u32 sa) {
                if (sa == 0U) return;
                if (sa >= 254U) {
                    *reinterpret_cast<u32 *>(p_dst) = is_bgra
                        ? (0xFF000000U | (sr << 16) | (sg << 8) | sb)
                        : (0xFF000000U | (sb << 16) | (sg << 8) | sr);
                } else {
                    const u32 dp = *reinterpret_cast<const u32 *>(p_dst);
                    const u32 dr = is_bgra ? ((dp >> 16) & 0xFFU) : ( dp        & 0xFFU);
                    const u32 dg = (dp >> 8) & 0xFFU;
                    const u32 db = is_bgra ? ( dp        & 0xFFU) : ((dp >> 16) & 0xFFU);
                    const u32 ia = 255U - sa;
                    const u32 or_ = (sr * sa + dr * ia) >> 8;
                    const u32 og  = (sg * sa + dg * ia) >> 8;
                    const u32 ob  = (sb * sa + db * ia) >> 8;
                    *reinterpret_cast<u32 *>(p_dst) = is_bgra
                        ? (0xFF000000U | (or_ << 16) | (og << 8) | ob)
                        : (0xFF000000U | (ob  << 16) | (og << 8) | or_);
                }
            };

            auto mirror_uv = [](float t) -> float {
                if (t < 0.0f) t = -t;
                const int it = static_cast<int>(t);
                const float f = t - static_cast<float>(it);
                float r = (it & 1) ? (1.0f - f) : f;
                if (r < 0.0f) r = 0.0f;
                if (r > 0.9999f) r = 0.9999f;
                return r;
            };

            const u32 solid_px = is_bgra
                ? (0xFF000000U | (fill_r << 16) | (fill_g << 8) | fill_b)
                : (0xFF000000U | (fill_b << 16) | (fill_g << 8) | fill_r);

            /* Precompute Block-Linear X byte offset LUT for [x0..x1) once per draw call */
            u32 bl_x_off[1280];
            const bool use_bl_lut = (!is_pitch && x1 <= 1280U);
            if (use_bl_lut) {
                const u32 blk_stride = bh_gobs * 512U;
                for (u32 x = x0; x < x1; ++x) {
                    const u32 bx = x << 2;
                    const u32 xb = bx & 63U;
                    bl_x_off[x] = (bx >> 6) * blk_stride + (((xb & 32U) << 3) | ((xb & 16U) << 1) | (xb & 15U));
                }
            }

            if (!tic.valid && !is_circle_btn) {
                if (fill_a == 0U) return;
                const u64 sld_t0 = static_cast<u64>(os::GetSystemTick().GetInt64Value());
                const bool opaque = (fill_a >= 254U);
                for (u32 y = y0; y < y1; ++y) {
                    if (is_pitch) {
                        const size_t row_off = static_cast<size_t>(y) * rt.width;
                        if (row_off + static_cast<size_t>(x1) * 4U > rt_avail) break;
                        u32 *row_p = reinterpret_cast<u32 *>(dst + row_off);
                        if (opaque) {
                            for (u32 x = x0; x < x1; ++x) row_p[x] = solid_px;
                        } else {
                            for (u32 x = x0; x < x1; ++x) write_blended_pixel(reinterpret_cast<u8 *>(row_p + x), fill_r, fill_g, fill_b, fill_a);
                        }
                    } else {
                        const u32 gob_y_total = y >> 3;
                        const u32 block_y     = gob_y_total / bh_gobs;
                        const u32 local_gob_y = gob_y_total % bh_gobs;
                        const u32 line_in_gob = y & 7U;
                        const size_t row_base = static_cast<size_t>(block_y * w_gobs) * bh_gobs * 512U
                                              + static_cast<size_t>(local_gob_y) * 512U
                                              + (((line_in_gob & 6U) << 5) | ((line_in_gob & 1U) << 4));
                        if (use_bl_lut) {
                            if (opaque) {
                                for (u32 x = x0; x < x1; ++x) {
                                    const size_t off = row_base + bl_x_off[x];
                                    if (off + 4U <= rt_avail) *reinterpret_cast<u32 *>(dst + off) = solid_px;
                                }
                            } else {
                                for (u32 x = x0; x < x1; ++x) {
                                    const size_t off = row_base + bl_x_off[x];
                                    if (off + 4U <= rt_avail) write_blended_pixel(dst + off, fill_r, fill_g, fill_b, fill_a);
                                }
                            }
                        } else {
                            for (u32 x = x0; x < x1; ++x) {
                                const u32 bx = x << 2;
                                const u32 xb = bx & 63U;
                                const size_t off = row_base + static_cast<size_t>(bx >> 6) * bh_gobs * 512U
                                                 + (((xb & 32U) << 3) | ((xb & 16U) << 1) | (xb & 15U));
                                if (off + 4U <= rt_avail) {
                                    if (opaque) *reinterpret_cast<u32 *>(dst + off) = solid_px;
                                    else write_blended_pixel(dst + off, fill_r, fill_g, fill_b, fill_a);
                                }
                            }
                        }
                    }
                }
                g_prof_sld_t += static_cast<u64>(os::GetSystemTick().GetInt64Value()) - sld_t0;
                return;
            }

            /* Ultra-fast dedicated path for Switch nn::font R8_UNORM (0x1D / 0x32) glyph quads */
            if (tic.valid && (tic.fmt == 0x1DU || tic.fmt == 0x32U)) {
                if (fill_a == 0U) return;
                const u32 gw = x1 - x0;
                const u32 gh = y1 - y0;
                if (gw > 160U || gh > 160U) {
                    static u32 s_big_r8_logs = 0;
                    if (g_cnt_clr == 25U && s_big_r8_logs < 1U) {
                        ++s_big_r8_logs;
                        Log("[BIG_R8] str=%u cnt=%u icnt=%u\n", stride, count, g_mme_regs[0x035F]);
                        for (u32 s_i = 0; s_i < 4U; ++s_i) {
                            const u64 va = (static_cast<u64>(g_gpu.vtx_hi[s_i] & 0xFFU) << 32) | g_gpu.vtx_lo[s_i];
                            Log("[VB%u] ctrl=%08x va=%010lx\n", s_i, g_gpu.vtx_ctrl[s_i], static_cast<unsigned long>(va));
                            if (s_i > 0U && va != 0) {
                                size_t a = 0;
                                const u8 *p = ResolveGpuVa(va, std::addressof(a));
                                if (p && a >= 64) {
                                    const u32 *w = reinterpret_cast<const u32 *>(p);
                                    Log("[VB%u_D0] %08x %08x %08x %08x %08x %08x %08x %08x\n",
                                        s_i, w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7]);
                                    Log("[VB%u_D1] %08x %08x %08x %08x %08x %08x %08x %08x\n",
                                        s_i, w[8], w[9], w[10], w[11], w[12], w[13], w[14], w[15]);
                                }
                            }
                        }
                        Log("[ATTR] %08x %08x %08x %08x | %08x %08x %08x %08x\n",
                            g_gpu.vtx_attrib[0], g_gpu.vtx_attrib[1], g_gpu.vtx_attrib[2], g_gpu.vtx_attrib[3],
                            g_gpu.vtx_attrib[4], g_gpu.vtx_attrib[5], g_gpu.vtx_attrib[6], g_gpu.vtx_attrib[7]);
                    }
                    return;
                }
                const u64 r8_t0 = static_cast<u64>(os::GetSystemTick().GetInt64Value());
                g_prof_r8_n++;
                g_prof_r8_px += (x1 - x0) * (y1 - y0);
                const u32 tic_w = tic.width;
                const u32 tic_h = tic.height;
                const u32 tic_wg = tic.w_gobs;
                const u32 tic_bhl2 = tic.bh_l2;
                const u32 tic_bh_mask = tic.bh_gobs - 1U;
                const u32 tic_blk_stride = tic.bh_gobs * 512U;
                const u32 tic_pitch = tic.pitch;
                const bool tic_pitch_mode = tic.is_pitch;
                const u8 *tic_data = tic.data;
                const size_t tic_avail = tic.avail;
                const bool axis_aligned = (tm[1] == 0.0f && tm[4] == 0.0f && v00 == v10 && v01 == v11);
                for (u32 y = y0; y < y1; ++y) {
                    /* Flip V inside the glyph's [v00..v01] slice so nn::font glyphs render upright */
                    const float v_in = 1.0f - (static_cast<float>(y) - min_y) * inv_dy;
                    const float iv = 1.0f - v_in;
                    const float ul = iv * u00 + v_in * u01;
                    const float ur = iv * u10 + v_in * u11;
                    const float vl = iv * v00 + v_in * v01;
                    const float vr = iv * v10 + v_in * v11;
                    const float du_dx = (ur - ul) * inv_dx;
                    const float dv_dx = (vr - vl) * inv_dx;
                    float bu = ul + (static_cast<float>(x0) - min_x) * du_dx;
                    float bv = vl + (static_cast<float>(x0) - min_x) * dv_dx;
                    const u32 gob_y_total = y >> 3;
                    const size_t row_base = is_pitch
                        ? (static_cast<size_t>(y) * rt.width)
                        : (static_cast<size_t>((gob_y_total >> bh_log2) * w_gobs) * bh_gobs * 512U
                           + static_cast<size_t>(gob_y_total & (bh_gobs - 1U)) * 512U
                           + (((y & 6U) << 5) | ((y & 1U) << 4)));
                    if (axis_aligned) {
                        float tv = tm[5] * (1.0f - bv) + tm[7];
                        if (!(tv >= 0.0f && tv < 1.0f)) tv = mirror_uv(tv);
                        u32 ty = static_cast<u32>(tv * tic_h);
                        if (ty >= tic_h) ty = tic_h - 1U;
                        const u32 t_gy = ty >> 3;
                        const size_t t_row_base = tic_pitch_mode
                            ? (static_cast<size_t>(ty) * tic_pitch)
                            : ((static_cast<size_t>((t_gy >> tic_bhl2) * tic_wg) << tic_bhl2) * 512U
                               + static_cast<size_t>(t_gy & tic_bh_mask) * 512U
                               + (((ty & 6U) << 5) | ((ty & 1U) << 4)));
                        float tu = tm[0] * bu + tm[3];
                        const float dtu = tm[0] * du_dx;
                        for (u32 x = x0; x < x1; ++x, tu += dtu) {
                            float cl_u = (tu >= 0.0f && tu < 1.0f) ? tu : mirror_uv(tu);
                            u32 tx = static_cast<u32>(cl_u * tic_w);
                            if (tx >= tic_w) tx = tic_w - 1U;
                            const size_t toff = tic_pitch_mode
                                ? (t_row_base + tx)
                                : (t_row_base + static_cast<size_t>(tx >> 6) * tic_blk_stride
                                   + (((tx & 32U) << 3) | ((tx & 16U) << 1) | (tx & 15U)));
                            if (toff >= tic_avail) continue;
                            const u32 cov = tic_data[toff];
                            if (cov == 0U) continue;
                            const size_t off = is_pitch
                                ? (row_base + x * 4U)
                                : (use_bl_lut ? (row_base + bl_x_off[x])
                                              : (row_base + static_cast<size_t>((x << 2) >> 6) * bh_gobs * 512U
                                                 + ((((x << 2) & 32U) << 3) | (((x << 2) & 16U) << 1) | ((x << 2) & 15U))));
                            if (off + 4U <= rt_avail) {
                                write_blended_pixel(dst + off, fill_r, fill_g, fill_b, (cov * fill_a) >> 8);
                            }
                        }
                    } else {
                        for (u32 x = x0; x < x1; ++x, bu += du_dx, bv += dv_dx) {
                            const float bv_gl = 1.0f - bv;
                            float tu = tm[0] * bu + tm[1] * bv_gl + tm[3];
                            float tv = tm[4] * bu + tm[5] * bv_gl + tm[7];
                            if (!(tu >= 0.0f && tu < 1.0f)) tu = mirror_uv(tu);
                            if (!(tv >= 0.0f && tv < 1.0f)) tv = mirror_uv(tv);
                            u32 tx = static_cast<u32>(tu * tic_w);
                            u32 ty = static_cast<u32>(tv * tic_h);
                            if (tx >= tic_w) tx = tic_w - 1U;
                            if (ty >= tic_h) ty = tic_h - 1U;
                            const size_t toff = tic_pitch_mode
                                ? (static_cast<size_t>(ty) * tic_pitch + tx)
                                : ComputeBlockLinearOffsetFast(tx, ty, tic_wg, tic_bhl2);
                            if (toff >= tic_avail) continue;
                            const u32 cov = tic_data[toff];
                            if (cov == 0U) continue;
                            const size_t off = is_pitch
                                ? (row_base + x * 4U)
                                : (use_bl_lut ? (row_base + bl_x_off[x])
                                              : (row_base + static_cast<size_t>((x << 2) >> 6) * bh_gobs * 512U
                                                 + ((((x << 2) & 32U) << 3) | (((x << 2) & 16U) << 1) | ((x << 2) & 15U))));
                            if (off + 4U <= rt_avail) {
                                write_blended_pixel(dst + off, fill_r, fill_g, fill_b, (cov * fill_a) >> 8);
                            }
                        }
                    }
                }
                g_prof_r8_t += static_cast<u64>(os::GetSystemTick().GetInt64Value()) - r8_t0;
                return;
            }

            if (fill_a == 0U) return;
            const u64 tex_t0 = static_cast<u64>(os::GetSystemTick().GetInt64Value());
            g_prof_tex_px += (x1 - x0) * (y1 - y0);

            /* 2x2 fast path for large non-text textured quads (>128x128) — 4x faster on CPU while keeping icons & text 1x1 sharp */
            const u32 quad_area = (x1 - x0) * (y1 - y0);
            if (tic.valid && !is_pitch && use_bl_lut && quad_area > 16384U) {
                for (u32 y = y0; y < y1; y += 2U) {
                    const float v_in = (static_cast<float>(y) - min_y) * inv_dy;
                    const float iv = 1.0f - v_in;
                    const float ul = iv * u00 + v_in * u01;
                    const float ur = iv * u10 + v_in * u11;
                    const float vl = iv * v00 + v_in * v01;
                    const float vr = iv * v10 + v_in * v11;
                    const float du_dx2 = (ur - ul) * inv_dx * 2.0f;
                    const float dv_dx2 = (vr - vl) * inv_dx * 2.0f;
                    float bu = ul + (static_cast<float>(x0) - min_x) * (du_dx2 * 0.5f);
                    float bv = vl + (static_cast<float>(x0) - min_x) * (dv_dx2 * 0.5f);

                    const u32 gy0 = y >> 3;
                    const size_t rb0 = static_cast<size_t>((gy0 >> bh_log2) * w_gobs) * bh_gobs * 512U
                                     + static_cast<size_t>(gy0 & (bh_gobs - 1U)) * 512U
                                     + (((y & 6U) << 5) | ((y & 1U) << 4));
                    const bool has_y1 = (y + 1U < y1);
                    const u32 y_next = y + 1U;
                    const u32 gy1 = y_next >> 3;
                    const size_t rb1 = has_y1
                        ? (static_cast<size_t>((gy1 >> bh_log2) * w_gobs) * bh_gobs * 512U
                           + static_cast<size_t>(gy1 & (bh_gobs - 1U)) * 512U
                           + (((y_next & 6U) << 5) | ((y_next & 1U) << 4)))
                        : 0;

                    for (u32 x = x0; x < x1; x += 2U, bu += du_dx2, bv += dv_dx2) {
                        const float bv_gl = 1.0f - bv;
                        float tu = tm[0] * bu + tm[1] * bv_gl + tm[3];
                        float tv = tm[4] * bu + tm[5] * bv_gl + tm[7];
                        if (!(tu >= 0.0f && tu < 1.0f)) tu = mirror_uv(tu);
                        if (!(tv >= 0.0f && tv < 1.0f)) tv = mirror_uv(tv);
                        u8 tr = 255, tg = 255, tb = 255, ta = 255;
                        if (!SampleTicTexel(tic, static_cast<u32>(tu * tic.width), static_cast<u32>(tv * tic.height), tr, tg, tb, ta)) continue;
                        const u32 sa = (static_cast<u32>(ta) * fill_a) >> 8;
                        if (sa == 0U) continue;
                        u32 sr, sg, sb;
                        if (two_color_tev) {
                            sr = (c0_r * (255U - tr) + c1_r * tr) >> 8;
                            sg = (c0_g * (255U - tg) + c1_g * tg) >> 8;
                            sb = (c0_b * (255U - tb) + c1_b * tb) >> 8;
                        } else {
                            sr = (tr * fill_r) >> 8;
                            sg = (tg * fill_g) >> 8;
                            sb = (tb * fill_b) >> 8;
                        }
                        const size_t o00 = rb0 + bl_x_off[x];
                        if (o00 + 4U <= rt_avail) write_blended_pixel(dst + o00, sr, sg, sb, sa);
                        if (x + 1U < x1) {
                            const size_t o10 = rb0 + bl_x_off[x + 1U];
                            if (o10 + 4U <= rt_avail) write_blended_pixel(dst + o10, sr, sg, sb, sa);
                        }
                        if (has_y1) {
                            const size_t o01 = rb1 + bl_x_off[x];
                            if (o01 + 4U <= rt_avail) write_blended_pixel(dst + o01, sr, sg, sb, sa);
                            if (x + 1U < x1) {
                                const size_t o11 = rb1 + bl_x_off[x + 1U];
                                if (o11 + 4U <= rt_avail) write_blended_pixel(dst + o11, sr, sg, sb, sa);
                            }
                        }
                    }
                }
                g_prof_tex_t += static_cast<u64>(os::GetSystemTick().GetInt64Value()) - tex_t0;
                return;
            }

            for (u32 y = y0; y < y1; ++y) {
                const float v_in = (static_cast<float>(y) - min_y) * inv_dy;
                const float iv = 1.0f - v_in;
                const float ul = iv * u00 + v_in * u01;
                const float ur = iv * u10 + v_in * u11;
                const float vl = iv * v00 + v_in * v01;
                const float vr = iv * v10 + v_in * v11;
                const float du_dx = (ur - ul) * inv_dx;
                const float dv_dx = (vr - vl) * inv_dx;
                float bu = ul + (static_cast<float>(x0) - min_x) * du_dx;
                float bv = vl + (static_cast<float>(x0) - min_x) * dv_dx;
                if (is_pitch) {
                    const size_t row_off = static_cast<size_t>(y) * rt.width;
                    for (u32 x = x0; x < x1; ++x, bu += du_dx, bv += dv_dx) {
                        const size_t off = row_off + x * 4U;
                        if (off + 4U > rt_avail) continue;
                        if (tic.valid) {
                            const float bv_gl = 1.0f - bv;
                            const float tu = mirror_uv(tm[0] * bu + tm[1] * bv_gl + tm[3]);
                            const float tv = mirror_uv(tm[4] * bu + tm[5] * bv_gl + tm[7]);
                            u8 tr = 255, tg = 255, tb = 255, ta = 255;
                            if (SampleTicTexel(tic, static_cast<u32>(tu * tic.width), static_cast<u32>(tv * tic.height), tr, tg, tb, ta)) {
                                if (two_color_tev) {
                                    const u32 mr = (c0_r * (255U - tr) + c1_r * tr) >> 8;
                                    const u32 mg = (c0_g * (255U - tg) + c1_g * tg) >> 8;
                                    const u32 mb = (c0_b * (255U - tb) + c1_b * tb) >> 8;
                                    write_blended_pixel(dst + off, mr, mg, mb, (ta * fill_a) >> 8);
                                } else {
                                    write_blended_pixel(dst + off, (tr * fill_r) >> 8, (tg * fill_g) >> 8, (tb * fill_b) >> 8, (ta * fill_a) >> 8);
                                }
                                continue;
                            }
                        }
                        if (is_circle_btn) {
                            const float dx = (static_cast<float>(x) - min_x) * inv_dx - 0.5f;
                            const float dy = v_in - 0.5f;
                            const float d2 = dx * dx + dy * dy;
                            if (d2 > 0.25f) continue;
                            u32 ca = fill_a;
                            if (d2 > 0.22f) ca = static_cast<u32>((0.25f - d2) / 0.03f * static_cast<float>(fill_a));
                            write_blended_pixel(dst + off, fill_r, fill_g, fill_b, ca);
                            continue;
                        }
                        write_blended_pixel(dst + off, fill_r, fill_g, fill_b, fill_a);
                    }
                } else {
                    const u32 gob_y_total = y >> 3;
                    const u32 block_y     = gob_y_total / bh_gobs;
                    const u32 local_gob_y = gob_y_total % bh_gobs;
                    const u32 line_in_gob = y & 7U;
                    const size_t row_base = static_cast<size_t>(block_y * w_gobs) * bh_gobs * 512U
                                          + static_cast<size_t>(local_gob_y) * 512U
                                          + (((line_in_gob & 6U) << 5) | ((line_in_gob & 1U) << 4));
                    for (u32 x = x0; x < x1; ++x, bu += du_dx, bv += dv_dx) {
                        const size_t off = use_bl_lut
                            ? (row_base + bl_x_off[x])
                            : (row_base + static_cast<size_t>((x << 2) >> 6) * bh_gobs * 512U
                               + ((((x << 2) & 32U) << 3) | (((x << 2) & 16U) << 1) | ((x << 2) & 15U)));
                        if (off + 4U > rt_avail) continue;
                        if (tic.valid) {
                            const float bv_gl = 1.0f - bv;
                            const float tu = mirror_uv(tm[0] * bu + tm[1] * bv_gl + tm[3]);
                            const float tv = mirror_uv(tm[4] * bu + tm[5] * bv_gl + tm[7]);
                            u8 tr = 255, tg = 255, tb = 255, ta = 255;
                            if (SampleTicTexel(tic, static_cast<u32>(tu * tic.width), static_cast<u32>(tv * tic.height), tr, tg, tb, ta)) {
                                if (two_color_tev) {
                                    const u32 mr = (c0_r * (255U - tr) + c1_r * tr) >> 8;
                                    const u32 mg = (c0_g * (255U - tg) + c1_g * tg) >> 8;
                                    const u32 mb = (c0_b * (255U - tb) + c1_b * tb) >> 8;
                                    write_blended_pixel(dst + off, mr, mg, mb, (ta * fill_a) >> 8);
                                } else {
                                    write_blended_pixel(dst + off, (tr * fill_r) >> 8, (tg * fill_g) >> 8, (tb * fill_b) >> 8, (ta * fill_a) >> 8);
                                }
                                continue;
                            }
                        }
                        if (is_circle_btn) {
                            const float dx = (static_cast<float>(x) - min_x) * inv_dx - 0.5f;
                            const float dy = v_in - 0.5f;
                            const float d2 = dx * dx + dy * dy;
                            if (d2 > 0.25f) continue;
                            u32 ca = fill_a;
                            if (d2 > 0.22f) ca = static_cast<u32>((0.25f - d2) / 0.03f * static_cast<float>(fill_a));
                            write_blended_pixel(dst + off, fill_r, fill_g, fill_b, ca);
                            continue;
                        }
                        write_blended_pixel(dst + off, fill_r, fill_g, fill_b, fill_a);
                    }
                }
            }
            g_prof_tex_t += static_cast<u64>(os::GetSystemTick().GetInt64Value()) - tex_t0;
        }

        void DispatchMaxwellMethod(u32 subch, u32 method, u32 val) {
            subch &= 7U;

            if (!g_in_mme) {
                if (method >= 0x0E00U) {
                    if ((method & 1U) == 1U && g_mme_pending) {
                        if (g_mme_param_count < 256U) {
                            g_mme_params[g_mme_param_count++] = val;
                        }
                        return;
                    } else {
                        FlushPendingMme();
                        g_cnt_mme_call++;
                        g_mme_pending    = true;
                        g_mme_pend_subch = subch;
                        g_mme_pend_idx   = (method - 0x0E00U) >> 1;
                        g_mme_params[0]  = val;
                        g_mme_param_count = 1U;
                        return;
                    }
                } else {
                    FlushPendingMme();
                }
            }

            /* Universal Host / Channel Methods (0x0000..0x003F) */
            if (method == 0x0000) {
                g_gpu.subch_class[subch] = static_cast<u16>(val & 0xFFFFU);
                return;
            }
            if (method == 0x0004) { g_gpu.host_sem_hi = val; return; }
            if (method == 0x0005) { g_gpu.host_sem_lo = val; return; }
            if (method == 0x0006) { g_gpu.host_sem_payload = val; return; }
            if (method == 0x0007) {
                const u32 op = val & 0x7U;
                /* op == 1 (Release) or bit 1 == 0 */
                if (op == 1 || (val & 0x2U) == 0) {
                    const bool ts = ((val & (1U << 24)) != 0) || ((val & (1U << 20)) != 0);
                    WriteGpuSemaphore(g_gpu.host_sem_hi, g_gpu.host_sem_lo, g_gpu.host_sem_payload, ts);
                }
                return;
            }
            if (method == 0x001C) { g_gpu.host_syncpt_payload = val; return; }
            if (method == 0x001D) {
                /* Inline pushbuffer syncpoint increment */
                const u32 sp_id = (val >> 8) & 0xFFFU;
                if ((val & 0x1U) != 0 && sp_id < 64) {
                    g_syncpts[sp_id]++;
                }
                return;
            }
            if (method == 0x00B2) {
                const u32 sp_id = val & 0xFFU;
                if ((val & 0x10000U) != 0 && sp_id < 64) {
                    g_syncpts[sp_id]++;
                }
                return;
            }
            if (method == 0x0045) { g_mme_code_ptr = val & 0x7FFU; return; }
            if (method == 0x0046) {
                g_cnt_mme_load++;
                if (g_mme_code_ptr < 2048U) g_mme_code[g_mme_code_ptr++] = val;
                return;
            }
            if (method == 0x0047) { g_mme_start_ptr = val & 0x7FU; return; }
            if (method == 0x0048) {
                g_cnt_mme_load++;
                if (g_mme_start_ptr < 128U) g_mme_start[g_mme_start_ptr++] = val;
                return;
            }

            /* Determine active engine class on subchannel (defaults match NVN standard binding) */
            u16 cls = g_gpu.subch_class[subch];
            if (cls == 0) {
                static constexpr u16 DefaultClasses[8] = { 0xB197, 0xB1C0, 0xA140, 0x902D, 0xB0B5, 0xB197, 0xB197, 0xB197 };
                cls = DefaultClasses[subch];
            }

            /* 1. Kepler Inline-to-Memory (0xA140) */
            if (cls == 0xA140) {
                switch (method) {
                    case 0x0060: g_gpu.i2m_line_len   = val; break;
                    case 0x0061: g_gpu.i2m_line_count = val; break;
                    case 0x0062: g_gpu.i2m_dst_hi     = val; break;
                    case 0x0063: g_gpu.i2m_dst_lo     = val; break;
                    case 0x0064: g_gpu.i2m_pitch      = val; break;
                    case 0x0065: g_gpu.i2m_linear     = val; break;
                    case 0x006C: g_gpu.i2m_written    = 0;   break;
                    case 0x006D: {
                        const u64 base_va = (static_cast<u64>(g_gpu.i2m_dst_hi & 0xFFU) << 32) | g_gpu.i2m_dst_lo;
                        const u32 ll = g_gpu.i2m_line_len ? g_gpu.i2m_line_len : 4U;
                        const u32 row = g_gpu.i2m_written / ll;
                        const u32 col = g_gpu.i2m_written % ll;
                        const u64 write_va = base_va + (g_gpu.i2m_pitch ? (static_cast<u64>(row) * g_gpu.i2m_pitch + col) : g_gpu.i2m_written);
                        size_t avail = 0;
                        u8 *dst = ResolveGpuVa(write_va, std::addressof(avail));
                        if (dst && avail > 0) {
                            const size_t n = std::min<size_t>(4U, std::min<size_t>(avail, ll - col));
                            std::memcpy(dst, std::addressof(val), n);
                        }
                        g_gpu.i2m_written += 4U;
                        break;
                    }
                    default: break;
                }
                return;
            }

            /* 2. Maxwell DMA Copy (0xB0B5) */
            if (cls == 0xB0B5) {
                switch (method) {
                    case 0x0070: g_gpu.dma_dst_blk     = val; break;
                    case 0x0071: g_gpu.dma_dst_w       = val; break;
                    case 0x0072: g_gpu.dma_dst_h       = val; break;
                    case 0x0075: g_gpu.dma_dst_origin  = val; break;
                    case 0x0076: g_gpu.dma_src_blk     = val; break;
                    case 0x0077: g_gpu.dma_src_w       = val; break;
                    case 0x0078: g_gpu.dma_src_h       = val; break;
                    case 0x007B: g_gpu.dma_src_origin  = val; break;
                    case 0x0080: g_gpu.dma_src_hi      = val; break;
                    case 0x0081: g_gpu.dma_src_lo      = val; break;
                    case 0x0082: g_gpu.dma_dst_hi      = val; break;
                    case 0x0083: g_gpu.dma_dst_lo      = val; break;
                    case 0x0084: g_gpu.dma_src_pitch   = val; break;
                    case 0x0085: g_gpu.dma_dst_pitch   = val; break;
                    case 0x0086: g_gpu.dma_line_len    = val; break;
                    case 0x0087: g_gpu.dma_line_count  = val; break;
                    case 0x0090: g_gpu.dma_sem_hi      = val; break;
                    case 0x0091: g_gpu.dma_sem_lo      = val; break;
                    case 0x0092: g_gpu.dma_sem_payload = val; break;
                    case 0x00C0: ExecuteDmaLaunch(val);       break;
                    default: break;
                }
                return;
            }

            /* 3. Fermi 2D (0x902D) */
            if (cls == 0x902D) {
                switch (method) {
                    case 0x0080: g_gpu.twod_dst_fmt    = val; break;
                    case 0x0081: g_gpu.twod_dst_linear = val; break;
                    case 0x0082: g_gpu.twod_dst_blk    = val; break;
                    case 0x0085: g_gpu.twod_dst_pitch  = val; break;
                    case 0x0086: g_gpu.twod_dst_w      = val; break;
                    case 0x0087: g_gpu.twod_dst_h      = val; break;
                    case 0x0088: g_gpu.twod_dst_hi     = val; break;
                    case 0x0089: g_gpu.twod_dst_lo     = val; break;
                    case 0x008C: g_gpu.twod_src_fmt    = val; break;
                    case 0x008D: g_gpu.twod_src_linear = val; break;
                    case 0x008E: g_gpu.twod_src_blk    = val; break;
                    case 0x0091: g_gpu.twod_src_pitch  = val; break;
                    case 0x0092: g_gpu.twod_src_w      = val; break;
                    case 0x0093: g_gpu.twod_src_h      = val; break;
                    case 0x0094: g_gpu.twod_src_hi     = val; break;
                    case 0x0095: g_gpu.twod_src_lo     = val; break;
                    case 0x0167: g_gpu.twod_prim_color = val; break;
                    case 0x0180:
                        if (!g_gpu.twod_has_pt0) g_gpu.twod_pt0_x = val;
                        else g_gpu.twod_pt1_x = val;
                        break;
                    case 0x0181:
                        if (!g_gpu.twod_has_pt0) {
                            g_gpu.twod_pt0_y = val;
                            g_gpu.twod_has_pt0 = true;
                        } else {
                            Execute2DSolidRect(std::min(g_gpu.twod_pt0_x, g_gpu.twod_pt1_x),
                                               std::min(g_gpu.twod_pt0_y, val),
                                               std::max(g_gpu.twod_pt0_x, g_gpu.twod_pt1_x),
                                               std::max(g_gpu.twod_pt0_y, val));
                            g_gpu.twod_has_pt0 = false;
                        }
                        break;
                    case 0x0182: {
                        const u32 px = val & 0xFFFFU;
                        const u32 py = (val >> 16) & 0xFFFFU;
                        if (!g_gpu.twod_has_pt0) {
                            g_gpu.twod_pt0_x = px;
                            g_gpu.twod_pt0_y = py;
                            g_gpu.twod_has_pt0 = true;
                        } else {
                            Execute2DSolidRect(std::min(g_gpu.twod_pt0_x, px), std::min(g_gpu.twod_pt0_y, py),
                                               std::max(g_gpu.twod_pt0_x, px), std::max(g_gpu.twod_pt0_y, py));
                            g_gpu.twod_has_pt0 = false;
                        }
                        break;
                    }
                    case 0x022C: g_gpu.twod_blit_dx = val; break;
                    case 0x022D: g_gpu.twod_blit_dy = val; break;
                    case 0x022E: g_gpu.twod_blit_dw = val; break;
                    case 0x022F: g_gpu.twod_blit_dh = val; break;
                    case 0x0235: g_gpu.twod_pt0_x   = val; break;
                    case 0x0237: Execute2DBlit(g_gpu.twod_pt0_x, val); break;
                    default: break;
                }
                return;
            }

            /* 4. Maxwell 3D (0xB197) & Compute (0xB1C0) */
            if (method < 4096U) {
                g_mme_regs[method] = val;
            }
            if (method >= 0x0200 && method < 0x0280) {
                const u32 rt_idx = (method - 0x0200) >> 4;
                const u32 field  = (method - 0x0200) & 0xFU;
                if (rt_idx < 8) {
                    switch (field) {
                        case 0: g_gpu.rt[rt_idx].addr_hi     = val; break;
                        case 1: g_gpu.rt[rt_idx].addr_lo     = val; break;
                        case 2: g_gpu.rt[rt_idx].width       = val; g_cnt_rt_set++; break;
                        case 3: g_gpu.rt[rt_idx].height      = val; break;
                        case 4: g_gpu.rt[rt_idx].format      = val; break;
                        case 5: g_gpu.rt[rt_idx].memory_mode = val; break;
                        default: break;
                    }
                }
                return;
            }

            if (method == 0x0280) { g_gpu.viewport_scale_x  = val; return; }
            if (method == 0x0281) { g_gpu.viewport_scale_y  = val; return; }
            if (method == 0x0283) { g_gpu.viewport_offset_x = val; return; }
            if (method == 0x0284) { g_gpu.viewport_offset_y = val; return; }

            if (method == 0x035D) { g_gpu.vtx_first = val; return; }
            if (method == 0x035E) { g_gpu.vtx_count = val; g_cnt_035e++; return; }

            if (method >= 0x0360 && method <= 0x0363) {
                g_gpu.clear_color[method - 0x0360] = val;
                return;
            }
            if (method == 0x0380) { g_gpu.scissor_enable = ((val & 1U) != 0); return; }
            if (method == 0x0381) { g_gpu.scissor_horiz  = val; return; }
            if (method == 0x0382) { g_gpu.scissor_vert   = val; return; }

            if (method == 0x0444) { g_gpu.vtx_base = val; return; }
            if (method == 0x0445 || method == 0x035F) { g_gpu.base_instance = val; return; }
            if (method >= 0x0458 && method < 0x0460) {
                g_gpu.vtx_attrib[method - 0x0458] = val;
                return;
            }

            if (method == 0x055D) { g_gpu.tic_pool_hi = val; return; }
            if (method == 0x055E) { g_gpu.tic_pool_lo = val; return; }
            if (method == 0x055F) { g_gpu.tic_max_idx = val; return; }

            if (method == 0x0584) { g_cnt_0584++; return; }
            if (method == 0x0586) {
                g_gpu.prim_topology = val & 0xFFFFU;
                if ((val & (1U << 26)) != 0U) {
                    g_gpu.instance_id++;
                } else if ((val & (1U << 27)) == 0U) {
                    g_gpu.instance_id = g_gpu.base_instance;
                }
                g_cnt_0586++;
                return;
            }
            if (method == 0x0585) {
                Execute3DDraw();
                g_gpu.vtx_count = 0;
                g_gpu.idx_count = 0;
                return;
            }

            /* Maxwell 3D Index Buffer (0x17C8..0x17E0 / 4 = 0x05F2..0x05F8) */
            if (method == 0x05F2) { g_gpu.idx_hi    = val; return; }
            if (method == 0x05F3) { g_gpu.idx_lo    = val; return; }
            if (method == 0x05F6) { g_gpu.idx_fmt   = val; return; }
            if (method == 0x05F7) { g_gpu.idx_first = val; return; }
            if (method == 0x05F8) { g_gpu.idx_count = val; g_cnt_05fd++; return; }

            if (method == 0x0674) {
                g_cnt_0674++;
                Execute3DClearBuffers(val);
                return;
            }

            if (method >= 0x0700 && method < 0x0710) {
                const u32 slot  = (method - 0x0700) >> 2;
                const u32 field = (method - 0x0700) & 3U;
                if (slot < 4) {
                    if (field == 0) g_gpu.vtx_ctrl[slot] = val;
                    else if (field == 1) g_gpu.vtx_hi[slot] = val;
                    else if (field == 2) g_gpu.vtx_lo[slot] = val;
                }
                return;
            }

            /* 3D / Compute Semaphore Release (0x06C0..0x06C3) */
            if (method == 0x06C0) { g_gpu.sem3d_hi = val; return; }
            if (method == 0x06C1) { g_gpu.sem3d_lo = val; return; }
            if (method == 0x06C2) { g_gpu.sem3d_payload = val; return; }
            if (method == 0x06C3) {
                const u32 op = val & 0x3U;
                if (op != 1U) {
                    const bool ts = ((val & (1U << 28)) == 0) || ((val & (1U << 20)) != 0) || (((val >> 12) & 0x1U) != 0);
                    WriteGpuSemaphore(g_gpu.sem3d_hi, g_gpu.sem3d_lo, g_gpu.sem3d_payload, ts);
                }
                return;
            }

            /* Constant Buffer Upload (0x08E0..0x08F3) */
            if (method == 0x08E0) { g_gpu.cb_size = val; return; }
            if (method == 0x08E1) { g_gpu.cb_hi   = val; return; }
            if (method == 0x08E2) { g_gpu.cb_lo   = val; return; }
            if (method == 0x08E3) { g_gpu.cb_pos  = val; return; }
            if (method >= 0x08E4 && method <= 0x08F3) {
                const u64 cb_va = ((static_cast<u64>(g_gpu.cb_hi & 0xFFU) << 32) | g_gpu.cb_lo) + g_gpu.cb_pos;
                size_t avail = 0;
                u8 *dst = ResolveGpuVa(cb_va, std::addressof(avail));
                if (dst && avail >= 4) {
                    *reinterpret_cast<u32 *>(dst) = val;
                }
                g_gpu.cb_pos += 4U;
                return;
            }

            /* Constant Buffer Bind: VS (0x0904) and FS (0x0924) */
            if (method == 0x0904) {
                const u32 slot = (val >> 4) & 0x1FU;
                if (slot < 16U) {
                    if ((val & 1U) != 0) {
                        g_gpu.vs_cb_va[slot] = (static_cast<u64>(g_gpu.cb_hi & 0xFFU) << 32) | g_gpu.cb_lo;
                        g_gpu.vs_cb_sz[slot] = g_gpu.cb_size;
                        g_gpu.vs_cb_mask |= (1U << slot);
                    } else {
                        g_gpu.vs_cb_mask &= ~(1U << slot);
                    }
                }
                return;
            }
            if (method == 0x0924) {
                const u32 slot = (val >> 4) & 0x1FU;
                if (slot < 16U) {
                    if ((val & 1U) != 0) {
                        g_gpu.fs_cb_va[slot] = (static_cast<u64>(g_gpu.cb_hi & 0xFFU) << 32) | g_gpu.cb_lo;
                        g_gpu.fs_cb_sz[slot] = g_gpu.cb_size;
                        g_gpu.fs_cb_mask |= (1U << slot);
                    } else {
                        g_gpu.fs_cb_mask &= ~(1U << slot);
                    }
                }
                return;
            }
        }

        void ProcessGpfifoEntries(const u64 *entries, u32 num_entries) {
            if (!entries || num_entries == 0) return;
            const u32 max_entries = std::min<u32>(num_entries, 4096U);

            for (u32 e = 0; e < max_entries; ++e) {
                const u64 gp = entries[e];
                const u64 pb_va = gp & 0x000000FFFFFFFFFCULL;
                const u32 words = static_cast<u32>((gp >> 42) & 0x1FFFFFU);
                if (pb_va == 0 || words == 0) continue;

                size_t avail_bytes = 0;
                const u8 *pb_ptr = ResolveGpuVa(pb_va, std::addressof(avail_bytes));
                if (g_gpfifo_counter == 4 && e == 4) {
                    Log("[GPU_PB] sub#%u e=%u gp=0x%016lx va=0x%010lx words=%u ptr=%d avail=0x%lx\n",
                        g_gpfifo_counter, e, static_cast<unsigned long>(gp),
                        static_cast<unsigned long>(pb_va), words, pb_ptr ? 1 : 0,
                        static_cast<unsigned long>(avail_bytes));
                }
                if (!pb_ptr || avail_bytes < 4) continue;

                const u32 max_words = std::min<u32>(words, static_cast<u32>(avail_bytes >> 2));
                const u32 *cmd = reinterpret_cast<const u32 *>(pb_ptr);

                u32 ip = 0;
                while (ip < max_words) {
                    const u32 hdr = cmd[ip++];
                    if (hdr == 0) continue;

                    const u32 sec_op = (hdr >> 29) & 0x7U;
                    const u32 count  = (hdr >> 16) & 0x1FFFU;
                    const u32 subch  = (hdr >> 13) & 0x7U;
                    const u32 method = hdr & 0x1FFFU;

                    if (sec_op == 4U) {
                        /* Immediate data method (0 extra words) */
                        DispatchMaxwellMethod(subch, method, count);
                    } else if (sec_op == 1U) {
                        /* Increasing method */
                        const u32 n = std::min<u32>(count, max_words - ip);
                        for (u32 i = 0; i < n; ++i) {
                            DispatchMaxwellMethod(subch, method + i, cmd[ip++]);
                        }
                    } else if (sec_op == 3U) {
                        /* Non-increasing method */
                        const u32 n = std::min<u32>(count, max_words - ip);
                        for (u32 i = 0; i < n; ++i) {
                            DispatchMaxwellMethod(subch, method, cmd[ip++]);
                        }
                    } else if (sec_op == 5U) {
                        /* One-increasing method */
                        const u32 n = std::min<u32>(count, max_words - ip);
                        for (u32 i = 0; i < n; ++i) {
                            DispatchMaxwellMethod(subch, (i == 0) ? method : (method + 1U), cmd[ip++]);
                        }
                    }
                }
            }

            FlushPendingMme();

            if (g_flip_counter <= 1 && ((g_cnt_drw > 0 && (g_gpfifo_counter % 6) == 0) || (g_gpfifo_counter % 60) == 0)) {
                const ColorTargetState &rt = g_gpu.rt[0];
                if (rt.width > 0 && rt.height > 0) {
                    const bool is_pitch = ((rt.memory_mode & 0x1000U) != 0);
                    const u32 width_px  = is_pitch ? (rt.width / 4U) : rt.width;
                    const u32 height_px = rt.height;
                    if (width_px >= 640 && height_px >= 360 && width_px <= 4096 && height_px <= 4096) {
                        const u64 rt_va = (static_cast<u64>(rt.addr_hi & 0xFFU) << 32) | static_cast<u64>(rt.addr_lo);
                        size_t avail = 0;
                        NvMapEntry *entry = nullptr;
                        const u8 *src = ResolveGpuVa(rt_va, std::addressof(avail), std::addressof(entry));
                        if (src && avail >= 16) {
                            u32 bh_log2 = (rt.memory_mode >> 4) & 0x7U;
                            if (bh_log2 == 0 && height_px >= 720) bh_log2 = 4;
                            const u32 fmt = rt.format & 0xFFU;
                            const bool is_bgra = (fmt == 0xCFU || fmt == 0xE6U);
                            const u64 bl_t0 = static_cast<u64>(os::GetSystemTick().GetInt64Value());
                            BlitSurfaceToViewport(src, avail, width_px, height_px,
                                is_pitch ? rt.width : (width_px * 4U),
                                is_pitch ? 1U : 2U,
                                entry ? entry->kind : (is_pitch ? 0 : 0xFE),
                                bh_log2,
                                is_bgra ? 0x0AU : 0x0CU);
                            g_prof_blit_t += static_cast<u64>(os::GetSystemTick().GetInt64Value()) - bl_t0;
                        }
                    }
                }
            }

            if (g_gpfifo_counter == 42 || g_gpfifo_counter == 300 || g_gpfifo_counter == 600 || g_gpfifo_counter == 900) {
                Log("[NV_STAT] 213=%u 21e=%u 21b=%u 21c=%u 20f=%u(%u,%u,%u,%u) 216=%u flip=%u\n",
                    g_cnt_0213, g_cnt_021e, g_cnt_021b, g_cnt_021c, g_cnt_020f,
                    g_pwr_hist[0], g_pwr_hist[1], g_pwr_hist[2], g_pwr_hist[3],
                    g_cnt_0216, g_flip_counter);
                Log("[NV_STAT2] sp=%u/%u rt=%u mmc=%u mme=%u clr=%u drw=%u sem=%u 586=%u 35e=%u 5fd=%u\n",
                    g_syncpts[1], g_syncpts[2],
                    g_cnt_rt_set, g_cnt_mme_call, g_cnt_mme_emit,
                    g_cnt_clr, g_cnt_drw, g_cnt_sem, g_cnt_0586, g_cnt_035e, g_cnt_05fd);
            }
            if (g_gpfifo_counter == 42 || (g_gpfifo_counter % 600) == 0) {
                char hud[48];
                util::SNPrintf(hud, sizeof(hud), "[STATUS_HUD] p=%u c=%u d=%u f=%u\n",
                    g_cnt_020f, g_cnt_clr, g_cnt_drw, g_flip_counter);
                (void)svc::OutputDebugString(hud, std::strlen(hud));
            }
        }

        void FillGpuCharacteristics(GpuCharacteristics *c) {
            std::memset(c, 0, sizeof(*c));
            c->arch                     = 0x120;
            c->impl                     = 0xB;
            c->rev                      = 0xA1;
            c->num_gpc                  = 1;
            c->L2_cache_size            = 0x40000;
            c->on_board_video_memory_size = 0;
            c->num_tpc_per_gpc          = 2;
            c->bus_type                 = 0x20;
            c->big_page_size            = 0x20000;
            c->compression_page_size    = 0x20000;
            c->pde_coverage_bit_count   = 0x1B;
            c->available_big_page_sizes = 0x30000;
            c->gpc_mask                 = 0x1;
            c->sm_arch_sm_version       = 0x503;
            c->sm_arch_spa_version      = 0x503;
            c->sm_arch_warp_count       = 0x80;
            c->gpu_va_bit_count         = 0x28;
            c->flags                    = 0x55;
            c->twod_class               = 0x902D;
            c->threed_class             = 0xB197;
            c->compute_class            = 0xB1C0;
            c->gpfifo_class             = 0xB06F;
            c->inline_to_memory_class   = 0xA140;
            c->dma_copy_class           = 0xB0B5;
            c->max_fbps_count           = 1;
            c->max_ltc_per_fbp          = 2;
            c->max_lts_per_ltc          = 1;
            c->max_gpc_count            = 1;
            c->rop_l2_en_mask_0         = 0x21D70;
            c->chipname                 = 0x6230326D67ULL; // "gm20b"
        }

    }

    void Initialize() {
        Log("[NVDRV] Initializing Tegra X1 -> SM8250 GPU & Display Translation Layer...\n");

        /* Map physical AMOLED Framebuffer (0x9C000000) into EL0 */
        uintptr_t virt_addr = dd::QueryIoMapping(FramebufferPhysAddr, FramebufferSize);
        if (virt_addr != 0) {
            g_framebuffer = reinterpret_cast<volatile u32 *>(virt_addr);
            Log("[NVDRV] SM8250 AMOLED Framebuffer mapped at EL0 VA=0x%016lX\n", virt_addr);
        } else {
            g_framebuffer = reinterpret_cast<volatile u32 *>(FramebufferPhysAddr);
        }

        /* Query nvservices 39-bit ASLR (AliasCode) & reserved sub-regions for zero-copy MapProcessMemory */
        u64 base = 0, sz = 0;
        if (R_SUCCEEDED(svc::GetInfo(std::addressof(base), svc::InfoType_HeapRegionAddress, svc::PseudoHandle::CurrentProcess, 0)) &&
            R_SUCCEEDED(svc::GetInfo(std::addressof(sz),   svc::InfoType_HeapRegionSize,    svc::PseudoHandle::CurrentProcess, 0))) {
            g_heap_base = static_cast<uintptr_t>(base);
            g_heap_size = static_cast<size_t>(sz);
        }
        if (R_SUCCEEDED(svc::GetInfo(std::addressof(base), svc::InfoType_AliasRegionAddress, svc::PseudoHandle::CurrentProcess, 0)) &&
            R_SUCCEEDED(svc::GetInfo(std::addressof(sz),   svc::InfoType_AliasRegionSize,    svc::PseudoHandle::CurrentProcess, 0))) {
            g_alias_base = static_cast<uintptr_t>(base);
            g_alias_size = static_cast<size_t>(sz);
        }
        if (R_SUCCEEDED(svc::GetInfo(std::addressof(base), svc::InfoType_StackRegionAddress, svc::PseudoHandle::CurrentProcess, 0)) &&
            R_SUCCEEDED(svc::GetInfo(std::addressof(sz),   svc::InfoType_StackRegionSize,    svc::PseudoHandle::CurrentProcess, 0))) {
            g_stack_base = static_cast<uintptr_t>(base);
            g_stack_size = static_cast<size_t>(sz);
        }
        if (R_SUCCEEDED(svc::GetInfo(std::addressof(base), svc::InfoType_AslrRegionAddress, svc::PseudoHandle::CurrentProcess, 0)) &&
            R_SUCCEEDED(svc::GetInfo(std::addressof(sz),   svc::InfoType_AslrRegionSize,    svc::PseudoHandle::CurrentProcess, 0))) {
            g_aslr_base          = static_cast<uintptr_t>(base);
            g_aslr_size          = static_cast<size_t>(sz);
            g_next_shared_map_va = g_aslr_base + 0x08000000ULL;
            Log("[NVDRV] ASLR zero-copy region: base=0x%016lX size=0x%016lX\n", g_aslr_base, g_aslr_size);
        }

        for (size_t i = 0; i < 64; ++i) {
            g_syncpts[i] = 1;
        }

        Log("[NVDRV] Translation Layer ready (Viewport: 1080x608 @ Y=%d..%d)\n", ViewportY, ViewportY + ViewportH - 1);
    }

    void InitializeClient(u32 session_id, u32 tmem_size, os::NativeHandle proc_h, os::NativeHandle tmem_h) {
        ClientState *cs = GetOrAllocClient(session_id);
        if (!cs) return;

        if (proc_h != os::InvalidNativeHandle) {
            cs->proc_h = proc_h;
        }
        cs->tmem_h    = tmem_h;
        cs->tmem_size = tmem_size;

        if (tmem_h != os::InvalidNativeHandle && tmem_size > 0) {
            if (cs->has_tmem_obj) {
                cs->tmem_obj.Unmap();
                cs->tmem_obj.Detach();
                cs->has_tmem_obj = false;
            }
            cs->tmem_obj.Attach(tmem_size, tmem_h, false);
            cs->has_tmem_obj = true;

            void *mapped_addr = nullptr;
            Result res = cs->tmem_obj.Map(std::addressof(mapped_addr), os::MemoryPermission_ReadWrite);
            if (R_FAILED(res)) {
                res = cs->tmem_obj.Map(std::addressof(mapped_addr), os::MemoryPermission_ReadOnly);
            }
            if (R_SUCCEEDED(res)) {
                cs->tmem_base = mapped_addr;
                Log("[NVDRV:s%u] Client proc_h=0x%x tmem=0x%016lX sz=0x%x\n",
                    session_id, proc_h, reinterpret_cast<uintptr_t>(mapped_addr), tmem_size);
            }
        }
    }

    void SetClientPid(u32 session_id, u64 pid, u64 aruid) {
        ClientState *cs = GetOrAllocClient(session_id);
        if (!cs) return;
        if (pid != 0) cs->pid = pid;
        if (aruid != 0) cs->aruid = aruid;
    }

    void MapSharedMem(u32 session_id, u32 fd, u32 nvmap_handle, os::NativeHandle tmem_h) {
        AMS_UNUSED(session_id, fd);
        NvMapEntry *entry = FindNvMapByHandle(nvmap_handle);
        if (!entry) return;

        int slot = -1;
        for (int i = 0; i < 64; ++i) {
            if (!g_nvmap_tmem_used[i] || g_nvmap_tmem_handles[i] == nvmap_handle) {
                slot = i;
                break;
            }
        }
        if (slot < 0) return;

        if (g_nvmap_tmem_used[slot]) {
            g_nvmap_tmem_objs[slot].Unmap();
            g_nvmap_tmem_objs[slot].Detach();
            g_nvmap_tmem_used[slot] = false;
        }

        const size_t map_size = (entry->size + 0xFFFU) & ~0xFFFULL;
        g_nvmap_tmem_objs[slot].Attach(map_size, tmem_h, false);
        g_nvmap_tmem_used[slot]    = true;
        g_nvmap_tmem_handles[slot] = nvmap_handle;

        void *mapped_addr = nullptr;
        Result res = g_nvmap_tmem_objs[slot].Map(std::addressof(mapped_addr), os::MemoryPermission_ReadWrite);
        if (R_FAILED(res)) {
            res = g_nvmap_tmem_objs[slot].Map(std::addressof(mapped_addr), os::MemoryPermission_ReadOnly);
        }
        if (R_SUCCEEDED(res)) {
            entry->mapped_ptr  = mapped_addr;
            entry->tmem_mapped = true;
            entry->tmem_handle = tmem_h;
        }
    }

    u32 Open(u32 session_id, const char *path, u32 *out_fd) {
        if (!path || !out_fd) return 4;

        int free_idx = -1;
        for (int i = 1; i < static_cast<int>(MaxFds); ++i) {
            if (!g_fds[i].in_use) {
                free_idx = i;
                break;
            }
        }
        if (free_idx < 0) return 6;

        DeviceType dev = DeviceType_None;
        if (std::strcmp(path, "/dev/nvmap") == 0) {
            dev = DeviceType_NvMap;
        } else if (std::strcmp(path, "/dev/nvhost-ctrl") == 0) {
            dev = DeviceType_NvHostCtrl;
        } else if (std::strcmp(path, "/dev/nvhost-ctrl-gpu") == 0) {
            dev = DeviceType_NvHostCtrlGpu;
        } else if (std::strcmp(path, "/dev/nvhost-as-gpu") == 0) {
            dev = DeviceType_NvHostAsGpu;
        } else if (std::strcmp(path, "/dev/nvhost-gpu") == 0 || std::strstr(path, "channel") != nullptr || std::strcmp(path, "/dev/nvhost-vic") == 0) {
            dev = DeviceType_NvHostGpu;
        } else if (std::strcmp(path, "/dev/nvdisp-ctrl") == 0) {
            dev = DeviceType_NvDispCtrl;
        } else if (std::strcmp(path, "/dev/nvdisp-disp0") == 0 || std::strcmp(path, "/dev/nvdisp-disp1") == 0) {
            dev = DeviceType_NvDisp0;
        } else if (std::strcmp(path, "/dev/nvsched-ctrl") == 0) {
            dev = DeviceType_NvSchedCtrl;
        } else {
            dev = DeviceType_NvHostCtrl;
        }

        g_fds[free_idx].in_use        = true;
        g_fds[free_idx].owner_session = session_id;
        g_fds[free_idx].type          = dev;
        g_fds[free_idx].bound_as_fd   = 0;
        g_fds[free_idx].nvmap_fd      = 0;
        std::memset(g_fds[free_idx].path, 0, sizeof(g_fds[free_idx].path));
        std::strncpy(g_fds[free_idx].path, path, sizeof(g_fds[free_idx].path) - 1);

        *out_fd = static_cast<u32>(free_idx);
        return 0;
    }

    u32 Close(u32 session_id, u32 fd) {
        AMS_UNUSED(session_id);
        if (fd == 0 || fd >= MaxFds || !g_fds[fd].in_use) {
            return 4;
        }
        g_fds[fd].in_use = false;
        return 0;
    }

    bool IsDispDevice(u32 fd) {
        if (fd == 0 || fd >= MaxFds || !g_fds[fd].in_use) return false;
        return g_fds[fd].type == DeviceType_NvDispCtrl || g_fds[fd].type == DeviceType_NvDisp0;
    }

    bool IsGpuDevice(u32 fd) {
        if (fd == 0 || fd >= MaxFds || !g_fds[fd].in_use) return false;
        return g_fds[fd].type == DeviceType_NvHostGpu ||
               g_fds[fd].type == DeviceType_NvHostCtrlGpu ||
               g_fds[fd].type == DeviceType_NvHostAsGpu;
    }

    void RecordQueryEvent(bool is_disp, u32 event_id) {
        if (is_disp) {
            if (event_id == 0U) g_cnt_qe0++;
            else if (event_id == 1U) g_cnt_qe1++;
            else if (event_id == 2U) g_cnt_qe2++;
            else g_cnt_qe_other++;
        } else {
            g_cnt_qe_other++;
        }
    }

    /* =========================================================================
     * 1. NVMAP (/dev/nvmap) — Binary-Exact Horizon OS 20.0.1 Handlers
     * ========================================================================= */
    static u32 HandleNvMapIoctl(u32 session_id, u32 request, const void *in_buf, size_t in_size, void *out_buf, size_t out_size) {
        const u32 low = request & 0xFFFFU;
        void *rw = out_buf ? out_buf : const_cast<void *>(in_buf);

        /* 0x0101: NVMAP_IOC_CREATE (0xC0080101) */
        if (low == 0x0101 && rw && (in_size >= 8 || out_size >= 8)) {
            struct CreateArgs { u32 size; u32 handle; };
            auto *ioc = reinterpret_cast<CreateArgs *>(rw);

            int slot = -1;
            for (int i = 0; i < static_cast<int>(MaxNvMaps); ++i) {
                if (!g_nvmaps[i].in_use) {
                    slot = i;
                    break;
                }
            }
            if (slot < 0) return 6;

            const u32 h = g_next_nvmap_handle++;
            NvMapEntry &e = g_nvmaps[slot];
            std::memset(std::addressof(e), 0, sizeof(e));
            e.in_use        = true;
            e.refcount      = 1;
            e.owner_session = session_id;
            e.handle        = h;
            e.id            = h;
            e.size          = ioc->size;
            e.align         = 0x1000;
            e.heapmask      = 0x40000000U;
            e.mapped_proc_h = os::InvalidNativeHandle;
            e.tmem_handle   = os::InvalidNativeHandle;

            ioc->handle = h;
            return 0;
        }

        /* 0x0103: NVMAP_IOC_FROM_ID (0xC0080103) */
        if (low == 0x0103 && rw && (in_size >= 8 || out_size >= 8)) {
            struct FromIdArgs { u32 id; u32 handle; };
            auto *ioc = reinterpret_cast<FromIdArgs *>(rw);
            NvMapEntry *e = FindNvMapByHandle(ioc->id);
            if (e) {
                e->refcount++;
                ioc->handle = e->handle;
            } else {
                ioc->handle = ioc->id;
            }
            return 0;
        }

        /* 0x0104: NVMAP_IOC_ALLOC (0xC0200104 in 20.0.1) */
        if (low == 0x0104 && rw && (in_size >= 0x18 || out_size >= 0x18)) {
            struct AllocArgs {
                u32 handle;
                u32 heapmask;
                u32 flags;
                u32 align;
                u8  kind;
                u8  pad[7];
                u64 addr;
            };
            static_assert(sizeof(AllocArgs) == 0x20);
            auto *alloc = reinterpret_cast<AllocArgs *>(rw);

            NvMapEntry *e = FindNvMapByHandle(alloc->handle);
            if (!e) return 4;

            e->heapmask = alloc->heapmask ? alloc->heapmask : 0x40000000U;
            e->flags    = alloc->flags;
            e->align    = alloc->align ? alloc->align : 0x1000U;
            e->kind     = alloc->kind;

            if (alloc->addr != 0) {
                e->client_cpu_addr = alloc->addr;
                MapClientBufferIntoSelf(session_id, e);
            } else if (!e->mapped_ptr) {
                void *heap_mem = std::malloc(std::max<u32>(e->size, 0x1000U));
                if (heap_mem) {
                    std::memset(heap_mem, 0, e->size);
                    e->mapped_ptr = heap_mem;
                    e->heap_owned = true;
                }
            }
            return 0;
        }

        /* 0x0105: NVMAP_IOC_FREE (0xC0180105 in 20.0.1 or 0xC0040105) */
        if (low == 0x0105 && (in_buf || out_buf)) {
            const u32 h = in_buf ? *reinterpret_cast<const u32 *>(in_buf) : *reinterpret_cast<const u32 *>(out_buf);
            NvMapEntry *e = FindNvMapByHandle(h);
            if (e) {
                if (out_buf && out_size >= 0x18) {
                    struct FreeArgs {
                        u32 handle;
                        u32 pad;
                        u64 ref_addr;
                        u32 size;
                        u32 flags;
                    };
                    static_assert(sizeof(FreeArgs) == 0x18);
                    auto *fa = reinterpret_cast<FreeArgs *>(out_buf);
                    fa->handle   = h;
                    fa->pad      = 0;
                    fa->ref_addr = e->client_cpu_addr;
                    fa->size     = e->size;
                    fa->flags    = (e->refcount > 1) ? 1U : 0U; // bit 0 = NotFreedYet
                }
                if (e->refcount > 1) {
                    e->refcount--;
                } else {
                    if (e->proc_mapped && e->mapped_base != 0) {
                        (void)svc::UnmapProcessMemory(e->mapped_base, e->mapped_proc_h, e->aligned_client_addr, e->mapped_size);
                    }
                    if (e->heap_owned && e->mapped_ptr) {
                        std::free(e->mapped_ptr);
                    }
                    e->in_use     = false;
                    e->mapped_ptr = nullptr;
                }
            }
            return 0;
        }

        /* 0x0109: NVMAP_IOC_PARAM (0xC00C0109 in 20.0.1!) */
        if (low == 0x0109 && rw && (in_size >= 12 || out_size >= 12)) {
            struct ParamArgs { u32 handle; u32 param; u32 result; };
            auto *ioc = reinterpret_cast<ParamArgs *>(rw);
            NvMapEntry *e = FindNvMapByHandle(ioc->handle);
            if (!e) return 4;
            switch (ioc->param) {
                case 1: ioc->result = e->size; break;                           // Size
                case 2: ioc->result = e->align ? e->align : 0x1000U; break;     // Align
                case 3: ioc->result = 0; break;                                 // Base
                case 4: ioc->result = e->heapmask ? e->heapmask : 0x40000000U; break; // Heap
                case 5: ioc->result = e->kind; break;                           // Kind
                case 6: ioc->result = 0; break;                                 // Compr
                default: ioc->result = 0; break;
            }
            return 0;
        }

        /* 0x010E: NVMAP_IOC_GET_ID (0xC008010E) */
        if (low == 0x010E && rw && (in_size >= 8 || out_size >= 8)) {
            struct GetIdArgs { u32 id; u32 handle; };
            auto *ioc = reinterpret_cast<GetIdArgs *>(rw);
            NvMapEntry *e = FindNvMapByHandle(ioc->handle);
            ioc->id = e ? e->id : ioc->handle;
            return 0;
        }

        return 0;
    }

    /* =========================================================================
     * 2. NVGPU_GPU (/dev/nvhost-ctrl-gpu) — Binary-Exact 20.0.1 + Ioctl3 out2
     * ========================================================================= */
    static u32 HandleNvHostCtrlGpuIoctl(u32 request, const void *in_buf, size_t in_size, void *out1, size_t out1_size, void *out2, size_t out2_size) {
        AMS_UNUSED(in_buf, in_size);
        const u32 low = request & 0xFFFFU;

        /* 0x4701: ZCULL_GET_CTX_SIZE (0x80044701) */
        if (low == 0x4701 && out1 && out1_size >= 4) {
            *reinterpret_cast<u32 *>(out1) = 0x1000U;
            return 0;
        }

        /* 0x4702: ZCULL_GET_INFO (0x80284702) */
        if (low == 0x4702 && out1 && out1_size >= sizeof(ZcullInfo)) {
            auto *z = reinterpret_cast<ZcullInfo *>(out1);
            z->width_align_pixels            = 32;
            z->height_align_pixels           = 32;
            z->pixel_squares_by_aliquots     = 1024;
            z->aliquot_total                 = 2048;
            z->region_byte_multiplier        = 32;
            z->region_header_size            = 32;
            z->subregion_header_size         = 192;
            z->subregion_width_align_pixels  = 32;
            z->subregion_height_align_pixels = 64;
            z->subregion_count               = 16;
            return 0;
        }

        /* 0x4705: GET_CHARACTERISTICS (0xC0B04705 via Ioctl3 or 0x80A04705) */
        if (low == 0x4705) {
            GpuCharacteristics gc;
            FillGpuCharacteristics(std::addressof(gc));

            if (out1 && out1_size >= 0xB0) {
                /* 0x10-byte header { u64 buf_size; u64 buf_addr; } + 0xA0-byte GpuCharacteristics */
                *reinterpret_cast<u64 *>(out1) = sizeof(GpuCharacteristics);
                std::memcpy(reinterpret_cast<u8 *>(out1) + 0x10, std::addressof(gc), sizeof(gc));
            } else if (out1 && out1_size >= sizeof(GpuCharacteristics)) {
                std::memcpy(out1, std::addressof(gc), sizeof(gc));
            }
            if (out2 && out2_size >= sizeof(GpuCharacteristics)) {
                std::memcpy(out2, std::addressof(gc), sizeof(gc));
            }
            return 0;
        }

        /* 0x4706: GET_TPC_MASKS (0xC0184706 via Ioctl3 or 0x80044706) */
        if (low == 0x4706) {
            constexpr u32 TpcMask = 0x3U; // 2 TPCs active on GM20B GPC0
            if (out1 && out1_size >= 0x18) {
                *reinterpret_cast<u32 *>(reinterpret_cast<u8 *>(out1) + 0x10) = TpcMask;
            } else if (out1 && out1_size >= 4) {
                *reinterpret_cast<u32 *>(out1) = TpcMask;
            }
            if (out2 && out2_size >= 4) {
                *reinterpret_cast<u32 *>(out2) = TpcMask;
            }
            return 0;
        }

        /* 0x4714: ZBC_GET_ACTIVE_SLOT_MASK (0x80084714) */
        if (low == 0x4714 && out1 && out1_size >= sizeof(ZbcSlotMask)) {
            auto *z = reinterpret_cast<ZbcSlotMask *>(out1);
            z->slot = 7;
            z->mask = 1;
            return 0;
        }

        /* 0x471C: GET_GPU_TIME (0xC010471C / 0x8010471C) */
        if (low == 0x471C && out1 && out1_size >= 16) {
            u64 *t = reinterpret_cast<u64 *>(out1);
            t[0] = GetGpuTimestampNs();
            t[1] = 0;
            return 0;
        }

        return 0;
    }

    /* =========================================================================
     * 3. NVGPU_AS (/dev/nvhost-as-gpu) — Binary-Exact 0x28 MAP_BUFFER_EX + REMAP
     * ========================================================================= */
    static void RecordGpuVaMapping(u32 as_fd, u64 gpu_va, u64 size, u32 nvmap_handle, u64 buffer_offset, u8 kind) {
        if (nvmap_handle == 0 || size == 0) {
            /* Unmap overlapping entries at gpu_va */
            for (size_t i = 0; i < MaxGpuVaMappings; ++i) {
                if (g_gpu_va_mappings[i].in_use && g_gpu_va_mappings[i].gpu_va == gpu_va) {
                    g_gpu_va_mappings[i].in_use = false;
                }
            }
            return;
        }
        /* Update existing exact gpu_va slot if present */
        for (size_t i = 0; i < MaxGpuVaMappings; ++i) {
            if (g_gpu_va_mappings[i].in_use && g_gpu_va_mappings[i].gpu_va == gpu_va && g_gpu_va_mappings[i].size == size) {
                g_gpu_va_mappings[i].as_fd         = as_fd;
                g_gpu_va_mappings[i].nvmap_handle  = nvmap_handle;
                g_gpu_va_mappings[i].buffer_offset = buffer_offset;
                g_gpu_va_mappings[i].kind          = kind;
                return;
            }
        }
        for (size_t i = 0; i < MaxGpuVaMappings; ++i) {
            if (!g_gpu_va_mappings[i].in_use) {
                g_gpu_va_mappings[i].in_use        = true;
                g_gpu_va_mappings[i].as_fd         = as_fd;
                g_gpu_va_mappings[i].gpu_va        = gpu_va;
                g_gpu_va_mappings[i].size          = size;
                g_gpu_va_mappings[i].nvmap_handle  = nvmap_handle;
                g_gpu_va_mappings[i].buffer_offset = buffer_offset;
                g_gpu_va_mappings[i].kind          = kind;
                return;
            }
        }
    }

    static u32 HandleNvHostAsGpuIoctl(u32 fd, u32 request, const void *in1, size_t in1_size, const void *in2, size_t in2_size, void *out1, size_t out1_size, void *out2, size_t out2_size) {
        const u32 low = request & 0xFFFFU;
        void *rw = out1 ? out1 : const_cast<void *>(in1);

        /* 0x4101: BIND_CHANNEL (0x40044101) */
        if (low == 0x4101) {
            if (in1 && in1_size >= 4) {
                const u32 ch_fd = *reinterpret_cast<const u32 *>(in1);
                if (ch_fd < MaxFds && g_fds[ch_fd].in_use) {
                    g_fds[ch_fd].bound_as_fd = fd;
                }
            }
            return 0;
        }

        /* 0x4102: ALLOC_SPACE (0xC0184102) */
        if (low == 0x4102 && rw && (in1_size >= 0x18 || out1_size >= 0x18)) {
            struct AllocSpaceArgs {
                u32 pages;
                u32 page_size;
                u32 flags; // bit 0 = FixedOffset, bit 1 = Sparse
                u32 pad;
                u64 offset;
            };
            static_assert(sizeof(AllocSpaceArgs) == 0x18);
            auto *ioc = reinterpret_cast<AllocSpaceArgs *>(rw);

            const u64 align = std::max<u64>(ioc->page_size ? ioc->page_size : 0x10000ULL, 0x10000ULL);
            const u64 span  = static_cast<u64>(ioc->pages) * static_cast<u64>(ioc->page_size ? ioc->page_size : 0x1000U);
            u64 va = 0;
            if ((ioc->flags & 1U) != 0 && ioc->offset != 0) {
                va = ioc->offset;
            } else {
                g_next_gpu_va = util::AlignUp(g_next_gpu_va, align);
                va = g_next_gpu_va;
                g_next_gpu_va += util::AlignUp(span, align);
            }
            ioc->offset = va;
            return 0;
        }

        /* 0x4103: FREE_SPACE (0xC0104103) */
        if (low == 0x4103) {
            return 0;
        }

        /* 0x4105: UNMAP_BUFFER (0x40084105) */
        if (low == 0x4105 && in1 && in1_size >= 8) {
            const u64 va = *reinterpret_cast<const u64 *>(in1);
            RecordGpuVaMapping(fd, va, 0, 0, 0, 0);
            return 0;
        }

        /* 0x4106: MAP_BUFFER_EX (0xC0284106 — 0x28 = 40 bytes exact!) */
        if (low == 0x4106 && rw && (in1_size >= 0x28 || out1_size >= 0x28)) {
            struct MapBufferExArgs {
                u32 flags;          // +0x00 (bit 0 = FixedOffset)
                u32 kind;           // +0x04
                u32 nvmap_handle;   // +0x08
                u32 page_size;      // +0x0C
                u64 buffer_offset;  // +0x10
                u64 mapping_size;   // +0x18
                u64 offset;         // +0x20 (inout GPU VA!)
            };
            static_assert(sizeof(MapBufferExArgs) == 0x28);
            auto *ioc = reinterpret_cast<MapBufferExArgs *>(rw);

            NvMapEntry *entry = FindNvMapByHandle(ioc->nvmap_handle);
            u64 map_sz = ioc->mapping_size;
            if (map_sz == 0 && entry && entry->size > ioc->buffer_offset) {
                map_sz = entry->size - ioc->buffer_offset;
            }
            if (map_sz == 0) map_sz = 0x10000ULL;

            const u64 align = std::max<u64>(ioc->page_size ? ioc->page_size : 0x10000ULL, 0x1000ULL);
            u64 va = 0;
            if ((ioc->flags & 1U) != 0 && ioc->offset != 0) {
                va = ioc->offset;
            } else {
                g_next_gpu_va = util::AlignUp(g_next_gpu_va, align);
                va = g_next_gpu_va;
                g_next_gpu_va += util::AlignUp(map_sz, 0x10000ULL);
            }
            ioc->offset = va;

            RecordGpuVaMapping(fd, va, map_sz, ioc->nvmap_handle, ioc->buffer_offset, static_cast<u8>(ioc->kind));
            return 0;
        }

        /* 0x4108: GET_VA_REGIONS (0xC0404108 via Ioctl3 or 0x80404108) */
        if (low == 0x4108) {
            VaRegion regs[2] = {};
            regs[0].offset    = 0x04000000ULL;
            regs[0].page_size = 0x1000U;
            regs[0].pad       = 0;
            regs[0].pages     = 0x3FBFFFULL;

            regs[1].offset    = 0x04000000ULL;
            regs[1].page_size = 0x20000U;
            regs[1].pad       = 0;
            regs[1].pages     = 0x1FBFFULL;

            if (out1 && out1_size >= 0x40) {
                *reinterpret_cast<u32 *>(reinterpret_cast<u8 *>(out1) + 0x08) = sizeof(regs);
                std::memcpy(reinterpret_cast<u8 *>(out1) + 0x10, regs, sizeof(regs));
            } else if (out1 && out1_size >= sizeof(regs)) {
                std::memcpy(out1, regs, sizeof(regs));
            }
            if (out2 && out2_size >= sizeof(regs)) {
                std::memcpy(out2, regs, sizeof(regs));
            }
            return 0;
        }

        /* 0x4109: INITIALIZE_EX (0x40284109) */
        if (low == 0x4109) {
            return 0;
        }

        /* 0x4114: REMAP (0xC0144114 — variable array of 0x14-byte RemapOp entries) */
        if (low == 0x4114) {
            struct RemapOp {
                u16 flags;
                u16 kind;
                u32 nvmap_handle;
                u32 mem_offset_in_pages;
                u32 virt_offset_in_pages;
                u32 num_pages;
            };
            static_assert(sizeof(RemapOp) == 0x14);

            const void *src_ops = (in2 && in2_size >= sizeof(RemapOp)) ? in2 : in1;
            const size_t ops_sz = (in2 && in2_size >= sizeof(RemapOp)) ? in2_size : in1_size;
            if (src_ops && ops_sz >= sizeof(RemapOp)) {
                const size_t count = ops_sz / sizeof(RemapOp);
                const auto *ops = reinterpret_cast<const RemapOp *>(src_ops);
                for (size_t i = 0; i < count; ++i) {
                    const u64 page_sz = (ops[i].flags & 0x1000U) ? 0x1000ULL
                                      : ((ops[i].flags & 0x2000U) ? 0x10000ULL : 0x20000ULL);
                    const u64 va      = static_cast<u64>(ops[i].virt_offset_in_pages) * page_sz;
                    const u64 buf_off = static_cast<u64>(ops[i].mem_offset_in_pages) * page_sz;
                    const u64 map_sz  = static_cast<u64>(ops[i].num_pages) * page_sz;
                    RecordGpuVaMapping(fd, va, map_sz, ops[i].nvmap_handle, buf_off, static_cast<u8>(ops[i].kind));
                }
            }
            return 0;
        }

        return 0;
    }

    /* =========================================================================
     * 4. NVHOST_CTRL (/dev/nvhost-ctrl) — Syncpoints, Events & Config
     * ========================================================================= */
    static u32 HandleNvHostCtrlIoctl(u32 request, const void *in_buf, size_t in_size, void *out_buf, size_t out_size) {
        const u32 low = request & 0xFFFFU;
        void *rw = out_buf ? out_buf : const_cast<void *>(in_buf);

        /* 0x001B: CTRL_GET_CONFIG (0xC183001B) -> return 2 (NotSupported) so NVN uses retail defaults! */
        if (low == 0x001B) {
            return 2;
        }

        /* 0x0014: CTRL_SYNCPT_READ (0xC0080014) */
        if (low == 0x0014 && rw && (in_size >= 8 || out_size >= 8)) {
            struct { u32 id; u32 val; } *ioc = reinterpret_cast<decltype(ioc)>(rw);
            const u32 id = (ioc->id < 64) ? ioc->id : 1;
            ioc->val = g_syncpts[id];
            return 0;
        }

        /* 0x0015: CTRL_SYNCPT_INCR (0x40040015) */
        if (low == 0x0015) {
            u32 id = 1;
            if (in_buf && in_size >= 4) id = *reinterpret_cast<const u32 *>(in_buf);
            if (id >= 64) id = 1;
            g_syncpts[id]++;
            return 0;
        }

        /* 0x0016 / 0x0019 / 0x001E: CTRL_SYNCPT_WAIT / WAITEX / WAITMEX */
        if ((low == 0x0016 || low == 0x0019 || low == 0x001E) && rw && (in_size >= 12 || out_size >= 12)) {
            struct { u32 id; u32 thresh; s32 timeout; u32 val; } *ioc = reinterpret_cast<decltype(ioc)>(rw);
            const u32 id = (ioc->id < 64) ? ioc->id : 1;
            if (g_syncpts[id] < ioc->thresh) {
                g_syncpts[id] = ioc->thresh;
            }
            if (out_size >= 16) {
                ioc->val = g_syncpts[id];
            }
            return 0;
        }

        /* 0x001D / 0x001F: CTRL_EVENT_WAIT / CTRL_EVENT_WAIT_ASYNC (0xC010001D / 0xC010001F) */
        if ((low == 0x001D || low == 0x001F) && rw && (in_size >= 16 || out_size >= 16)) {
            struct { NvFence fence; u32 timeout; u32 value; } *ioc = reinterpret_cast<decltype(ioc)>(rw);
            const u32 id = (ioc->fence.id < 64) ? ioc->fence.id : 1;
            if (g_syncpts[id] < ioc->fence.value) {
                g_syncpts[id] = ioc->fence.value;
            }
            ioc->value = g_syncpts[id];
            return 0;
        }

        return 0;
    }

    /* =========================================================================
     * 5. NVHOST_GPU (/dev/nvhost-gpu) — GPFIFO, KICKOFF_PB & Maxwell Execution
     * ========================================================================= */
    static u32 HandleNvHostGpuIoctl(u32 fd, u32 request, const void *in1, size_t in1_size, const void *in2, size_t in2_size, void *out_buf, size_t out_size) {
        const u32 low = request & 0xFFFFU;
        void *rw = out_buf ? out_buf : const_cast<void *>(in1);

        /* 0x0001: SET_NVMAP_FD (0x40040001 / 0x40044801) */
        if (low == 0x0001 || low == 0x4801) {
            if (in1 && in1_size >= 4) {
                g_fds[fd].nvmap_fd = *reinterpret_cast<const u32 *>(in1);
            }
            return 0;
        }

        /* 0x0002: GET_SYNCPOINT (0xC0080002 -> write syncpoint ID 1 at +0x04!) */
        if (low == 0x0002 && out_buf) {
            if (out_size >= 8) {
                reinterpret_cast<u32 *>(out_buf)[1] = 1U;
            } else if (out_size >= 4) {
                reinterpret_cast<u32 *>(out_buf)[0] = 1U;
            }
            return 0;
        }

        /* 0x0003: GET_WAITBASE (0xC0080003) */
        if (low == 0x0003 && out_buf) {
            if (out_size >= 8) {
                reinterpret_cast<u32 *>(out_buf)[1] = 0U;
            } else if (out_size >= 4) {
                reinterpret_cast<u32 *>(out_buf)[0] = 0U;
            }
            return 0;
        }

        /* 0x4809: ALLOC_OBJ_CTX (0xC0104809) */
        if (low == 0x4809 && rw && (in1_size >= 16 || out_size >= 16)) {
            struct { u32 class_num; u32 flags; u64 obj_id; } *ioc = reinterpret_cast<decltype(ioc)>(rw);
            ioc->obj_id = ioc->class_num ? ioc->class_num : 1ULL;
            return 0;
        }

        /* 0x481A: ALLOC_GPFIFO_EX2 (0xC018481A / 0xC020481A) */
        if (low == 0x481A && rw && (in1_size >= 0x14 || out_size >= 0x14)) {
            struct {
                u32 num_entries;
                u32 flags;
                u32 unk0;
                NvFence fence_out;
            } *ioc = reinterpret_cast<decltype(ioc)>(rw);
            ioc->fence_out.id    = 1U;
            ioc->fence_out.value = g_syncpts[1];
            return 0;
        }

        /* 0x4808 (SUBMIT_GPFIFO) & 0x481B (KICKOFF_PB via Ioctl2) */
        if ((low == 0x4808 || low == 0x481B) && rw && (in1_size >= 0x18 || out_size >= 0x18)) {
            struct SubmitGpfifoArgs {
                u64 gpfifo;
                u32 num_entries;
                u32 flags;
                NvFence fence;
            };
            static_assert(sizeof(SubmitGpfifoArgs) == 0x18);
            auto *args = reinterpret_cast<SubmitGpfifoArgs *>(rw);

            const u64 *entries = nullptr;
            u32 count = args->num_entries;

            if (in2 && in2_size >= sizeof(u64) && count > 0) {
                count   = std::min<u32>(count, static_cast<u32>(in2_size / sizeof(u64)));
                entries = reinterpret_cast<const u64 *>(in2);
            } else if (in1 && in1_size > 0x18 && count > 0) {
                const size_t hdr_sz = ((request >> 16) & 0x3FFFU) >= 0x20 ? 0x20U : 0x18U;
                if (in1_size >= hdr_sz + sizeof(u64)) {
                    count   = std::min<u32>(count, static_cast<u32>((in1_size - hdr_sz) / sizeof(u64)));
                    entries = reinterpret_cast<const u64 *>(reinterpret_cast<const u8 *>(in1) + hdr_sz);
                }
            }

            if (entries && count > 0) {
                g_gpfifo_counter++;
                ProcessGpfifoEntries(entries, count);
            }

            const u32 sp_id = (args->fence.id > 0 && args->fence.id < 64) ? args->fence.id : 1U;
            if ((args->flags & 2U) != 0) {
                g_syncpts[sp_id]++;
            }
            args->fence.id    = sp_id;
            args->fence.value = g_syncpts[sp_id];
            return 0;
        }

        return 0;
    }

    /* =========================================================================
     * 6. NVDISP (/dev/nvdisp-ctrl & /dev/nvdisp-disp0) — Exact 20.0.1 NVDISP_FLIP
     * ========================================================================= */
    static u32 HandleNvDispIoctl(u32 session_id, u32 request, const void *in_buf, size_t in_size, void *out_buf, size_t out_size) {
        const u32 low = request & 0xFFFFU;
        void *rw = out_buf ? out_buf : const_cast<void *>(in_buf);

        /* 0x0212 / 0x0201: NVDISP_CTRL_NUM_OUTPUTS */
        if ((low == 0x0212 || low == 0x0201) && out_buf && out_size >= 4) {
            *reinterpret_cast<u32 *>(out_buf) = 1U;
            return 0;
        }

        /* 0x0224 / 0x0202: NVDISP_CTRL_IS_DISPLAY_OLED */
        if ((low == 0x0224 || low == 0x0202) && out_buf && out_size >= 1) {
            *reinterpret_cast<u8 *>(out_buf) = 1U;
            return 0;
        }

        /* 0x0213: NVDISP_CTRL_GET_DISPLAY_PROPERTIES (0xC0140213) */
        if (low == 0x0213 && out_buf && out_size >= 20) {
            g_cnt_0213++;
            u32 *props = reinterpret_cast<u32 *>(out_buf);
            props[0] = 1U; /* type = 1 (DSI internal handheld panel) */
            /* props[1] = output_id (preserved from input) */
            props[2] = 1U; /* connected = 1 */
            props[3] = 0U; /* associated_head = 0 */
            props[4] = 1U; /* head_mask = (1 << 0) */
            return 0;
        }

        auto FillDefaultMode = [](NvDispMode &mode) {
            mode = {};
            mode.mode_id      = 0;
            mode.hActive      = 1280;
            mode.vActive      = 720;
            mode.hSyncWidth   = 40;
            mode.vSyncWidth   = 5;
            mode.hFrontPorch  = 110;
            mode.vFrontPorch  = 5;
            mode.hBackPorch   = 220;
            mode.vBackPorch   = 20;
            mode.pclkKHz      = 74250;
            mode.hRefToSync   = 1;
            mode.flags        = 0;
            mode.vRefToSync   = 1;
            mode.vmode        = 0;
            mode.bitsPerPixel = 32;
        };

        /* 0x021B (20.0.1 0x3C bytes) / 0x0204 (legacy 0x38 bytes): NVDISP_GET_MODE */
        if ((low == 0x021B || low == 0x0204) && out_buf && out_size >= 0x38) {
            g_cnt_021b++;
            NvDispMode mode = {};
            FillDefaultMode(mode);
            std::memcpy(out_buf, std::addressof(mode), std::min(out_size, sizeof(mode)));
            static bool s_logged_mode = false;
            if (!s_logged_mode) {
                s_logged_mode = true;
                Log("[NVDISP] GET_MODE -> 1280x720@60\n");
            }
            return 0;
        }

        /* 0x021E: NVDISP_GET_MODE_DB (0xEF20021E — 201 x 0x3C modes + u32 num_modes at +0x2F1C) */
        if (low == 0x021E && out_buf && out_size >= 0x2F20) {
            g_cnt_021e++;
            std::memset(out_buf, 0, out_size);
            NvDispMode mode = {};
            FillDefaultMode(mode);
            std::memcpy(out_buf, std::addressof(mode), sizeof(mode));
            *reinterpret_cast<u32 *>(reinterpret_cast<u8 *>(out_buf) + 0x2F1C) = 1U;
            static bool s_logged_modedb = false;
            if (!s_logged_modedb) {
                s_logged_modedb = true;
                Log("[NVDISP] GET_MODE_DB -> 1 mode (1280x720@60)\n");
            }
            return 0;
        }

        /* 0x021C / 0x0205: NVDISP_SET_MODE */
        if (low == 0x021C || low == 0x0205) {
            g_cnt_021c++;
            static bool s_logged_setmode = false;
            if (!s_logged_setmode) {
                s_logged_setmode = true;
                Log("[NVDISP] SET_MODE\n");
            }
            return 0;
        }

        /* 0x020F: NVDISP_SET_POWER_MODE */
        if (low == 0x020F) {
            g_cnt_020f++;
            const u32 in0 = (rw && std::max(in_size, out_size) >= 4) ? reinterpret_cast<const u32 *>(rw)[0] : 0U;
            const u32 in1 = (rw && std::max(in_size, out_size) >= 8) ? reinterpret_cast<const u32 *>(rw)[1] : 0U;
            g_last_pwr_val = in0;
            if (g_cnt_020f <= 4U) {
                g_pwr_hist[g_cnt_020f - 1U] = in0;
            }
            Log("[NVDISP] PWR_MODE #%u in0=%u in1=%u in_sz=%zu\n", g_cnt_020f, in0, in1, in_size);
            return 0;
        }

        /* 0x0216: NVDISP_GET_HOTPLUG_STATE (0xC0080216 — +0x04 = 0 HDMI disconnected) */
        if (low == 0x0216) {
            g_cnt_0216++;
            return 0;
        }

        /* 0x021D / 0x020A: NVDISP_VALIDATE_MODE */
        if (low == 0x021D || low == 0x020A) {
            return 0;
        }

        /* 0x0214: NVDISP_GET_EDID / MODE_DB (0xC2100214) */
        if (low == 0x0214 && out_buf && out_size >= 4) {
            u8 *b = reinterpret_cast<u8 *>(out_buf);
            /* Preserve output_id at b + 0..3; zero EDID payload and size (b + 0x208) so nvnflinger uses 0x021B (1280x720@60) */
            if (out_size > 4) {
                std::memset(b + 4, 0, out_size - 4);
            }
            return 0;
        }

        /* 0x0203: NVDISP_FLIP (0xC4C80203 — 0x4C8 bytes exact!) */
        if (low == 0x0203 && rw) {
            g_flip_counter++;
            g_syncpts[2]++;
            const u32 out_sp_val = g_syncpts[2];

            u8 *buf = reinterpret_cast<u8 *>(rw);
            const size_t buf_sz = std::max(in_size, out_size);
            bool blitted = false;

            if (buf_sz >= 0x4C8) {
                const u32 num_windows = std::min<u32>(*reinterpret_cast<const u32 *>(buf + 0x08), 3U);

                /* 1. Populate out_fence { syncpt_id=2, syncpt_val } at window + 0x80 for every window! */
                for (u32 w = 0; w < 3U; ++w) {
                    u8 *win = buf + 0x10 + w * 0x88;
                    *reinterpret_cast<u32 *>(win + 0x80) = 2U;
                    *reinterpret_cast<u32 *>(win + 0x84) = out_sp_val;
                }

                /* 2. Inspect inline NvSurface descriptors at buf + 0x1A8 + (w * 3 + plane) * 0x58 */
                struct NvFlipSurface {
                    u32 width;              // +0x00
                    u32 height;             // +0x04
                    u32 color_format;       // +0x08
                    u32 pad0c;              // +0x0C
                    u32 layout;             // +0x10 (1 = Pitch, 2 = BlockLinear)
                    u32 pitch;              // +0x14
                    u32 nvmap_handle;       // +0x18
                    u32 offset;             // +0x1C
                    u32 kind;               // +0x20
                    u32 block_height_log2;  // +0x24
                    u32 display_scan_fmt;   // +0x28
                    u32 pad_rest[11];       // +0x2C..0x57
                };
                static_assert(sizeof(NvFlipSurface) == 0x58);

                const u32 win_limit = (num_windows > 0) ? num_windows : 3U;
                for (u32 w = 0; w < win_limit; ++w) {
                    const auto *surf = reinterpret_cast<const NvFlipSurface *>(buf + 0x1A8 + (w * 3U) * sizeof(NvFlipSurface));
                    if (surf->nvmap_handle == 0 || surf->nvmap_handle == 0xFFFFFFFFU || surf->width == 0 || surf->height == 0) {
                        continue;
                    }
                    NvMapEntry *entry = FindNvMapByHandle(surf->nvmap_handle);
                    if (!entry) continue;
                    if (!entry->mapped_ptr && entry->client_cpu_addr != 0) {
                        MapClientBufferIntoSelf(session_id, entry);
                    }
                    if (!entry->mapped_ptr || surf->offset >= entry->size) continue;

                    const u8 *src_ptr = reinterpret_cast<const u8 *>(entry->mapped_ptr) + surf->offset;
                    const size_t avail = entry->size - surf->offset;
                    BlitSurfaceToViewport(src_ptr, avail, surf->width, surf->height,
                        surf->pitch ? surf->pitch : (surf->width * 4U),
                        surf->layout, static_cast<u8>(surf->kind ? surf->kind : entry->kind),
                        surf->block_height_log2, surf->color_format);
                    blitted = true;

                    if (g_flip_counter <= 5 || (g_flip_counter % 60) == 0) {
                        Log("[NVDISP] FLIP #%u win=%u hmem=%u %ux%u layout=%u bh_log2=%u fmt=0x%x\n",
                            g_flip_counter, w, surf->nvmap_handle, surf->width, surf->height,
                            surf->layout, surf->block_height_log2, surf->color_format);
                    }
                }
            }

            /* Fallback if surface handle wasn't matched: scan largest mapped 1280x720 nvmap buffer */
            if (!blitted) {
                for (int i = static_cast<int>(MaxNvMaps) - 1; i >= 0; --i) {
                    NvMapEntry &e = g_nvmaps[i];
                    if (e.in_use && e.size >= 1280U * 720U * 4U) {
                        if (!e.mapped_ptr && e.client_cpu_addr != 0) {
                            MapClientBufferIntoSelf(e.owner_session, std::addressof(e));
                        }
                        if (e.mapped_ptr) {
                            BlitSurfaceToViewport(reinterpret_cast<const u8 *>(e.mapped_ptr), e.size,
                                1280, 720, 1280 * 4, (e.kind == 0) ? 1U : 2U, e.kind, 4U, 0x0CU);
                            break;
                        }
                    }
                }
            }

            if (g_flip_counter == 1 || (g_flip_counter % 30) == 0) {
                char hud[64];
                util::SNPrintf(hud, sizeof(hud), "[STATUS_HUD] FL:OK VI:OK QL:ACT F:%u\n", g_flip_counter);
                (void)svc::OutputDebugString(hud, std::strlen(hud));
                if (g_flip_counter == 1) {
                    Log("[NV_FLIP1] 20f=%u(v=%u) 21c=%u clr=%u drw=%u\n",
                        g_cnt_020f, g_last_pwr_val, g_cnt_021c, g_cnt_clr, g_cnt_drw);
                }
            }

            SignalVBlankEvent();
            return 0;
        }

        return 0;
    }

    /* =========================================================================
     * 7. NVSCHED (/dev/nvsched-ctrl)
     * ========================================================================= */
    static u32 HandleNvSchedCtrlIoctl(u32 request, const void *in_buf, size_t in_size, void *out_buf, size_t out_size) {
        AMS_UNUSED(in_buf, in_size);
        const u32 low = request & 0xFFFFU;
        if (low == 0x0601 || low == 0x0602) return 0;
        if ((low == 0x0606 || low == 0x0607) && out_buf && out_size >= 8) {
            *reinterpret_cast<u64 *>(out_buf) = 1ULL;
            return 0;
        }
        if (out_buf && out_size >= 8) {
            *reinterpret_cast<u64 *>(out_buf) = 1ULL;
        }
        return 0;
    }

    static u32 DispatchIoctlAll(u32 session_id, u32 fd, u32 request,
                                const void *in1, size_t in1_size,
                                const void *in2, size_t in2_size,
                                void *out1, size_t out1_size,
                                void *out2, size_t out2_size) {
        if (fd == 0 || fd >= MaxFds || !g_fds[fd].in_use) {
            return 4;
        }

        if (out1 && in1 && in1_size > 0 && out1_size > 0 && out1 != in1) {
            std::memcpy(out1, in1, std::min(in1_size, out1_size));
        }

        switch (g_fds[fd].type) {
            case DeviceType_NvMap:
                return HandleNvMapIoctl(session_id, request, in1, in1_size, out1, out1_size);
            case DeviceType_NvHostCtrlGpu:
                return HandleNvHostCtrlGpuIoctl(request, in1, in1_size, out1, out1_size, out2, out2_size);
            case DeviceType_NvHostAsGpu:
                return HandleNvHostAsGpuIoctl(fd, request, in1, in1_size, in2, in2_size, out1, out1_size, out2, out2_size);
            case DeviceType_NvHostCtrl:
                return HandleNvHostCtrlIoctl(request, in1, in1_size, out1, out1_size);
            case DeviceType_NvHostGpu:
                return HandleNvHostGpuIoctl(fd, request, in1, in1_size, in2, in2_size, out1, out1_size);
            case DeviceType_NvDispCtrl:
            case DeviceType_NvDisp0:
                return HandleNvDispIoctl(session_id, request, in1, in1_size, out1, out1_size);
            case DeviceType_NvSchedCtrl:
                return HandleNvSchedCtrlIoctl(request, in1, in1_size, out1, out1_size);
            default:
                return 0;
        }
    }

    u32 Ioctl(u32 session_id, u32 fd, u32 request, const void *in_buf, size_t in_size, void *out_buf, size_t out_size) {
        return DispatchIoctlAll(session_id, fd, request, in_buf, in_size, nullptr, 0, out_buf, out_size, nullptr, 0);
    }

    u32 Ioctl2(u32 session_id, u32 fd, u32 request, const void *in1, size_t in1_size, const void *in2, size_t in2_size, void *out, size_t out_size) {
        return DispatchIoctlAll(session_id, fd, request, in1, in1_size, in2, in2_size, out, out_size, nullptr, 0);
    }

    u32 Ioctl3(u32 session_id, u32 fd, u32 request, const void *in, size_t in_size, void *out1, size_t out1_size, void *out2, size_t out2_size) {
        return DispatchIoctlAll(session_id, fd, request, in, in_size, nullptr, 0, out1, out1_size, out2, out2_size);
    }

    /* =========================================================================
     * Direct 16:9 Viewport Blitter: Deswizzles Tegra Block-Linear GOBs / Pitch
     * directly into Top 16:9 Display Viewport (X=0..1079, Y=56..663, 1080x608)
     * while leaving Header (Y=0..55) and Live Log Terminal (Y=672..2399) intact!
     * ========================================================================= */
    void BlitSurfaceToViewport(const u8 *src_base, size_t src_avail, u32 src_w, u32 src_h,
                               u32 src_pitch_bytes, u32 layout, u8 kind, u32 block_height_log2, u32 color_format) {
        if (!g_framebuffer || !src_base || src_avail < 16 || src_w == 0 || src_h == 0) {
            return;
        }

        const bool is_pitch = (layout == 1U) || (layout == 0U && kind == 0U);
        const u32 bpp = (((color_format >> 3) & 0x1FU) == 2U) ? 2U : 4U;
        const bool is_bgra = ((color_format & 0xFFU) == 0x0AU) || ((color_format & 0xFFU) == 0x25U) || ((color_format & 0xFFU) == 0xCFU);

        const u32 bh_gobs = 1U << (block_height_log2 & 7U);
        const u32 w_gobs  = (src_w * bpp + 63U) >> 6;
        const u32 pitch   = src_pitch_bytes ? src_pitch_bytes : (src_w * bpp);

        /* Cached X lookup tables across 1080 viewport columns for fast 60Hz burst scanout */
        static u32 s_lut_src_w = 0;
        static u32 s_lut_bh_gobs = 0;
        static u32 s_src_x_lut[ViewportW];
        static u32 s_bl_x_off4[ViewportW];
        if (s_lut_src_w != src_w || s_lut_bh_gobs != bh_gobs) {
            s_lut_src_w = src_w;
            s_lut_bh_gobs = bh_gobs;
            const u32 blk_stride = bh_gobs * 512U;
            for (int dx = 0; dx < ViewportW; ++dx) {
                const u32 sx = (static_cast<u32>(dx) * src_w) / static_cast<u32>(ViewportW);
                s_src_x_lut[dx] = sx;
                const u32 bx = sx << 2;
                const u32 xb = bx & 63U;
                s_bl_x_off4[dx] = (bx >> 6) * blk_stride + (((xb & 32U) << 3) | ((xb & 16U) << 1) | (xb & 15U));
            }
        }

        u32 row_buf[ViewportW];

        for (int dy = 0; dy < ViewportH; ++dy) {
            const u32 sy = (static_cast<u32>(dy) * src_h) / static_cast<u32>(ViewportH);
            u32 *dst_row = const_cast<u32 *>(g_framebuffer) + (ViewportY + dy) * DisplayWidth + ViewportX;

            if (is_pitch) {
                const size_t row_off = static_cast<size_t>(sy) * pitch;
                if (row_off + src_w * bpp > src_avail) break;
                if (bpp == 4U) {
                    const u32 *srow = reinterpret_cast<const u32 *>(src_base + row_off);
                    if (is_bgra) {
                        for (int dx = 0; dx < ViewportW; ++dx) {
                            row_buf[dx] = 0xFF000000U | (srow[s_src_x_lut[dx]] & 0x00FFFFFFU);
                        }
                    } else {
                        for (int dx = 0; dx < ViewportW; ++dx) {
                            const u32 px = srow[s_src_x_lut[dx]];
                            row_buf[dx] = 0xFF000000U | ((px & 0x000000FFU) << 16) | (px & 0x0000FF00U) | ((px & 0x00FF0000U) >> 16);
                        }
                    }
                } else {
                    const u16 *srow = reinterpret_cast<const u16 *>(src_base + row_off);
                    for (int dx = 0; dx < ViewportW; ++dx) {
                        const u32 c = srow[s_src_x_lut[dx]];
                        const u32 r = ((c >> 11) & 0x1FU) * 255U / 31U;
                        const u32 g = ((c >>  5) & 0x3FU) * 255U / 63U;
                        const u32 b = ( c        & 0x1FU) * 255U / 31U;
                        row_buf[dx] = 0xFF000000U | (r << 16) | (g << 8) | b;
                    }
                }
            } else {
                const u32 gob_y_total = sy >> 3;
                const u32 block_y     = gob_y_total / bh_gobs;
                const u32 local_gob_y = gob_y_total % bh_gobs;
                const u32 line_in_gob = sy & 7U;
                const u32 y_swiz      = ((line_in_gob & 6U) << 5) | ((line_in_gob & 1U) << 4);
                const size_t row_block_base = static_cast<size_t>(block_y * w_gobs) * bh_gobs * 512U + local_gob_y * 512U + y_swiz;

                if (bpp == 4U) {
                    const bool row_safe = (row_block_base + s_bl_x_off4[ViewportW - 1] + 4U <= src_avail);
                    if (row_safe) {
                        const u8 *rbase = src_base + row_block_base;
                        if (is_bgra) {
                            for (int dx = 0; dx < ViewportW; ++dx) {
                                row_buf[dx] = 0xFF000000U | (*reinterpret_cast<const u32 *>(rbase + s_bl_x_off4[dx]) & 0x00FFFFFFU);
                            }
                        } else {
                            for (int dx = 0; dx < ViewportW; ++dx) {
                                const u32 px = *reinterpret_cast<const u32 *>(rbase + s_bl_x_off4[dx]);
                                row_buf[dx] = 0xFF000000U | ((px & 0x000000FFU) << 16) | (px & 0x0000FF00U) | ((px & 0x00FF0000U) >> 16);
                            }
                        }
                    } else {
                        for (int dx = 0; dx < ViewportW; ++dx) {
                            const size_t off = row_block_base + s_bl_x_off4[dx];
                            if (off + 4U <= src_avail) {
                                const u32 px = *reinterpret_cast<const u32 *>(src_base + off);
                                row_buf[dx] = is_bgra
                                    ? (0xFF000000U | (px & 0x00FFFFFFU))
                                    : (0xFF000000U | ((px & 0x000000FFU) << 16) | (px & 0x0000FF00U) | ((px & 0x00FF0000U) >> 16));
                            } else {
                                row_buf[dx] = 0xFF000000U;
                            }
                        }
                    }
                } else {
                    for (int dx = 0; dx < ViewportW; ++dx) {
                        const u32 bx = s_src_x_lut[dx] << 1;
                        const u32 block_x = bx >> 6;
                        const u32 xb = bx & 63U;
                        const size_t off = row_block_base + static_cast<size_t>(block_x) * bh_gobs * 512U
                                         + (((xb & 32U) << 3) | ((xb & 16U) << 1) | (xb & 15U));
                        if (off + 2U <= src_avail) {
                            const u32 c = *reinterpret_cast<const u16 *>(src_base + off);
                            const u32 r = ((c >> 11) & 0x1FU) * 255U / 31U;
                            const u32 g = ((c >>  5) & 0x3FU) * 255U / 63U;
                            const u32 b = ( c        & 0x1FU) * 255U / 31U;
                            row_buf[dx] = 0xFF000000U | (r << 16) | (g << 8) | b;
                        } else {
                            row_buf[dx] = 0xFF000000U;
                        }
                    }
                }
            }
            volatile u64 *dst64 = reinterpret_cast<volatile u64 *>(dst_row);
            const u64 *src64 = reinterpret_cast<const u64 *>(row_buf);
            for (int dx = 0; dx < (ViewportW / 2); ++dx) {
                dst64[dx] = src64[dx];
            }
        }

        /* Draw thin bottom virtual [ A ] and [ B ] button bar (Y=2270..2390) without covering logs */
        {
            static bool s_bar_drawn = false;
            if (!s_bar_drawn || (g_gpfifo_counter % 30) == 0) {
                s_bar_drawn = true;
                auto fill_rect = [&](int x0, int y0, int x1, int y1, u32 col) {
                    for (int y = y0; y < y1; ++y) {
                        volatile u32 *r = g_framebuffer + y * DisplayWidth;
                        for (int x = x0; x < x1; ++x) r[x] = col;
                    }
                };
                /* Background strip */
                fill_rect(0, 2266, DisplayWidth, 2398, 0xFF141820U);
                fill_rect(0, 2266, DisplayWidth, 2270, 0xFF00B4DCU);
                /* [ A ] button (left, cyan accent) & [ B ] button (right, coral accent) */
                fill_rect(30,  2280, 520,  2384, 0xFF1E3A4CU);
                fill_rect(560, 2280, 1050, 2384, 0xFF4C2228U);
                /* Draw bold 5x7 letter 'A' at (255, 2306) and 'B' at (785, 2306), scale 8px */
                static constexpr u8 GlyphA[7] = { 0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11 };
                static constexpr u8 GlyphB[7] = { 0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E };
                auto draw_ch = [&](int ox, int oy, const u8 g[7], u32 col) {
                    for (int r = 0; r < 7; ++r) {
                        for (int c = 0; c < 5; ++c) {
                            if (g[r] & (1U << (4 - c))) {
                                fill_rect(ox + c * 8, oy + r * 8, ox + c * 8 + 7, oy + r * 8 + 7, col);
                            }
                        }
                    }
                };
                draw_ch(255, 2304, GlyphA, 0xFF5CE1FFU);
                draw_ch(785, 2304, GlyphB, 0xFFFF6B7AU);
            }
        }

        __asm__ __volatile__("dsb ishst" ::: "memory");
    }

}
