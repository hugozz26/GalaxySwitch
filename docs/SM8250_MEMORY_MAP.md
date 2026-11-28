# SM8250 Physical Memory Map, MMIO & Storage Layout

> [!NOTE]
> Documented from bare-metal bring-up of Horizon OS 20.0.1 (`Mesosphere` EL1) on **Samsung Galaxy S20 FE 5G (`SM-G781B`, Qualcomm Snapdragon 865 / SM8250)**. All physical addresses and carveouts below are verified against `kern_k_memory_layout.board.qualcomm_sm8250.cpp`, `kern_k_io_pool.board.qualcomm_sm8250.inc`, and `nvservices_hid.cpp`.

---

## 1. Physical DRAM Layout (`0x80000000+`)

On SM8250, main LPDDR5 DRAM begins at physical address `0x80000000`. Because Qualcomm's ABL bootloader, TrustZone/QSEE secure monitor, XBL/TZ carveouts, and the active display splash/framebuffer occupy portions of lower DRAM, `Mesosphere` protects the entire lower region before carving out the Horizon OS memory pools in high DRAM.

```mermaid
flowchart LR
    A["0x80000000 - 0x9BFFFFFF\nDramReservedEarly (448 MB)\nKernel, Stacks, Slab, Page Tables\n& ABL / QSEE / TrustZone Carveouts"]
    B["0x9C000000 - 0x9C9FFFFF\nAMOLED Framebuffer (10 MB)\nLinearMapped + Uncached (TTBR1)"]
    C["0x9CA00000 - 0x17FFFFFFF\nHigh DRAM Pool Partitions\nPoolMgmt | System | NonSecureSys | Applet | App"]
    A --> B --> C
```

| Physical Range | Size | Mesosphere Region Type / Attributes | Purpose |
| :--- | :--- | :--- | :--- |
| `0x80000000 – 0x9BFFFFFF` | `0x1C000000` (448 MB) | `DramReservedEarly` | Protects `Mesosphere` kernel image, early stacks, slab heaps, page tables, and lower-RAM TrustZone / QSEE / hypervisor / ABL reserved carveouts from ever being handed to Horizon OS allocators. |
| `0x9C000000 – 0x9C9FFFFF` | `0x00A00000` (10 MB) | `DramReservedEarly \| LinearMapped \| Uncached` | Active Samsung S20 FE AMOLED framebuffer (`1080 × 2400 × 4` = `10,368,000` bytes, 32bpp BGRA). Marked **Non-Cacheable** in `TTBR1` so CPU writes hit DRAM immediately for Qualcomm DPU scanout without manual cache flushes. Also exposed in `g_io_region_extents` for EL0 `nvservices` via `dd::QueryIoMapping`. |
| `0x9CA00000 – 0x17FFFFFFF` | High DRAM | `DramPoolPartition` | Split top-down into `DramApplicationPool`, `DramAppletPool`, `DramSystemNonSecurePool`, `DramSystemPool`, and `DramPoolManagement` (with mirrored virtual entries in the linear map). |

### Why `0x80000000..0x9C000000` Is Protected as `DramReservedEarly`

On Qualcomm Snapdragon 865 retail devices, **TrustZone / QSEE (EL3)** and the **Qualcomm Hypervisor (EL2)** enforce XPU/Stage-2 memory firewalls around secure firmware regions (TZ, HYP, MPSS/Modem, ADSP, CDSP, PIL carveouts) located inside the lower DRAM window. Attempting to allocate or zero memory across an XPU-protected carveout triggers an immediate synchronous external abort (`SError` / XPU violation reset). Protecting `0x80000000..0x9C000000` as `DramReservedEarly` and starting all Horizon OS dynamic memory pools above the framebuffer at `0x9CA00000` avoids every TrustZone/QSEE firewall cleanly.

---

## 2. Device MMIO Regions

| Peripheral | Physical Base | Size | Mapped By | Purpose |
| :--- | :--- | :--- | :--- | :--- |
| **GICv3 Distributor (`GICD`)** | `0x17A00000` | `0x10000` (64 KB) | `SetupDevicePhysicalMemoryRegions` (`InterruptDistributor`) | Global SPI routing (`GICD_IROUTERn`), enable/disable, and Group 1 Non-Secure distributor control (`CTLR`). |
| **GICv3 Redistributors (`GICR`)** | `0x17A60000` | `0x100000` (1 MB) | `SetupDevicePhysicalMemoryRegions` (`InterruptCpuInterface`) | Per-core SGI/PPI configuration (`WAKER`, `IGROUPR0`, `ISENABLER0`, `IPRIORITYR0`) across Kryo 585 cores. |
| **UFS Host Controller** | `0x01D80000` | `0x10000` (64 KB) | `SetupDevicePhysicalMemoryRegions` + `g_io_region_extents` | Qualcomm SM8250 UFS 3.1 host controller MMIO (reserved for future native storage bring-up). |
| **GENI QUP I2C (SE)** | `0x00994000` | `0x4000` (16 KB) | EL0 `dd::QueryIoMapping` (`nvservices_hid.cpp`) | Status inspection (`GENI_IF_DISABLE_RO` @ `+0x064`) for the touchscreen I2C serial engine. |
| **TLMM North GPIO Bank** | `0x0F900000` | `0x100000` (1 MB) | EL0 `dd::QueryIoMapping` (`nvservices_hid.cpp`) | Direct GPIO register control for the Zinitix `ZT7650` touchscreen power, IRQ, and open-drain I2C bit-banging. |

---

## 3. TLMM North GPIO Map (Touchscreen)

Each GPIO `N` in the SM8250 North TLMM tile (`0x0F900000`) occupies a `0x1000`-byte stride:
- **`+0x0000` (`GPIO_CFG`)**: Function select, drive strength, pull-up/down (`bits [1:0] = 3` for pull-up), and output enable (`bit 9` = `OE`).
- **`+0x0004` (`GPIO_IN_OUT`)**: Input level (`bit 0`) and output drive value (`bit 1`).

| North GPIO | Offset (`0x0F900000 + N*0x1000`) | Signal | Role in `nvservices_hid.cpp` |
| :--- | :--- | :--- | :--- |
| **GPIO 12** | `0x0F90C000` | `TSP_I2C_SDA` | Open-drain I2C data line (`BbSdaHigh` floats input+pull-up `0x3`; `BbSdaLow` drives `0` with `OE=1, 4mA, pull-up`). |
| **GPIO 13** | `0x0F90D000` | `TSP_I2C_SCL` | Open-drain I2C clock line with up to 500 µs slave clock-stretching support (`BbSclHigh` / `BbSclLow`). |
| **GPIO 15** | `0x0F90F000` | `TSP_INT_N` | Active-low touch interrupt input polled at 60 Hz on Core 1 (`(reg & 1) == 0` triggers I2C point read). |
| **GPIO 92** | `0x0F95C000` | `TSP_LDO_EN` | Active-high 3.0V AVDD power enable for the Zinitix `ZT7650` controller (`CFG = 1<<9`, `OUT = 1<<1`). |

---

## 4. AMOLED Framebuffer & Viewport Geometry (`0x9C000000`)

The Qualcomm Display Processing Unit (DPU) stays configured by ABL in portrait `1080 × 2400` 32bpp BGRA (`0xAARRGGBB`) mode. Rather than fighting DPU re-initialization during bring-up, `Mesosphere` and `nvservices` partition the physical screen into three non-overlapping zones:

| Screen Zone | Y Range (px) | Dimensions | Owner |
| :--- | :--- | :--- | :--- |
| **Top Status Header** | `Y = 0 .. 55` | `1080 × 56` | `Mesosphere` kernel status HUD (`HORIZON 20.0.1 \| NVDRV`, live `qlaunch` PC/LR) |
| **Nintendo Switch 16:9 Viewport** | `Y = 56 .. 663` | `1080 × 608` | `nvservices` (`BlitSurfaceToViewport` deswizzling `1280 × 720` Tegra Block-Linear surfaces) |
| **Live Kernel & Service Console** | `Y = 672 .. 2399` | `1080 × 1728` | `Mesosphere` `ScreenConsolePrint` + bottom virtual touch zones (`Y >= 1200`) |

---

## 5. UFS Partition Safety Map (Samsung Galaxy S20 FE 5G)

| Symlink | Block Device | Role | Flash Policy |
| :--- | :--- | :--- | :--- |
| `/dev/block/by-name/boot` | `/dev/block/sda23` | Active kernel + ramdisk + DTB (`boot.img`, header v2, 4096-byte pages) | **ONLY** partition flashed by this project. Always verified via `readlink -f`, flashed with dynamic block count, and validated with byte-for-byte SHA-256 readback. |
| `/dev/block/by-name/recovery` | `/dev/block/sda24` | TWRP Custom Recovery | **NEVER TOUCHED.** Preserving `sda24` guarantees instant recovery and safe iteration on real hardware. |
