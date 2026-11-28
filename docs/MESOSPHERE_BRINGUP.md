# Mesosphere EL1 Bring-Up on Qualcomm Snapdragon 865 (SM8250)

> [!NOTE]
> Technical chronicle of porting Atmosphère's `Mesosphere` EL1 microkernel from Nintendo Switch (`Tegra X1 / Erista / Mariko`) to bare-metal **Qualcomm Snapdragon 865 (`SM8250`)** on a Samsung Galaxy S20 FE 5G.

---

## 1. Boot Chain: Qualcomm ABL to `Mesosphere` EL1

Unlike a Nintendo Switch (which boots via `hekate` / `fusee` into `package2` / `kernel_ldr`), a retail Snapdragon 865 phone boots through Qualcomm's **Android Bootloader (ABL)**, which expects an Android `boot.img` (Header Version 2, 4096-byte pages) containing a Linux-compatible **ARM64 `Image`** header plus stock ramdisk and DTB.

```mermaid
flowchart TD
    ABL["Qualcomm ABL (Loads boot.img from /dev/block/sda23)"] --> HDR["ARM64 Image Header (wrap_kernel.py)"]
    HDR --> KLDR["Mesosphere kernel_ldr (LYT1 layout injected by build_mesosphere.py)"]
    KLDR --> KERN["Mesosphere EL1 Kernel (MMU + TTBR1 + GICv3 + SMP)"]
    KERN --> KIPS["Embedded KIPs: loader, sm, pm, boot, spl, fs"]
    KIPS --> ROMFS["loader.kip embedded stratosphere_core.romfs"]
    ROMFS --> SYS["nvservices + boot2 + retail qlaunch"]
```

### Build & Packaging Pipeline
1. **`build_mesosphere.py`** parses `kernel.elf` sections (`rx`, `ro`, `rw`, `bss`), injects the `LYT1` layout table into `kernel_ldr.bin`, and packs `kernel_ldr.bin`, `kernel.bin`, and the 6 core KIPs (`loader.kip`, `sm.kip`, `pm.kip`, `boot.kip`, `spl.kip`, `fs.kip`) into `mesosphere.bin`.
2. **`wrap_kernel.py`** prepends a valid 64-byte ARM64 Linux `Image` header so ABL jumps cleanly into `kernel_ldr` at EL1 with caches/MMU in a known state.
3. **`repack_and_zip.py --boot-only`** replaces only the kernel payload inside the user's stock `boot_stock.img` while preserving the stock SM8250 DTB and header v2 metadata, producing `out/horizon-mesosphere-boot.img`.

---

## 2. Early Visual Bring-Up: Debug Stripes & AMOLED Console

With no soldered UART access on a sealed retail phone, the pre-initialized AMOLED framebuffer at `0x9C000000` (`1080 × 2400` 32bpp BGRA) served as the sole bring-up oscilloscope:

- **Pre-MMU / Early-MMU Color Stripes (`DrawDebugStripe`)**: Located in `kern_k_memory_layout.board.qualcomm_sm8250.cpp`, `DrawDebugStripe(y, color)` resolves `KMemoryLayout::GetLinearVirtualAddress(0x9C000000)` (falling back to physical `0x9C000000` before TTBR1 is active) and paints 30-row horizontal bars (Yellow at `Y=1160`, Green at `Y=1170`, Cyan at `Y=1180`) to pinpoint exact boot progress before the console initializes.
- **AMOLED Screen Console (`kern_debug_log_impl.board.qualcomm_sm8250.cpp`)**: `KDebugLogImpl` maintains a 64 KB static RAM ring buffer (`s_log_buffer`) and forwards every `PutChar` / `svcOutputDebugString` to `debug::ScreenConsolePrint` in the lower region (`Y = 672..2399`), leaving `Y = 0..55` for the live HUD (`HORIZON 20.0.1 | NVDRV`, `qlaunch` PC/LR) and `Y = 56..663` exclusively for the `1080 × 608` Switch display viewport.

---

## 3. MMU, `TTBR1` Linear Mapping & Pool Partitions

The Switch's `Tegra X1` has 4 GB of RAM starting at `0x80000000` with no Qualcomm TrustZone carveouts. Porting `KMemoryLayout` to `SM8250` required three critical changes:

1. **Protecting Lower DRAM (`0x80000000..0x9C000000`)**: Marked `DramReservedEarly` so `Mesosphere` never touches TrustZone/QSEE/ABL memory regions or overwrites its own early page tables and stacks.
2. **Uncached Framebuffer Mapping (`0x9C000000`, 10 MB)**: Inserted with `KMemoryRegionAttr_LinearMapped | KMemoryRegionAttr_Uncached`. Without `Uncached`, CPU writes to the framebuffer sat in Kryo 585 L1/L2/L3 caches and never appeared on the AMOLED panel until evicted.
3. **High-DRAM Pool Partitioning (`0x9CA00000..0x180000000`)**: `SetupPoolPartitionMemoryRegions()` locates the high DRAM partition and inserts paired physical + linear-virtual regions for `ApplicationPool`, `AppletPool`, `SystemNonSecurePool`, `SystemPool`, and `PoolManagement` into both trees (`InsertPoolPartitionRegionIntoBothTrees`).

---

## 4. GICv3 Interrupt Controller Bring-Up

Nintendo Switch uses **GICv2** (MMIO CPU interface `GICC`), whereas Snapdragon 865 uses **GICv3** with **System Register Access (`ICC_*_EL1`)** and per-core **Redistributors (`GICR`)**. `kern_k_interrupt_controller.board.qualcomm_sm8250.cpp` implements full GICv3 support:

1. **Redistributor Wakeup**: Clears `ProcessorSleep` (`bit 1`) in `GICR_WAKER` and polls `ChildrenAsleep` (`bit 2`) until `0`.
2. **System Register Interface**: Enables `ICC_SRE_EL1.SRE` (`bit 0`), sets `ICC_PMR_EL1 = 0xFF` (unmask all priorities) and `ICC_BPR1_EL1 = 7`.
3. **Local SGIs & PPIs (`0..31`)**: Configures `IGROUPR0 = 0xFFFFFFFF` (Group 1 Non-Secure), clears active/pending states, sets priorities, and enables SGIs/PPIs in `ISENABLER0`.
4. **Distributor Preservation (`Core 0`)**: Rather than resetting `GICD_CTLR` (which would disturb ABL/EL3 secure routing), `Initialize(0)` performs `m_gicd->ctlr |= 0x33` to preserve ABL configuration while ensuring Group 1 and Affinity Routing (`ARE_NS`) are enabled.
5. **Post-MMU Re-binding (`UpdateVirtualAddresses`)**: Once `TTBR1` page tables activate, `UpdateVirtualAddresses()` re-resolves `m_gicd` (`0x17A00000`) and `m_gicr` (`0x17A60000`) from `KMemoryLayout::GetDeviceVirtualAddress()` so no stale physical pointers cause EL1 translation faults.
6. **Affinity Routing & IPIs**:
   - SPIs (`irq >= 32`) route via `GICD_IROUTER[irq - 32] = core_id` (`Aff0`).
   - Inter-Processor Interrupts (`SendInterProcessorInterrupt`) write directly to `ICC_SGI1R_EL1` (`(irq << 24) | (core_mask & 0xFFFF)` or `IRM = 1 << 40`).

---

## 5. Exception Handling, Null-Pointer Guards & IPC Diagnostics

During bring-up of retail sysmodules and `qlaunch`, EL0 data aborts (`EC = 0x24`, `FAR = 0x0`) were diagnosed directly on the AMOLED console via kernel exception banners showing `PC`, `LR`, `FAR`, `ESR`, `X0/X1`, and relative module offsets (`+0x...`). Key kernel-side fixes included:

- **Re-resolving device MMIO pointers after TTBR1 activation** (`UpdateVirtualAddresses` in `KInterruptController` and linear VA lookup in `DrawDebugStripe`) to eliminate early EL1 null/identity-map faults.
- **Exposing `IoPoolType_Mapping`** (`0x01D80000` UFS and `0x9C000000` framebuffer in `kern_k_io_pool.board.qualcomm_sm8250.inc`) so EL0 `nvservices` can map hardware MMIO and the AMOLED framebuffer safely via `dd::QueryIoMapping`.
- **Clean EL0 SVC/IPC tracing hooks** in `kern_svc_ipc.cpp` (used to identify missing services, stuck `WaitAppletSequence` locks, and `pl:u` command IDs on HOS 20.0.1, then cleaned up once `qlaunch` became interactive).
