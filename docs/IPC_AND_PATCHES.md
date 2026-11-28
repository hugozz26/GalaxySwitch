# IPC Restructuring (`sm_tipc_server`), Native ZT7650 Touch Driver & `qlaunch` Patches

> [!NOTE]
> Technical documentation of the Horizon OS userspace bring-up on Snapdragon 865 (`SM8250`): how `sm` handles unimplemented Switch services without deadlocking, how the physical Zinitix `ZT7650` touchscreen and `pl:u` shared font server work inside `nvservices`, and the binary patches that unlock retail `qlaunch` (`0100000000001000`).

---

## 1. `sm_tipc_server` 8-Worker Stub Architecture

Retail Horizon OS sysmodules and `qlaunch` connect to dozens of Switch-specific hardware services (`aud:a`, `audren:u`, `nifm:s`, `pctl`, `acc:su`, `friend:u`, `psm`, `ldn:m`, `nfc:sys`, `erpt:c`, `time:*`, etc.) that do not exist natively on SM8250. Returning `ServiceNotFound` causes immediate aborts; blocking causes deadlocks.

`Atmosphere/stratosphere/sm/source/sm_tipc_server.cpp` (`#if defined(ATMOSPHERE_BOARD_QUALCOMM_SM8250)`) solves this with a scalable, non-blocking **multi-worker dummy service pool**:

- **8 Dedicated Worker Threads (`NumDummyWorkers = 8`)**: Each worker handles up to **`MaxSessionsPerWorker = 62`** sessions plus 1 wake event (`63 <= 64`, strictly respecting `svc::ArgumentHandleCountMax`), providing capacity for **496 concurrent stub sessions**.
- **CMIF & Domain Session Emulation (`DummySession`)**: Tracks `is_domain`, `next_obj_id`, and per-object `(depth, tag)` tables for up to 64 domain objects per session so `ConvertCurrentObjectToDomain`, sub-object creation, and domain closes behave cleanly.
- **Command-Aware Reply Classifier (`ClassifyStubCommand`)**: Inspects `(service_name, depth, cmd_id, tag)` and returns the exact reply shape expected by Horizon OS clients:
  - `PlainOk` (status 0)
  - `SubObject` (allocates a child session or domain object ID)
  - `CopyEvent1` / `CopyEvent2` (returns valid `KEvent` readable handles from `g_dummy_event_r`)
  - `SubObjectAndCopyEvent1`
  - `CopyTimeSharedMem` (returns `g_time_shmem_handle` backed by a live `SharedMemory` with UTC/Gregorian calendar conversion via `PosixToCalendarUtc`).

---

## 2. Native Zinitix `ZT7650` Touchscreen Driver & `pl:u` Shared Font Server

Both the native HID/touch subsystem and the `pl:u` shared font service live inside `nvservices` (`nvservices_hid.cpp` + `nvservices_main.cpp`).

### Dedicated Core 1 Thread (`VBlankThreadFunc`)
`nvservices:Main` runs on **Core 3** (priority 30) executing heavy GPU rasterization. To ensure GPU work never starves VSync or touch input, `nvservices_main.cpp` spawns `VBlankThreadFunc` at **priority 28 on dedicated Core 1**, running at 60 Hz (`SleepThread(16ms)` -> `SignalVBlankEvent()` -> `hid::Tick60Hz()`).

### Bit-Bang Open-Drain I2C over SM8250 North TLMM
Rather than relying on Qualcomm's GENI firmware/SE DMA engine, `nvservices_hid.cpp` drives the Samsung S20 FE **Zinitix `ZT7650`** touch controller (7-bit I2C address `0x20`) directly over North TLMM (`0x0F900000`) using open-drain bit-banged I2C:

1. **Power-On & Bus Recovery (`InitSm8250Touch`)**:
   - Enables 3.0V AVDD on **GPIO 92** (`tsp_ldo_en`), floats **GPIO 12 (SDA)** and **GPIO 13 (SCL)** with pull-ups, sleeps 100 ms, and clocks 9 SCL recovery pulses + STOP.
   - Reads `ZT_CHECKSUM_RESULT` (`0x012C`). If not already `0x55AA`, executes the ZT7650 power sequence (`0xC000 -> 0xCC00 -> 0xC004 -> 0xC002 -> 0xC001`, 150 ms firmware-on delay) and verifies `0x55AA`.
   - Runs `mini_init_touch()` (`0x0000` SW reset, `0x0010 = 0x0000` touch point mode, 10× `0x0003` clear INT status).
2. **60 Hz Polling & Coordinate Mapping (`Tick60Hz`)**:
   - Checks **GPIO 15 (`TSP_INT_N`)**; when low (`0`), reads 16 bytes from `ZT_POINT_STATUS_REG` (`0x0200`) and clears the interrupt (`0x0003`).
   - Maps AMOLED portrait coordinates (`0..1079`, `Y = 56..663`) to Switch `1280 × 720`:
     - `sw_x = (px * 1280) / 1080`
     - `sw_y = ((py - 56) * 720) / 608`
   - Maps lower-screen touches (`Y >= 1200`) to virtual Handheld `npad` buttons (`RIGHT` on left half, `A` on right half).
3. **Seqlock LIFO & 200 ms Tap Retention**:
   - Writes `HidSharedMemory` (`touchscreen.lifo` and `npad` Handheld/No1 LIFOs) at full 60 Hz with consecutive `sampling_number` and even/odd seqlock fencing (`__ATOMIC_RELEASE`).
   - Holds each `PRESS` for at least **12 ticks (~200 ms)** (`s_touch_hold_ticks`) before emitting `HidTouchAttribute_End` (`bit 1`) so `qlaunch` never misses quick taps between software-rendered frames.

### `pl:u` Shared Font Server
- Registers `"pl:u"` (`Role_PlU`) in `nvservices_hid.cpp` and `nvservices.json`, backed by a **512 KB (`0x80000`) `SharedMemory`** holding an embedded TrueType font (`nvservices_font_ttf.inc`).
- Implements `cmd 0..4` (`RequestLoad`, `GetLoadState = 1`, `GetSize`, `GetSharedMemoryAddressOffset = 0`, `GetSharedMemoryNativeHandle`) and **both `cmd 5` and HOS 20.0.1 `cmd 6`** (`GetSharedFontInOrderOfPriority`).
- Returns **`count = 2`** (`Standard = 0` and `NintendoExtended = 3`) rather than all 6 font slots so FreeType2 stays well within `qlaunch`'s `RootHeap` budget.

---

## 3. Retail `qlaunch` Reverse Engineering & Binary Patches (`scripts/patch_qlaunch.py`)

Retail `qlaunch` (`0100000000001000`, HOS 20.0.1) is patched locally from the user's own extracted firmware (`main.orig` -> LZ4 decompress `.text`/`.data` -> verify exact original opcodes -> patch -> recompress NSO0 + pack `exefs.nsp`).

| Offset (`.text`) | Original -> Patch | Purpose |
| :--- | :--- | :--- |
| `0x2e0b04..0x2e1420` (15 gates) | `cbnz` -> `nop` | Prevents `qlaunch` from aborting on stubbed `ISystemAppletProxy` / `am` initialization checks so it proceeds into the Home Menu display pipeline (`0x2e1078`). |
| `0x2e1284` | `ldr x8, [x0]` -> `cbz x0, #0x2e12bc` | Guards a null `out_ptr` dereference and resumes cleanly at mutex setup. |
| `0x5b5a4` | `bl ...` -> `b 0x5b620` | Skips pre-flight null proxy checks and jumps directly to the Home Menu UI runner (`blr x19`). |
| `0x5a130`, `0x5a170`, `0x5a1b0` | prologue -> `ret` | Stubs focus/method setters that would dereference unimplemented AM proxy objects. |
| `0x2285f0`, `0x20ff38`, `0x20fe24` | `mov w0, wzr; ret` / `nop` | Disables fatal `nn::fs::detail::IsAbortNeeded` aborts on optional files while keeping real `nn::fs::MountRom` (`rom:/`) active. |
| `0x227340`, `0x225910` | `mov w0, wzr; ret` | Stubs `MountSystemSaveData` / `CreateSystemSaveData` to return success (`0`). |
| `0xfae90` | `mov w1, #0x1100000` -> `mov w1, #0x80000` | Matches `nn::pl`'s `SharedMemory` map size to our 512 KB `pl:u` font buffer while keeping real FreeType2, `TextureCache`, and `LibMessageStudio` 100% enabled. |
| `0x9ef618` | `csel x8, x9, x8, eq` -> `mov x8, x9` | Forces `StRoot::enter` to always select `StSa` (`+0x5c0`, Home Menu) instead of `StStarter`. |
| `0x9e6e44` | `tbnz w8, #0, 0x9e6e80` -> `b 0x9e6e80` | **OOBE / Starter Bypass**: Prevents `AppletSequenceManager` from entering `StPrepareStarter` (`+0x4ac0`) and launching `starter` (`0100000000001012`), which otherwise held the `"WaitAppletSequence"` (`0xc2d7917b`) input lock forever. Unlocks interactive Home Menu and System Settings. |
