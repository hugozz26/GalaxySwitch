# `nvservices` Tegra X1 Maxwell GPU Translation Layer & `nn::font` Shader HAL

> [!NOTE]
> Deep dive into `Atmosphere/stratosphere/nvservices/source/nvservices_hal.cpp` (`0100000000000019`): translating Nintendo Switch NVN / Tegra X1 Maxwell GPU pushbuffers, Block-Linear GOB surfaces, and `nn::font` instanced SSBO text shaders onto Snapdragon 865 CPU + AMOLED framebuffer.

---

## 1. End-to-End GPU Submission Pipeline

Retail `qlaunch` renders through Nintendo's **NVN** graphics library, which opens `/dev/nvmap`, `/dev/nvhost-as-gpu`, `/dev/nvhost-ctrl-gpu`, `/dev/nvhost-gpu`, and `/dev/nvdisp-disp0` over `nvdrv` / `nvdrv:a` / `nvdrv:s` / `nvdrv:t`.

```mermaid
flowchart LR
    QL["qlaunch (NVN)"] -->|"GPFIFO Submit (Ioctl)"| GP["ProcessGpfifoEntries"]
    GP -->|"sec_op 1/3/4/5"| DISP["DispatchMaxwellMethod"]
    DISP -->|"method >= 0x0E00"| MME["RunMmeMacro (MME Interpreter)"]
    MME --> DISP
    DISP -->|"0xB197 (0x0585/0x0674)"| DRAW["Execute3DDraw / Execute3DClearBuffers"]
    DISP -->|"0xB0B5 / 0x902D / 0xA140"| AUX["DMA Copy / Fermi 2D / Inline-to-Memory"]
    DRAW -->|"Block-Linear RT"| BLIT["BlitSurfaceToViewport (1080x608)"]
    BLIT --> FB["SM8250 AMOLED FB (0x9C000000)"]
```

### Zero-Copy Cross-Process Memory (`NvMap` + 40-bit GPU VA)
- **`MapClientBufferIntoSelf`**: Maps client `NvMap` buffers directly from `qlaunch`'s address space into `nvservices`'s 39-bit ASLR region using `svc::MapProcessMemory` (zero-copy!).
- **`ResolveGpuVa`**: Walks `g_gpu_va_mappings` (newest-first so `REMAP` overrides win) to translate any 40-bit Tegra GPU VA into a direct EL0 pointer + remaining accessible byte count.

### Maxwell Method Macro Engine (`MME`)
NVN heavily uses **MME macros** (methods `>= 0x0E00`) for draws, instancing, and state binding. `nvservices_hal.cpp` implements a full Maxwell MME interpreter (`RunMmeMacro`):
- 2048-word macro code RAM (`g_mme_code`), 128 macro entry points (`g_mme_start`), and a 4096-register shadow file (`g_mme_regs`).
- Supports ALU, bitfield extract/insert, register reads, delayed exits, branches, and method emission (`DispatchMaxwellMethod`) for all 5 engines: **Maxwell 3D (`0xB197`)**, **Compute (`0xB1C0`)**, **Inline-to-Memory (`0xA140`)**, **Fermi 2D (`0x902D`)**, and **Maxwell DMA Copy (`0xB0B5`)**.

---

## 2. Tegra X1 Block-Linear GOB Deswizzling

Tegra X1 stores render targets and textures in **Block-Linear GOBs** (64 bytes wide × 8 rows = 512 bytes per GOB), grouped vertically into blocks of `1 << bh_log2` GOBs (typically `bh_log2 = 4`, i.e., 16 GOBs = 128 rows for `1280 × 720`).

### Exact Tegra X1 GOB Address Formula
Inside a 512-byte GOB, `(xb = byte_x & 63, line = y & 7)` maps to:

```cpp
const u32 byte_in_gob = ((xb & 32U) << 3)
                      | ((line & 6U) << 5)
                      | ((xb & 16U) << 1)
                      | ((line & 1U) << 4)
                      | (xb & 15U);
```

### Bit-Shift Optimization (`ComputeBlockLinearOffsetFast`)
Because `block_height_gobs` is always a power of two (`1 << bh_log2`), replacing runtime `/` and `%` with `>> bh_log2` and `& ((1U << bh_log2) - 1U)` eliminated millions of ARM64 `UDIV` instructions per second. In `Execute3DDraw` and `BlitSurfaceToViewport`, the X-component of the Block-Linear offset is also precomputed into an L1-cached LUT (`bl_x_off[1280]` / `s_bl_x_off4[1080]`), reducing per-pixel addressing to a single table addition.

---

## 3. Texture Decoding & Rasterizer Optimizations

Bindless Maxwell TIC descriptors are resolved from `FS_CB2[8]` (`tid = tex_handle & 0xFFFFF`) in the TIC pool (`0x055D/0x055E`), supporting up to `8192 × 8192` textures:

| TIC Format | Pixel Format | Optimization |
| :--- | :--- | :--- |
| `0x08` | `RGBA8` | Direct Block-Linear / Pitch read |
| `0x30` | `RG8` | 2 bpp Block-Linear / Pitch read |
| `0x1D`, `0x32` | `R8_UNORM` / `R8` | Dedicated inline glyph fast path; `cov == 0` skips ~90% of glyph-box pixels in 3 instructions |
| `0x24`, `0x26` | `BC1`, `BC3` | `ALWAYS_INLINE` zero-division RGB565 expansion (`(c << 3) \| (c >> 2)`) and `* 85 >> 8` interpolation |
| `0x27`, `0x28` | `BC4`, `BC5` | `ALWAYS_INLINE` zero-division alpha/channel interpolation (`* 37 >> 8` for `/7`, `* 51 >> 8` for `/5`) |

Additional rasterizer optimizations in `Execute3DDraw`:
- **Invisible Pane Rejection**: Early `if (fill_a == 0U) return;` skips faded-out / hidden UI panes entirely.
- **2×2 Fast Path for Large Background Quads**: Non-text textured quads larger than `16,384` pixels (`> 128 × 128`, e.g., background vignettes and large cards) sample 1 texel per `2 × 2` pixel block (4× speedup), while all text and small icons remain **1×1 native resolution**.
- **Full-Surface 64-bit Clear**: `Execute3DClearBuffers` fills full-screen render targets with 64-bit stores.

---

## 4. Reverse Engineering `BNSH #0` (`nn::font`) — 4,290 ms to 5 ms

Initially, `nn::font` text draws collapsed into a giant `640 × 360` box at `(640, 0)–(1280, 360)` and took **4,290 ms/frame** (`16.36M` pixels/frame). Disassembling the embedded Maxwell shader binary **`BNSH #0` (`font_BuildinShader_Nvn_Binary`)** directly from `qlaunch`'s `.data` section revealed the exact hardware pipeline:

### Disassembled Maxwell Vertex Shader (`SPH @ 0x5030`)
- **`ALD R8, a[0x2f8]`** -> Loads `gl_InstanceID`.
- **`SHL R0, R8, #6`** -> Multiplies `gl_InstanceID * 64` (each character is a 64-byte `PerCharacterParam` struct).
- **`IADD R4, R0, c[0x0][0x110]` / `IADD.X R5, RZ, c[0x0][0x114]`** -> Computes the 64-bit GPU address of `PerCharacterParamBlock[gl_InstanceID]` from the SSBO base pointer stored in **`VS_CB0` at offset `0x110..0x114`**.
- **`LDG.128 R4..R7, [addr + 0x00]`** -> `(scale_x, scale_y, pos_x, pos_y)`.
- **`LDG.128 R0..R3, [addr + 0x10]`** -> `(u0, v0, u1, v1)` inside the `1024 × 6144` `R8_UNORM` (`0x1D`) glyph atlas.
- **`LDG.64 R10..R11, [addr + 0x20]`** -> Packed `RGBA8` per-character vertex color (`oColor`).
- **`FFMA` with `c[0x3][0x00..0x3C]`** -> Transforms `(scale_x * vx + pos_x, scale_y * vy + pos_y)` through an orthographic Y-down projection matrix (`pr[0] = +1/640`, `pr[5] = -1/360`, `pr[15] = 1.0`).

### Three Key Fixes That Unlocked Crisp Text in 5 ms
1. **Maxwell Instancing (`0x0586` `VERTEX_BEGIN_GL`)**: NVN's `DrawElementsInstanced` MME macro unrolls each character by calling `0x0586` with **bit 26 (`INSTANCE_NEXT`)** set. Tracking `g_gpu.instance_id` on `0x0586` (incrementing on bit 26, resetting to `g_gpu.base_instance` from `0x0445`/`0x035F` when bits 26–27 are clear) feeds the exact character index to `PerCharacterParamBlock`.
2. **SSBO Read & 256-byte `VS_CB3`**: Lowered the `vs_cb3_avail` minimum from `544` to `128` bytes and accepted negative `pr[5]` (`-1/360`), reading each character's exact screen rectangle and color directly from `VS_CB0[0x110] + instance_id * 64`.
3. **OpenGL Bottom-Up V-Flip**: `PerCharacterParam` stores OpenGL bottom-up V coordinates (e.g., `0.978..0.975`), whereas FreeType2 packs the `1024 × 6144` glyph atlas top-down from row `0`. Flipping `1.0f - cv0` / `1.0f - cv1` (`0.022..0.025`) samples the exact anti-aliased glyphs upright.

### Measured Profiler Results (`[PROF]`)
- **Before (`Build #93`)**: `tot = 4582 ms` (`r8 = 75 draws / 16,359,744 px / 4290 ms`)
- **After (`Build #98–#99`)**: `tot = 145 ms` non-blit (**`r8 = 75 draws / 21,179 px / 5 ms`** — an **858× speedup** on text rendering!)
