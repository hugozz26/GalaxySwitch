/*
 * nvservices_hid.cpp
 * Qualcomm Snapdragon 865 (SM8250) Native HID & HID:SYS Translation Layer
 * Horizon OS 20.0.1 Port for Samsung Galaxy S20 FE 5G
 */

#include <stratosphere.hpp>
#include "nvservices_hid.hpp"
#include "nvservices_font_ttf.inc"

namespace ams::nvservices::hid {

    namespace {

        static_assert(sizeof(::HidSharedMemory) == 0x40000, "HidSharedMemory must be 0x40000 bytes");
        constexpr size_t PlSharedFontMemSize = 0x80000; /* 512 KB for unified Verdana + retail FontNintendoExtended TTF */
        static_assert(sizeof(g_shared_font_ttf) <= PlSharedFontMemSize, "Unified font exceeds PlSharedFontMemSize");

        enum SessionRole : u8 {
            Role_None           = 0,
            Role_HidRoot        = 1,
            Role_AppletResource = 2,
            Role_SubObject      = 3,
            Role_HidSys         = 4,
            Role_HidDbg         = 5,
            Role_PlU            = 6,
        };

        struct HidSessionState {
            os::NativeHandle handle;
            SessionRole      role;
            bool             is_domain;
            u32              next_obj_id;
            u8               domain_roles[64];

            void Reset(os::NativeHandle h, SessionRole r) {
                this->handle      = h;
                this->role        = r;
                this->is_domain   = false;
                this->next_obj_id = 2;
                std::memset(this->domain_roles, 0, sizeof(this->domain_roles));
                this->domain_roles[1] = static_cast<u8>(r);
            }
        };

        os::SharedMemoryType g_hid_shmem = {};
        ::HidSharedMemory   *g_shmem_ptr = nullptr;
        os::NativeHandle     g_shmem_handle = os::InvalidNativeHandle;

        os::SharedMemoryType g_pl_shmem = {};
        u8                  *g_pl_shmem_ptr = nullptr;
        os::NativeHandle     g_pl_shmem_handle = os::InvalidNativeHandle;

        os::NativeHandle     g_dummy_event_w = os::InvalidNativeHandle;
        os::NativeHandle     g_dummy_event_r = os::InvalidNativeHandle;

        os::NativeHandle     g_hid_port    = os::InvalidNativeHandle;
        os::NativeHandle     g_hidsys_port = os::InvalidNativeHandle;
        os::NativeHandle     g_hiddbg_port = os::InvalidNativeHandle;
        os::NativeHandle     g_plu_port    = os::InvalidNativeHandle;

        alignas(os::ThreadStackAlignment) u8 g_hid_thread_stack[0x6000];
        alignas(os::ThreadStackAlignment) u8 g_hidsys_thread_stack[0x6000];
        os::ThreadType g_hid_thread;
        os::ThreadType g_hidsys_thread;

        alignas(16) u8 g_hid_pointer_buf[0x2000];
        alignas(16) u8 g_hidsys_pointer_buf[0x2000];

        u64 g_tick_sample = 1;
        void HidLog(const char *fmt, ...);

        /* SM8250 Open-Drain Bit-Bang I2C on NORTH GPIO 12 (SDA) & GPIO 13 (SCL) -> Zinitix ZT7650 (0x20) */
        volatile u32 *g_geni_i2c    = nullptr;
        volatile u32 *g_tlmm_north  = nullptr;
        bool          g_touch_ready = false;
        u32           g_touch_logs  = 0;
        u32           g_t_rev = 0, g_t_ios = 0;
        u32           g_t_g92 = 0, g_t_g36 = 0, g_t_g37 = 0, g_t_g15 = 0, g_t_scl = 0, g_t_err = 0;
        u16           g_t_chip = 0;

        static inline void I2cDelayUs(u32 us) {
            const u32 iters = us * 200U;
            for (u32 k = 0; k < iters; ++k) {
                __asm__ __volatile__("nop" ::: "memory");
            }
        }

        /* Open-drain GPIO helpers on NORTH TLMM (GPIO 12 = SDA, GPIO 13 = SCL) */
        static inline void BbSdaHigh() {
            g_tlmm_north[(12U * 0x1000U + 0x0U) / 4U] = 3U; /* input + pull-up (float HIGH) */
            __asm__ __volatile__("dsb sy" ::: "memory");
        }
        static inline void BbSdaLow() {
            g_tlmm_north[(12U * 0x1000U + 0x4U) / 4U] = 0U; /* out = 0 */
            g_tlmm_north[(12U * 0x1000U + 0x0U) / 4U] = (1U << 9) | (1U << 6) | 3U; /* OE=1, 4mA, pull-up */
            __asm__ __volatile__("dsb sy" ::: "memory");
        }
        static inline bool BbSdaRead() {
            return (g_tlmm_north[(12U * 0x1000U + 0x4U) / 4U] & 1U) != 0;
        }
        static inline void BbSclHigh() {
            g_tlmm_north[(13U * 0x1000U + 0x0U) / 4U] = 3U; /* input + pull-up (float HIGH) */
            __asm__ __volatile__("dsb sy" ::: "memory");
            /* Support I2C clock stretching up to 500us */
            for (u32 i = 0; i < 200; ++i) {
                if ((g_tlmm_north[(13U * 0x1000U + 0x4U) / 4U] & 1U) != 0) break;
                I2cDelayUs(2);
            }
        }
        static inline void BbSclLow() {
            g_tlmm_north[(13U * 0x1000U + 0x4U) / 4U] = 0U; /* out = 0 */
            g_tlmm_north[(13U * 0x1000U + 0x0U) / 4U] = (1U << 9) | (1U << 6) | 3U; /* OE=1, 4mA, pull-up */
            __asm__ __volatile__("dsb sy" ::: "memory");
        }

        static inline void BbStart() {
            BbSdaHigh();
            BbSclHigh();
            I2cDelayUs(5);
            BbSdaLow();
            I2cDelayUs(5);
            BbSclLow();
            I2cDelayUs(5);
        }
        static inline void BbStop() {
            BbSdaLow();
            I2cDelayUs(5);
            BbSclHigh();
            I2cDelayUs(5);
            BbSdaHigh();
            I2cDelayUs(5);
        }
        static bool BbWriteByte(u8 byte) {
            for (int b = 7; b >= 0; --b) {
                if ((byte >> b) & 1U) BbSdaHigh(); else BbSdaLow();
                I2cDelayUs(3);
                BbSclHigh();
                I2cDelayUs(5);
                BbSclLow();
                I2cDelayUs(2);
            }
            BbSdaHigh(); /* release SDA for ACK */
            I2cDelayUs(3);
            BbSclHigh();
            I2cDelayUs(5);
            const bool ack = !BbSdaRead();
            BbSclLow();
            I2cDelayUs(3);
            return ack;
        }
        static u8 BbReadByte(bool send_ack) {
            u8 val = 0;
            BbSdaHigh();
            for (int b = 7; b >= 0; --b) {
                I2cDelayUs(3);
                BbSclHigh();
                I2cDelayUs(5);
                if (BbSdaRead()) val |= static_cast<u8>(1U << b);
                BbSclLow();
                I2cDelayUs(2);
            }
            if (send_ack) BbSdaLow(); else BbSdaHigh();
            I2cDelayUs(3);
            BbSclHigh();
            I2cDelayUs(5);
            BbSclLow();
            BbSdaHigh();
            I2cDelayUs(3);
            return val;
        }

        bool GeniI2cTransfer(u8 slave, const u8 *tx, u32 tx_len, u8 *rx, u32 rx_len) {
            if (!g_tlmm_north) return false;
            if (tx && tx_len > 0) {
                BbStart();
                if (!BbWriteByte(static_cast<u8>((slave << 1) | 0U))) {
                    BbStop();
                    return false;
                }
                for (u32 i = 0; i < tx_len; ++i) {
                    if (!BbWriteByte(tx[i])) {
                        BbStop();
                        return false;
                    }
                }
                if (!rx || rx_len == 0) {
                    BbStop();
                    return true;
                }
            }
            if (rx && rx_len > 0) {
                BbStart(); /* Repeated START if tx was sent, else START */
                if (!BbWriteByte(static_cast<u8>((slave << 1) | 1U))) {
                    BbStop();
                    return false;
                }
                for (u32 i = 0; i < rx_len; ++i) {
                    rx[i] = BbReadByte((i + 1U) < rx_len);
                }
                BbStop();
            }
            return true;
        }

        static bool ZinitixWriteCmd(u16 reg) {
            const u8 pkt[2] = { static_cast<u8>(reg & 0xFFU), static_cast<u8>((reg >> 8) & 0xFFU) };
            return GeniI2cTransfer(0x20, pkt, 2, nullptr, 0);
        }

        static bool ZinitixWriteU16(u16 reg, u16 val) {
            const u8 pkt[4] = {
                static_cast<u8>(reg & 0xFFU), static_cast<u8>((reg >> 8) & 0xFFU),
                static_cast<u8>(val & 0xFFU), static_cast<u8>((val >> 8) & 0xFFU),
            };
            return GeniI2cTransfer(0x20, pkt, 4, nullptr, 0);
        }

        static bool ZinitixReadU16(u16 reg, u16 *out) {
            const u8 tx[2] = { static_cast<u8>(reg & 0xFFU), static_cast<u8>((reg >> 8) & 0xFFU) };
            u8 rx[2] = {};
            if (!GeniI2cTransfer(0x20, tx, 2, rx, 2)) return false;
            *out = static_cast<u16>(rx[0]) | (static_cast<u16>(rx[1]) << 8);
            return true;
        }

        void InitSm8250Touch() {
            const uintptr_t i2c_va = dd::QueryIoMapping(0x00994000ULL, 0x4000ULL);
            if (i2c_va != 0) {
                g_geni_i2c = reinterpret_cast<volatile u32 *>(i2c_va);
                g_t_rev = g_geni_i2c[0x064 / 4]; /* GENI_IF_DISABLE_RO (bit 0 = FIFO_IF_DISABLE) */
            }

            const uintptr_t tlmm_n_va = dd::QueryIoMapping(0x0F900000ULL, 0x100000ULL);
            if (tlmm_n_va == 0) return;
            g_tlmm_north = reinterpret_cast<volatile u32 *>(tlmm_n_va);
            g_t_g92 = g_tlmm_north[(92U * 0x1000U + 0x0U) / 4U];

            /* 1. Power ON Zinitix ZT7650 3.0V AVDD: NORTH GPIO 92 (tsp_ldo_en, active-high) */
            g_tlmm_north[(92U * 0x1000U + 0x0U) / 4U] = (1U << 9);
            g_tlmm_north[(92U * 0x1000U + 0x4U) / 4U] = (1U << 1);
            /* 2. Release SDA (GPIO 12) & SCL (GPIO 13) as open-drain GPIO with pull-up */
            BbSdaHigh();
            BbSclHigh();
            svc::SleepThread(100000000LL); /* 100ms power-up settle */

            /* 3. I2C bus recovery (9 SCL clocks + STOP) */
            for (int i = 0; i < 9; ++i) {
                BbSclLow(); I2cDelayUs(5);
                BbSclHigh(); I2cDelayUs(5);
            }
            BbStop();

            g_t_g36 = g_tlmm_north[(12U * 0x1000U + 0x0U) / 4U];
            g_t_g37 = g_tlmm_north[(13U * 0x1000U + 0x0U) / 4U];
            g_t_g15 = ((g_tlmm_north[(12U * 0x1000U + 0x4U) / 4U] & 1U) << 2)
                    | ((g_tlmm_north[(13U * 0x1000U + 0x4U) / 4U] & 1U) << 1)
                    |  (g_tlmm_north[(15U * 0x1000U + 0x4U) / 4U] & 1U);

            /* 4. Zinitix ZT7650 power_sequence() + mini_init_touch() on slave 0x20 */
            u16 chip_code = 0, checksum = 0;
            ZinitixReadU16(0x012C, &checksum); /* ZT_CHECKSUM_RESULT (0x55AA = already booted) */
            bool ack20 = (checksum == 0x55AAU);
            if (!ack20) {
                ack20 = ZinitixWriteU16(0xC000, 0x0001);
                if (ack20) {
                    I2cDelayUs(50);
                    ZinitixReadU16(0xCC00, &chip_code);
                    ZinitixWriteCmd(0xC004);           /* VCMD_INTN_CLR */
                    I2cDelayUs(50);
                    ZinitixWriteU16(0xC002, 0x0001);   /* VCMD_NVM_INIT */
                    svc::SleepThread(2000000LL);
                    ZinitixWriteU16(0xC001, 0x0001);   /* VCMD_NVM_PROG_START */
                    svc::SleepThread(150000000LL);     /* 150ms FIRMWARE_ON_DELAY */
                    ZinitixReadU16(0x012C, &checksum); /* ZT_CHECKSUM_RESULT */
                }
            }
            if (ack20) {
                /* mini_init_touch() from Samsung S20 FE zt7650 driver */
                ZinitixWriteCmd(0x0000);               /* ZT_SWRESET_CMD */
                svc::SleepThread(10000000LL);
                ZinitixWriteU16(0x0010, 0x0000);       /* ZT_TOUCH_MODE = TOUCH_POINT_MODE (0) */
                for (int c = 0; c < 10; ++c) {
                    ZinitixWriteCmd(0x0003);           /* ZT_CLEAR_INT_STATUS_CMD */
                    I2cDelayUs(20);
                }
                g_t_chip = chip_code ? chip_code : checksum;
                g_t_scl  = checksum;
                g_t_err  = 0U;
                g_touch_ready = true;
            } else {
                /* Scan all 7-bit I2C addresses (0x08..0x77) to see what responds on GPIO 12/13 */
                u32 found = 0;
                for (u8 addr = 0x08; addr <= 0x77; ++addr) {
                    BbStart();
                    const bool ok = BbWriteByte(static_cast<u8>((addr << 1) | 0U));
                    BbStop();
                    if (ok) {
                        found = (found << 8) | addr;
                    }
                }
                g_t_err = found ? found : 0xDEAD0020U;
            }
            g_t_ios = ((g_tlmm_north[(12U * 0x1000U + 0x4U) / 4U] & 1U) << 1)
                    |  (g_tlmm_north[(13U * 0x1000U + 0x4U) / 4U] & 1U);
            HidLog("[TOUCH] bb_i2c ok=%d chip=%04x err=%08x ios=%u\n",
                   g_touch_ready ? 1 : 0, g_t_chip, g_t_err, g_t_ios);
        }

        /* Bitmask to log each distinct command ID at most once per service */
        u64 g_seen_hid_cmds[32]    = {};
        u64 g_seen_hidsys_cmds[32] = {};
        u32 g_shmem_get_cnt        = 0;

        void HidLog(const char *fmt, ...) {
            char buf[160];
            std::va_list vl;
            va_start(vl, fmt);
            util::VSNPrintf(buf, sizeof(buf), fmt, vl);
            va_end(vl);
            (void)svc::OutputDebugString(buf, std::strlen(buf));
        }

        template <typename LifoType>
        void InitLifo17(LifoType &lifo) {
            lifo.header.unused       = 0;
            lifo.header.buffer_count = 17;
            lifo.header.tail         = 0;
            lifo.header.count        = 1;
            lifo.storage[0].sampling_number = 2; /* Even seqlock (bit 0 == 0) */
        }

        void InitializeHidSharedMemoryContents(::HidSharedMemory *shm) {
            std::memset(shm, 0, sizeof(::HidSharedMemory));

            /* Initialize all top-level 17-entry Lifo ring headers so client SDKs never divide by 0 */
            InitLifo17(shm->debug_pad.lifo);
            shm->debug_pad.lifo.storage[0].state.sampling_number = 1;

            InitLifo17(shm->touchscreen.lifo);
            shm->touchscreen.lifo.storage[0].state.sampling_number = 1;
            shm->touchscreen.lifo.storage[0].state.count           = 0;

            InitLifo17(shm->mouse.lifo);
            shm->mouse.lifo.storage[0].state.sampling_number = 1;

            InitLifo17(shm->keyboard.lifo);
            shm->keyboard.lifo.storage[0].state.sampling_number = 1;

            InitLifo17(shm->digitizer.lifo);
            InitLifo17(shm->home_button.lifo);
            shm->home_button.lifo.storage[0].state.sampling_number = 1;

            InitLifo17(shm->sleep_button.lifo);
            shm->sleep_button.lifo.storage[0].state.sampling_number = 1;

            InitLifo17(shm->capture_button.lifo);
            shm->capture_button.lifo.storage[0].state.sampling_number = 1;

            InitLifo17(shm->gesture.lifo);
            shm->gesture.lifo.storage[0].state.sampling_number = 1;

            /* Initialize all 10 Npad entries (No1..No8 = 0..7, Handheld = 8, Other = 9) */
            for (size_t i = 0; i < 10; ++i) {
                auto &st = shm->npad.entries[i].internal_state;
                st.style_set              = 0;
                st.joy_assignment_mode    = HidNpadJoyAssignmentMode_Dual;
                st.full_key_color.attribute = HidColorAttribute_NoController;
                st.joy_color.attribute      = HidColorAttribute_NoController;

                InitLifo17(st.full_key_lifo);
                InitLifo17(st.handheld_lifo);
                InitLifo17(st.joy_dual_lifo);
                InitLifo17(st.joy_left_lifo);
                InitLifo17(st.joy_right_lifo);
                InitLifo17(st.palma_lifo);
                InitLifo17(st.system_ext_lifo);
                InitLifo17(st.gc_trigger_lifo);

                InitLifo17(st.full_key_six_axis_sensor_lifo);
                InitLifo17(st.handheld_six_axis_sensor_lifo);
                InitLifo17(st.joy_dual_left_six_axis_sensor_lifo);
                InitLifo17(st.joy_dual_right_six_axis_sensor_lifo);
                InitLifo17(st.joy_left_six_axis_sensor_lifo);
                InitLifo17(st.joy_right_six_axis_sensor_lifo);
            }

            /* Populate Npad index 8 (Handheld = 0x20) AND index 0 (No1 = 0x0) with NpadSystem (0x40000000) */
            const u32 conn_attr = HidNpadAttribute_IsConnected |
                                  HidNpadAttribute_IsWired |
                                  HidNpadAttribute_IsLeftConnected |
                                  HidNpadAttribute_IsLeftWired |
                                  HidNpadAttribute_IsRightConnected |
                                  HidNpadAttribute_IsRightWired;
            {
                auto &hh = shm->npad.entries[8].internal_state;
                hh.style_set           = HidNpadStyleTag_NpadHandheld | HidNpadStyleTag_NpadSystemExt | HidNpadStyleTag_NpadSystem;
                hh.joy_assignment_mode = HidNpadJoyAssignmentMode_Dual;

                hh.full_key_color.attribute     = HidColorAttribute_Ok;
                hh.full_key_color.full_key.main = 0xFF2D2D2DU;
                hh.full_key_color.full_key.sub  = 0xFFE6E6E6U;

                hh.joy_color.attribute  = HidColorAttribute_Ok;
                hh.joy_color.left.main  = 0xFFE6BD00U; /* Neon Blue */
                hh.joy_color.left.sub   = 0xFF1E1E1EU;
                hh.joy_color.right.main = 0xFF283CFFU; /* Neon Red */
                hh.joy_color.right.sub  = 0xFF1E1E1EU;

                hh.device_type = HidDeviceTypeBits_HandheldLeft | HidDeviceTypeBits_HandheldRight;

                hh.system_properties.is_charging                      = 0x7;
                hh.system_properties.is_powered                       = 0x7;
                hh.system_properties.is_abxy_button_oriented          = 1;
                hh.system_properties.is_plus_available                = 1;
                hh.system_properties.is_minus_available               = 1;
                hh.system_properties.is_directional_buttons_available = 1;

                hh.battery_level[0] = 4;
                hh.battery_level[1] = 4;
                hh.battery_level[2] = 4;

                hh.applet_footer_ui_attribute = 0;
                hh.applet_footer_ui_type      = HidAppletFooterUiType_HandheldJoyConLeftJoyConRight;

                hh.handheld_lifo.storage[0].sampling_number       = 2; /* Even seqlock */
                hh.handheld_lifo.storage[0].state.sampling_number = 1;
                hh.handheld_lifo.storage[0].state.buttons         = 0;
                hh.handheld_lifo.storage[0].state.attributes      = conn_attr;

                hh.system_ext_lifo.storage[0].sampling_number       = 2; /* Even seqlock */
                hh.system_ext_lifo.storage[0].state.sampling_number = 1;
                hh.system_ext_lifo.storage[0].state.buttons         = 0;
                hh.system_ext_lifo.storage[0].state.attributes      = conn_attr;

                auto &six = hh.handheld_six_axis_sensor_lifo.storage[0];
                six.sampling_number                     = 2; /* Even seqlock */
                six.state.sampling_number               = 1;
                six.state.attributes                    = HidSixAxisSensorAttribute_IsConnected;
                six.state.acceleration.z                = 1.0f;
                six.state.direction.direction[0][0]     = 1.0f;
                six.state.direction.direction[1][1]     = 1.0f;
                six.state.direction.direction[2][2]     = 1.0f;
            }
            {
                auto &p1 = shm->npad.entries[0].internal_state;
                p1.style_set           = HidNpadStyleTag_NpadFullKey | HidNpadStyleTag_NpadSystemExt | HidNpadStyleTag_NpadSystem;
                p1.joy_assignment_mode = HidNpadJoyAssignmentMode_Dual;
                p1.full_key_color.attribute     = HidColorAttribute_Ok;
                p1.full_key_color.full_key.main = 0xFF2D2D2DU;
                p1.full_key_color.full_key.sub  = 0xFFE6E6E6U;
                p1.device_type = HidDeviceTypeBits_FullKey;
                p1.system_properties.is_charging                      = 0x7;
                p1.system_properties.is_powered                       = 0x7;
                p1.system_properties.is_abxy_button_oriented          = 1;
                p1.system_properties.is_plus_available                = 1;
                p1.system_properties.is_minus_available               = 1;
                p1.system_properties.is_directional_buttons_available = 1;
                p1.battery_level[0] = 4;
                p1.battery_level[1] = 4;
                p1.battery_level[2] = 4;
                p1.applet_footer_ui_type = HidAppletFooterUiType_SwitchProController;
                p1.full_key_lifo.storage[0].sampling_number       = 2;
                p1.full_key_lifo.storage[0].state.sampling_number = 1;
                p1.full_key_lifo.storage[0].state.attributes      = conn_attr;
                p1.system_ext_lifo.storage[0].sampling_number       = 2;
                p1.system_ext_lifo.storage[0].state.sampling_number = 1;
                p1.system_ext_lifo.storage[0].state.attributes      = conn_attr;
            }

            shm->console_six_axis_sensor.sampling_number                 = 1;
            shm->console_six_axis_sensor.is_seven_six_axis_sensor_at_rest = 1;

            __atomic_thread_fence(__ATOMIC_SEQ_CST);
        }

        void MarkAndLogFirstCmd(SessionRole role, u32 cmd_id) {
            if (cmd_id >= 2048) {
                return;
            }
            u64 *table = (role == Role_HidSys) ? g_seen_hidsys_cmds : g_seen_hid_cmds;
            const u32 word = cmd_id >> 6;
            const u64 mask = 1ULL << (cmd_id & 63);
            if ((table[word] & mask) == 0) {
                table[word] |= mask;
                const char *tag = (role == Role_HidSys) ? "HIDSYS" :
                                  (role == Role_AppletResource) ? "HID:AR" :
                                  (role == Role_HidDbg) ? "HIDDBG" : "HID";
                HidLog("[%s] cmd=%u OK\n", tag, cmd_id);
            }
        }

        void WriteCmifPlainOk(u32 *msg, bool is_domain, u8 **out_scalars_ptr) {
            std::memset(msg, 0, 0x100);
            msg[0] = 0;
            msg[1] = 20; /* 20 words payload */
            if (is_domain) {
                msg[4]  = 0;          /* CmifDomainOutHeader.num_out_objects = 0 */
                msg[8]  = 0x4F434653; /* 'SFCO' */
                msg[10] = 0;          /* ResultSuccess */
                if (out_scalars_ptr) *out_scalars_ptr = reinterpret_cast<u8 *>(&msg[12]);
            } else {
                msg[4]  = 0x4F434653; /* 'SFCO' */
                msg[6]  = 0;          /* ResultSuccess */
                if (out_scalars_ptr) *out_scalars_ptr = reinterpret_cast<u8 *>(&msg[8]);
            }
        }

        void WriteCmifCopyHandleOk(u32 *msg, bool is_domain, os::NativeHandle copy_h) {
            std::memset(msg, 0, 0x100);
            msg[0] = 0;
            msg[1] = 0x80000014U; /* has_special_header = 1, 20 words */
            msg[2] = (1U << 1);   /* num_copy_handles = 1 */
            msg[3] = copy_h;
            /* Offset 0x10 (msg[4]) is 16-byte aligned */
            if (is_domain) {
                msg[4]  = 0;          /* num_out_objects = 0 */
                msg[8]  = 0x4F434653; /* 'SFCO' */
                msg[10] = 0;          /* ResultSuccess */
            } else {
                msg[4]  = 0x4F434653; /* 'SFCO' */
                msg[6]  = 0;          /* ResultSuccess */
            }
        }

        void WriteCmifSubObjectOk(u32 *msg, HidSessionState &sess, SessionRole sub_role,
                                  HidSessionState *sessions, s32 &num_sessions, s32 max_sessions) {
            if (sess.is_domain) {
                u32 obj_id = sess.next_obj_id++;
                if (sess.next_obj_id >= 64) {
                    sess.next_obj_id = 2;
                }
                sess.domain_roles[obj_id & 63] = static_cast<u8>(sub_role);

                std::memset(msg, 0, 0x100);
                msg[0]  = 0;
                msg[1]  = 16;
                msg[4]  = 1;          /* CmifDomainOutHeader.num_out_objects = 1 */
                msg[8]  = 0x4F434653; /* 'SFCO' */
                msg[10] = 0;          /* ResultSuccess */
                msg[12] = obj_id;     /* Out DomainObjectId */
            } else {
                os::NativeHandle s_srv = os::InvalidNativeHandle;
                os::NativeHandle s_cli = os::InvalidNativeHandle;
                if (R_SUCCEEDED(svc::CreateSession(std::addressof(s_srv), std::addressof(s_cli), false, 0))) {
                    if (num_sessions < max_sessions) {
                        sessions[num_sessions++].Reset(s_srv, sub_role);
                    } else {
                        (void)svc::CloseHandle(s_srv);
                    }
                }
                std::memset(msg, 0, 0x100);
                msg[0] = 0;
                msg[1] = 0x80000010U; /* has_special_header = 1, 16 words */
                msg[2] = (1U << 5);   /* num_move_handles = 1 */
                msg[3] = s_cli;
                msg[4] = 0x4F434653;  /* 'SFCO' */
                msg[6] = 0;           /* ResultSuccess */
            }
        }

        /* Returns true if a reply should be sent, false if session was closed (HIPC Close) */
        bool HandleHidIpcMessage(u32 *msg, HidSessionState &sess,
                                 HidSessionState *sessions, s32 &num_sessions, s32 max_sessions) {
            const u32 req_type  = msg[0] & 0xFFFFU;
            const bool has_sphdr = (msg[1] & 0x80000000U) != 0;

            /* Parse special header and close any incoming handles sent by the client to avoid handle leaks */
            const u8 * const base = reinterpret_cast<const u8 *>(msg);
            const u8 *ptr = base + 8;
            if (has_sphdr) {
                const u32 sphdr = *reinterpret_cast<const u32 *>(ptr);
                ptr += 4;
                if ((sphdr & 1U) != 0) {
                    ptr += 8; /* PID */
                }
                const u32 num_copy = (sphdr >> 1) & 0xFU;
                const u32 num_move = (sphdr >> 5) & 0xFU;
                const u32 *in_handles = reinterpret_cast<const u32 *>(ptr);
                for (u32 i = 0; i < num_copy + num_move; ++i) {
                    if (in_handles[i] != 0) {
                        (void)svc::CloseHandle(in_handles[i]);
                    }
                }
                ptr += (num_copy + num_move) * 4;
            }

            /* HIPC Close Session request: close session without sending reply */
            if (req_type == 2) {
                return false;
            }

            const u32 num_send_statics = (msg[0] >> 16) & 0xFU;
            const u32 num_send_buffers = (msg[0] >> 20) & 0xFU;
            const u32 num_recv_buffers = (msg[0] >> 24) & 0xFU;
            const u32 num_exch_buffers = (msg[0] >> 28) & 0xFU;
            const u8 * const recv_desc_base = ptr + num_send_statics * 8 + num_send_buffers * 12;
            ptr += num_send_statics * 8 + (num_send_buffers + num_recv_buffers + num_exch_buffers) * 12;

            const intptr_t data_offset = (ptr - base + 15) & ~15;
            const u32 *data = reinterpret_cast<const u32 *>(base + data_offset);

            /* 1. CMIF Control Commands (req_type == 5 or ControlWithContext req_type == 7) */
            if (req_type == 5 || req_type == 7) {
                const u32 ctrl_cmd = (data[0] == 0x49434653U) ? data[2] : 0;
                if (ctrl_cmd == 0) {
                    /* ConvertCurrentObjectToDomain */
                    sess.is_domain = true;
                    sess.domain_roles[1] = static_cast<u8>(sess.role);
                    u8 *out_s = nullptr;
                    WriteCmifPlainOk(msg, false, std::addressof(out_s));
                    *reinterpret_cast<u32 *>(out_s) = 1; /* Domain Object ID 1 */
                } else if (ctrl_cmd == 2 || ctrl_cmd == 4) {
                    /* CloneCurrentObject / CloneCurrentObjectEx */
                    os::NativeHandle s_srv = os::InvalidNativeHandle;
                    os::NativeHandle s_cli = os::InvalidNativeHandle;
                    if (R_SUCCEEDED(svc::CreateSession(std::addressof(s_srv), std::addressof(s_cli), false, 0))) {
                        if (num_sessions < max_sessions) {
                            HidSessionState &cloned = sessions[num_sessions++];
                            cloned = sess;
                            cloned.handle = s_srv;
                        } else {
                            (void)svc::CloseHandle(s_srv);
                        }
                    }
                    std::memset(msg, 0, 0x100);
                    msg[0] = 0;
                    msg[1] = 0x80000010U;
                    msg[2] = (1U << 5);
                    msg[3] = s_cli;
                    msg[4] = 0x4F434653;
                    msg[6] = 0;
                } else if (ctrl_cmd == 3) {
                    /* QueryPointerBufferSize */
                    u8 *out_s = nullptr;
                    WriteCmifPlainOk(msg, false, std::addressof(out_s));
                    *reinterpret_cast<u32 *>(out_s) = 0x2000;
                } else {
                    WriteCmifPlainOk(msg, false, nullptr);
                }
                return true;
            }

            /* 2. TIPC Fallback (req_type >= 16) */
            if (req_type >= 16) {
                const u32 tipc_cmd = req_type - 16;
                MarkAndLogFirstCmd(sess.role, tipc_cmd);
                std::memset(msg, 0, 0x80);
                msg[0] = req_type;
                msg[1] = 4;
                msg[2] = 0; /* ResultSuccess */
                return true;
            }

            /* 3. Domain vs Non-Domain CMIF Request (req_type == 4) */
            SessionRole active_role = sess.role;
            u32 cmd_id = 0;
            const bool is_dom_msg = sess.is_domain || (data[4] == 0x49434653U) || ((data[0] & 0xFFU) == 2 && data[0] != 0x49434653U);
            if (is_dom_msg) {
                sess.is_domain = true;
                const u32 dom_cmd_type = data[0] & 0xFFU;
                const u32 obj_id       = data[1];
                if (dom_cmd_type == 2) {
                    /* Domain CloseObject */
                    sess.domain_roles[obj_id & 63] = Role_None;
                    WriteCmifPlainOk(msg, true, nullptr);
                    return true;
                }
                const u8 stored_role = sess.domain_roles[obj_id & 63];
                if (stored_role != Role_None) {
                    active_role = static_cast<SessionRole>(stored_role);
                }
                cmd_id = data[6];
            } else {
                cmd_id = data[2];
            }

            MarkAndLogFirstCmd(active_role, cmd_id);

            /* 4. Dispatch by Interface Role */
            if (active_role == Role_AppletResource) {
                if (cmd_id == 0) {
                    /* IAppletResource::GetSharedMemoryHandle -> 256 KB HidSharedMemory CopyHandle */
                    ++g_shmem_get_cnt;
                    WriteCmifCopyHandleOk(msg, is_dom_msg, g_shmem_handle);
                    return true;
                }
                WriteCmifPlainOk(msg, is_dom_msg, nullptr);
                return true;
            }

            if (active_role == Role_HidRoot) {
                switch (cmd_id) {
                    case 0: /* CreateAppletResource */
                        WriteCmifSubObjectOk(msg, sess, Role_AppletResource, sessions, num_sessions, max_sessions);
                        return true;
                    case 203: /* CreateActiveVibrationDeviceList */
                        WriteCmifSubObjectOk(msg, sess, Role_SubObject, sessions, num_sessions, max_sessions);
                        return true;
                    case 40:  /* Acquire*EventHandle (HOS 20.0.1) */
                    case 58:
                    case 62:
                    case 65:
                    case 106: /* AcquireNpadStyleSetUpdateEventHandle */
                    case 502: /* AcquirePalmaOperationCompleteEvent */
                        WriteCmifCopyHandleOk(msg, is_dom_msg, g_dummy_event_r);
                        return true;
                    default: {
                        u8 *out_s = nullptr;
                        WriteCmifPlainOk(msg, is_dom_msg, std::addressof(out_s));
                        if (cmd_id == 101) {
                            /* GetSupportedNpadStyleSet */
                            *reinterpret_cast<u32 *>(out_s) = HidNpadStyleSet_NpadStandard | HidNpadStyleTag_NpadSystemExt | HidNpadStyleTag_NpadSystem;
                        } else if (cmd_id == 108) {
                            /* GetPlayerLedPattern */
                            *reinterpret_cast<u64 *>(out_s) = 1ULL;
                        } else if (cmd_id == 200) {
                            /* GetVibrationDeviceInfo: LinearResonantActuator (1), Left (1) */
                            reinterpret_cast<u32 *>(out_s)[0] = 1;
                            reinterpret_cast<u32 *>(out_s)[1] = 1;
                        } else if (cmd_id == 205 || cmd_id == 211) {
                            /* IsVibrationPermitted / IsVibrationDeviceMounted */
                            out_s[0] = 1;
                        } else if (cmd_id == 405) {
                            /* GetNpadInterfaceType -> Rail (2) */
                            out_s[0] = HidNpadInterfaceType_Rail;
                        } else if (cmd_id == 1001) {
                            /* GetNpadCommunicationMode -> Default (3) */
                            *reinterpret_cast<u32 *>(out_s) = HidNpadCommunicationMode_Default;
                        }
                        return true;
                    }
                }
            }

            if (active_role == Role_HidSys) {
                switch (cmd_id) {
                    case 1100: /* GetHidbusSystemServiceObject -> nn::hidbus::IHidbusSystemServer */
                        WriteCmifSubObjectOk(msg, sess, Role_SubObject, sessions, num_sessions, max_sessions);
                        return true;
                    case 101:  /* AcquireHomeButtonEventHandle */
                    case 121:  /* AcquireSleepButtonEventHandle */
                    case 141:  /* AcquireCaptureButtonEventHandle */
                    case 161:  /* AcquirePlatformConfigEvent */
                    case 210:  /* HOS 20.0.1 HidSys Event Handles */
                    case 212:
                    case 230:
                    case 323:  /* AcquireNpadSystemExtStyleUpdateEvent */
                    case 334:
                    case 540:
                    case 542:
                    case 544:
                    case 546:
                    case 702:  /* AcquireUniquePadConnectionEventHandle */
                    case 711:
                    case 751:  /* AcquireJoyDetachOnBluetoothOffEventHandle */
                    case 800:  /* AcquireMcuFwUpdateEventHandle */
                    case 1009:
                    case 1322:
                    case 1324:
                    case 1491:
                        WriteCmifCopyHandleOk(msg, is_dom_msg, g_dummy_event_r);
                        return true;
                    default: {
                        u8 *out_s = nullptr;
                        WriteCmifPlainOk(msg, is_dom_msg, std::addressof(out_s));
                        if (cmd_id == 306) {
                            /* GetLastActiveNpad -> HidNpadIdType_Handheld (0x20) */
                            *reinterpret_cast<u32 *>(out_s) = HidNpadIdType_Handheld;
                        } else if (cmd_id == 310) {
                            /* GetSupportedNpadStyleSetOfCallerApplet */
                            *reinterpret_cast<u32 *>(out_s) = HidNpadStyleSet_NpadStandard | HidNpadStyleTag_NpadSystemExt | HidNpadStyleTag_NpadSystem;
                        } else if (cmd_id == 316) {
                            /* GetNpadInterfaceType -> Rail */
                            out_s[0] = HidNpadInterfaceType_Rail;
                        } else if (cmd_id == 317) {
                            /* GetNpadLeftRightInterfaceType -> Rail, Rail */
                            out_s[0] = HidNpadInterfaceType_Rail;
                            out_s[1] = HidNpadInterfaceType_Rail;
                        } else if (cmd_id == 318 || cmd_id == 523 || cmd_id == 524 || cmd_id == 525) {
                            /* HasBattery / IsJoyConRailEnabled / IsHandheldHidsEnabled / IsJoyConAttachedOnAllRail */
                            out_s[0] = 1;
                        } else if (cmd_id == 319) {
                            /* HasLeftRightBattery */
                            out_s[0] = 1;
                            out_s[1] = 1;
                        } else if (cmd_id == 1153) {
                            /* GetTouchScreenDefaultConfiguration -> Finger (1) */
                            out_s[0] = HidTouchScreenModeForNx_Finger;
                        }
                        return true;
                    }
                }
            }

            if (active_role == Role_HidDbg && cmd_id == 228) {
                /* hiddbgAcquireOperationEventHandle */
                WriteCmifCopyHandleOk(msg, is_dom_msg, g_dummy_event_r);
                return true;
            }

            if (active_role == Role_PlU) {
                static u32 s_plu_logs = 0;
                const u32 font_type = is_dom_msg ? data[8] : data[4];
                if (s_plu_logs < 12) {
                    ++s_plu_logs;
                    HidLog("[PL:U] cmd=%u type=%u recv=%u\n", cmd_id, font_type, num_recv_buffers);
                }
                const u32 font_sz = static_cast<u32>(sizeof(g_shared_font_ttf));
                switch (cmd_id) {
                    case 0: /* RequestLoad */
                        WriteCmifPlainOk(msg, is_dom_msg, nullptr);
                        return true;
                    case 1: { /* GetLoadState -> 1 (Loaded) */
                        u8 *out_s = nullptr;
                        WriteCmifPlainOk(msg, is_dom_msg, std::addressof(out_s));
                        *reinterpret_cast<u32 *>(out_s) = 1U;
                        return true;
                    }
                    case 2: { /* GetSize(SharedFontType) */
                        u8 *out_s = nullptr;
                        WriteCmifPlainOk(msg, is_dom_msg, std::addressof(out_s));
                        *reinterpret_cast<u32 *>(out_s) = font_sz;
                        return true;
                    }
                    case 3: { /* GetSharedMemoryAddressOffset(SharedFontType) */
                        u8 *out_s = nullptr;
                        WriteCmifPlainOk(msg, is_dom_msg, std::addressof(out_s));
                        *reinterpret_cast<u32 *>(out_s) = 0U;
                        return true;
                    }
                    case 4: /* GetSharedMemoryNativeHandle */
                        WriteCmifCopyHandleOk(msg, is_dom_msg, g_pl_shmem_handle);
                        return true;
                    case 5:
                    case 6: { /* GetSharedFontInOrderOfPriority (cmd 5 on legacy HOS, cmd 6 on HOS 20.0.1) */
                        auto write_recv_u32s = [&](u32 bidx, const u32 *vals, u32 n) {
                            if (bidx >= num_recv_buffers) return;
                            const u32 *d = reinterpret_cast<const u32 *>(recv_desc_base + bidx * 12);
                            const u64 bsz = static_cast<u64>(d[0]) | (static_cast<u64>((d[2] >> 24) & 0xFU) << 32);
                            const u64 baddr = static_cast<u64>(d[1])
                                            | (static_cast<u64>((d[2] >> 28) & 0xFU) << 32)
                                            | (static_cast<u64>((d[2] >> 2) & 0x3FU) << 36);
                            if (baddr != 0 && bsz >= 4) {
                                const u32 cnt = std::min<u32>(n, static_cast<u32>(bsz / 4));
                                std::memcpy(reinterpret_cast<void *>(static_cast<uintptr_t>(baddr)), vals, cnt * sizeof(u32));
                            }
                        };
                        const u32 types[2]   = { 0U, 5U }; /* Unified TTF covers both Standard + NintendoExtended */
                        const u32 offsets[2] = { 0U, 0U };
                        const u32 sizes[2]   = { font_sz, font_sz };
                        write_recv_u32s(0, types, 2);
                        write_recv_u32s(1, offsets, 2);
                        write_recv_u32s(2, sizes, 2);
                        u8 *out_s = nullptr;
                        WriteCmifPlainOk(msg, is_dom_msg, std::addressof(out_s));
                        out_s[0] = 1; /* loaded = true */
                        *reinterpret_cast<u32 *>(out_s + 4) = 2U; /* count = 2 (Standard + NintendoExt) */
                        return true;
                    }
                    default:
                        WriteCmifPlainOk(msg, is_dom_msg, nullptr);
                        return true;
                }
            }

            WriteCmifPlainOk(msg, is_dom_msg, nullptr);
            return true;
        }

        void RunPortWorkerLoop(const os::NativeHandle *ports, const SessionRole *port_roles, s32 num_ports,
                               u8 *pointer_buf, s32 max_accept) {
            constexpr s32 MaxWorkerSessions = 60; /* num_ports (<=2) + 60 <= 62 <= 64 */
            HidSessionState sessions[MaxWorkerSessions] = {};
            s32 num_sessions = 0;

            while (true) {
                os::NativeHandle wait_handles[64];
                s32 wait_count = 0;
                const bool listen_ports = (num_sessions < max_accept);
                if (listen_ports) {
                    for (s32 p = 0; p < num_ports; ++p) {
                        wait_handles[wait_count++] = ports[p];
                    }
                }
                for (s32 i = 0; i < num_sessions; ++i) {
                    wait_handles[wait_count++] = sessions[i].handle;
                }
                if (wait_count == 0) {
                    os::SleepThread(TimeSpan::FromMilliSeconds(10));
                    continue;
                }

                s32 idx = -1;
                Result rc = svc::WaitSynchronization(std::addressof(idx), wait_handles, wait_count, -1);
                if (R_FAILED(rc)) {
                    os::SleepThread(TimeSpan::FromMilliSeconds(1));
                    continue;
                }

                if (listen_ports && idx < num_ports) {
                    os::NativeHandle new_sess = os::InvalidNativeHandle;
                    if (R_SUCCEEDED(svc::AcceptSession(std::addressof(new_sess), ports[idx]))) {
                        if (num_sessions < MaxWorkerSessions) {
                            sessions[num_sessions++].Reset(new_sess, port_roles[idx]);
                        } else {
                            (void)svc::CloseHandle(new_sess);
                        }
                    }
                } else {
                    const s32 sess_idx = listen_ports ? (idx - num_ports) : idx;
                    os::NativeHandle sess_h = sessions[sess_idx].handle;

                    void *tls_buf = svc::ipc::GetMessageBuffer();
                    hipcMakeRequestInline(tls_buf,
                        .type = 0,
                        .num_recv_statics = HIPC_AUTO_RECV_STATIC,
                    ).recv_list[0] = hipcMakeRecvStatic(pointer_buf, 0x2000);

                    s32 dummy_idx = -1;
                    rc = svc::ReplyAndReceive(std::addressof(dummy_idx), std::addressof(sess_h), 1, os::InvalidNativeHandle, 0);
                    if (R_SUCCEEDED(rc)) {
                        u32 *msg = reinterpret_cast<u32 *>(svc::ipc::GetMessageBuffer());
                        const bool should_reply = HandleHidIpcMessage(msg, sessions[sess_idx], sessions, num_sessions, MaxWorkerSessions);
                        if (should_reply) {
                            (void)svc::ReplyAndReceive(std::addressof(dummy_idx), nullptr, 0, sess_h, 0);
                        } else {
                            (void)svc::CloseHandle(sess_h);
                            sessions[sess_idx] = sessions[--num_sessions];
                        }
                    } else if (svc::ResultSessionClosed::Includes(rc)) {
                        (void)svc::CloseHandle(sess_h);
                        sessions[sess_idx] = sessions[--num_sessions];
                    }
                }
            }
        }

        void HidServerThreadFunc(void *) {
            os::SetThreadNamePointer(os::GetCurrentThread(), "nvservices:hid");
            const os::NativeHandle ports[1] = { g_hid_port };
            const SessionRole roles[1]      = { Role_HidRoot };
            RunPortWorkerLoop(ports, roles, 1, g_hid_pointer_buf, 48);
        }

        void HidSysServerThreadFunc(void *) {
            os::SetThreadNamePointer(os::GetCurrentThread(), "nvservices:hidsys");
            const os::NativeHandle ports[3] = { g_hidsys_port, g_hiddbg_port, g_plu_port };
            const SessionRole roles[3]      = { Role_HidSys, Role_HidDbg, Role_PlU };
            RunPortWorkerLoop(ports, roles, 3, g_hidsys_pointer_buf, 52);
        }

    }

    void InitializeAndStart() {
        /* 1. Allocate & map 0x40000-byte HidSharedMemory */
        R_ABORT_UNLESS(os::CreateSharedMemory(std::addressof(g_hid_shmem), sizeof(::HidSharedMemory),
                                              os::MemoryPermission_ReadWrite, os::MemoryPermission_ReadOnly));
        g_shmem_ptr = static_cast<::HidSharedMemory *>(os::MapSharedMemory(std::addressof(g_hid_shmem), os::MemoryPermission_ReadWrite));
        AMS_ABORT_UNLESS(g_shmem_ptr != nullptr);
        g_shmem_handle = os::GetSharedMemoryHandle(std::addressof(g_hid_shmem));

        InitializeHidSharedMemoryContents(g_shmem_ptr);

        /* 1b. Allocate & map 512 KB pl:u SharedFont SharedMemory with embedded Verdana TTF */
        R_ABORT_UNLESS(os::CreateSharedMemory(std::addressof(g_pl_shmem), PlSharedFontMemSize,
                                              os::MemoryPermission_ReadWrite, os::MemoryPermission_ReadOnly));
        g_pl_shmem_ptr = static_cast<u8 *>(os::MapSharedMemory(std::addressof(g_pl_shmem), os::MemoryPermission_ReadWrite));
        AMS_ABORT_UNLESS(g_pl_shmem_ptr != nullptr);
        g_pl_shmem_handle = os::GetSharedMemoryHandle(std::addressof(g_pl_shmem));
        std::memset(g_pl_shmem_ptr, 0, PlSharedFontMemSize);
        std::memcpy(g_pl_shmem_ptr, g_shared_font_ttf, sizeof(g_shared_font_ttf));

        /* 2. Create unsignaled KEvent for HID & HID:SYS Acquire*EventHandle calls */
        R_ABORT_UNLESS(svc::CreateEvent(std::addressof(g_dummy_event_w), std::addressof(g_dummy_event_r)));

        /* 3. Register hid, hid:sys, hid:dbg, and pl:u with SM */
        R_ABORT_UNLESS(sm::RegisterService(std::addressof(g_hid_port),    sm::ServiceName::Encode("hid"),     32, false));
        R_ABORT_UNLESS(sm::RegisterService(std::addressof(g_hidsys_port), sm::ServiceName::Encode("hid:sys"), 32, false));
        R_ABORT_UNLESS(sm::RegisterService(std::addressof(g_hiddbg_port), sm::ServiceName::Encode("hid:dbg"), 8,  false));
        R_ABORT_UNLESS(sm::RegisterService(std::addressof(g_plu_port),    sm::ServiceName::Encode("pl:u"),    16, false));

        /* 4. Start dedicated HID & HID:SYS responder threads */
        R_ABORT_UNLESS(os::CreateThread(std::addressof(g_hid_thread), HidServerThreadFunc, nullptr,
                                        g_hid_thread_stack, sizeof(g_hid_thread_stack), 29));
        os::StartThread(std::addressof(g_hid_thread));

        R_ABORT_UNLESS(os::CreateThread(std::addressof(g_hidsys_thread), HidSysServerThreadFunc, nullptr,
                                        g_hidsys_thread_stack, sizeof(g_hidsys_thread_stack), 29));
        os::StartThread(std::addressof(g_hidsys_thread));

        HidLog("[HID] SM8250 Native HID/HID:SYS Active (shmem=0x%x @ %p, Handheld Npad Connected)\n",
               g_shmem_handle, g_shmem_ptr);
    }

    void Tick60Hz() {
        if (g_shmem_ptr == nullptr) {
            return;
        }
        const u64 s = __atomic_add_fetch(std::addressof(g_tick_sample), 1, __ATOMIC_RELAXED);

        if (s == 120ULL) {
            HidLog("[TOUCH_PRE] s=%llu init...\n", static_cast<unsigned long long>(s));
            InitSm8250Touch();
            HidLog("[TOUCH_STAT] rev=%08x ios=%08x scl=%08x err=%08x chip=%04x ok=%d\n",
                   g_t_rev, g_t_ios, g_t_scl, g_t_err, g_t_chip, g_touch_ready ? 1 : 0);
        }
        if (s == 500ULL) {
            if (!g_touch_ready) {
                InitSm8250Touch();
            }
            HidLog("[TOUCH_OK] ready=%d chip=%04x err=%08x ios=%u\n",
                   g_touch_ready ? 1 : 0, g_t_chip, g_t_err, g_t_ios);
            HidLog("[HID_DIAG] shm=%u h0=%016llx h1=%016llx hs1=%016llx hs4=%016llx hs5=%016llx\n",
                   g_shmem_get_cnt,
                   static_cast<unsigned long long>(g_seen_hid_cmds[0]),
                   static_cast<unsigned long long>(g_seen_hid_cmds[1]),
                   static_cast<unsigned long long>(g_seen_hidsys_cmds[1]),
                   static_cast<unsigned long long>(g_seen_hidsys_cmds[4]),
                   static_cast<unsigned long long>(g_seen_hidsys_cmds[5]));
        }

        /* Poll Samsung S20 FE Zinitix ZT7650 (0x20, reg 0x0200) when NORTH GPIO 15 IRQ is low (0) */
        static bool s_touch_held       = false;
        static u32  s_touch_hold_ticks = 0;
        static u32  s_btn_hold_ticks   = 0;
        static u32  s_last_sw_x        = 0;
        static u32  s_last_sw_y        = 0;
        static u64  s_virt_btns        = 0;
        if (s_touch_hold_ticks > 0U) {
            --s_touch_hold_ticks;
        }
        if (s_btn_hold_ticks > 0U) {
            --s_btn_hold_ticks;
            if (s_btn_hold_ticks == 0U) {
                s_virt_btns = 0;
            }
        }
        if (g_touch_ready && g_tlmm_north) {
            const u32 irq15 = g_tlmm_north[(15U * 0x1000U + 0x4U) / 4U] & 1U;
            if (irq15 == 0U) {
                const u8 reg_pt[2] = { 0x00, 0x02 }; /* ZT_POINT_STATUS_REG = 0x0200 */
                u8 pt[16] = {};
                if (GeniI2cTransfer(0x20, reg_pt, 2, pt, 16)) {
                    ZinitixWriteCmd(0x0003); /* ZT_CLEAR_INT_STATUS_CMD */
                    const u8 eid = pt[0] & 0x03U;
                    const u8 tid = (pt[0] >> 2) & 0x0FU;
                    const u8 tst = (pt[0] >> 6) & 0x03U; /* 1=PRESS, 2=MOVE, 3=RELEASE */
                    if (eid == 0U && (tst == 1U || tst == 2U)) {
                        const u32 rx = (static_cast<u32>(pt[1]) << 4) | ((pt[3] >> 4) & 0x0FU);
                        const u32 ry = (static_cast<u32>(pt[2]) << 4) | (pt[3] & 0x0FU);
                        /* S20 FE ZT7650 coordinates match AMOLED directly: (0,0) top-left -> (1079,2399) bottom-right */
                        const u32 px = (rx < 1080U) ? rx : 1079U;
                        const u32 py = (ry < 2400U) ? ry : 2399U;
                        if (py >= 56U && py < 664U) {
                            s_last_sw_x        = (px * 1280U) / 1080U;
                            s_last_sw_y        = ((py - 56U) * 720U) / 608U;
                            s_touch_held       = true;
                            if (tst == 1U || s_touch_hold_ticks < 10U) {
                                s_touch_hold_ticks = 12U; /* Hold tap at least ~200ms so qlaunch never misses quick taps */
                            }
                            s_virt_btns        = 0;
                            if (g_touch_logs < 6U) {
                                ++g_touch_logs;
                                HidLog("[TOUCH_SW] st=%u id=%u scr=(%u,%u) -> sw=(%u,%u)\n",
                                       tst, tid, px, py, s_last_sw_x, s_last_sw_y);
                            }
                        } else if (py >= 2200U) {
                            s_touch_held     = false;
                            s_virt_btns      = (px < 540U) ? HidNpadButton_A : HidNpadButton_B;
                            s_btn_hold_ticks = 24U; /* Hold A/B ~400ms (> 297ms blit frame) so qlaunch never misses a tap */
                            static u32 s_btn_logs = 0;
                            if (tst == 1U && s_btn_logs < 24U) {
                                ++s_btn_logs;
                                HidLog("[TOUCH_BTN] scr=(%u,%u) btn=%s\n", px, py, (px < 540U) ? "A" : "B");
                            }
                        } else {
                            s_touch_held = false;
                        }
                    } else if (eid == 0U && tst == 3U) {
                        s_touch_held = false;
                    }
                }
            }
        }
        const bool has_touch = s_touch_held || (s_touch_hold_ticks > 0U);
        const u32  sw_x      = s_last_sw_x;
        const u32  sw_y      = s_last_sw_y;

        /* Advance TouchScreen Lifo at full 60Hz with consecutive sampling_number (even/odd AtomicStorage seqlock) */
        {
            static bool s_prev_touch = false;
            auto &ts = g_shmem_ptr->touchscreen.lifo;
            const u64 next = (ts.header.tail + 1) % 17;
            const u64 begin_seq = (ts.storage[next].sampling_number + 1ULL) | 1ULL;
            ts.storage[next].sampling_number = begin_seq;
            __atomic_thread_fence(__ATOMIC_RELEASE);
            ts.storage[next].state.sampling_number = s;
            if (has_touch) {
                ts.storage[next].state.count                  = 1;
                ts.storage[next].state.touches[0].delta_time  = 0;
                ts.storage[next].state.touches[0].attributes  = s_prev_touch ? 0U : 1U; /* Start on 1st frame */
                ts.storage[next].state.touches[0].finger_id   = 0;
                ts.storage[next].state.touches[0].x           = sw_x;
                ts.storage[next].state.touches[0].y           = sw_y;
                ts.storage[next].state.touches[0].diameter_x  = 24;
                ts.storage[next].state.touches[0].diameter_y  = 24;
                ts.storage[next].state.touches[0].rotation_angle = 0;
            } else if (s_prev_touch) {
                /* Emit 1-frame End (bit 1) touch release event */
                ts.storage[next].state.count                  = 1;
                ts.storage[next].state.touches[0].delta_time  = 0;
                ts.storage[next].state.touches[0].attributes  = 2U; /* HidTouchAttribute_End */
                ts.storage[next].state.touches[0].finger_id   = 0;
                ts.storage[next].state.touches[0].x           = sw_x;
                ts.storage[next].state.touches[0].y           = sw_y;
                ts.storage[next].state.touches[0].diameter_x  = 24;
                ts.storage[next].state.touches[0].diameter_y  = 24;
                ts.storage[next].state.touches[0].rotation_angle = 0;
            } else {
                ts.storage[next].state.count = 0;
            }
            s_prev_touch = has_touch;
            __atomic_thread_fence(__ATOMIC_RELEASE);
            ts.storage[next].sampling_number = begin_seq + 1ULL;
            __atomic_thread_fence(__ATOMIC_RELEASE);
            ts.header.tail = next;
            __atomic_thread_fence(__ATOMIC_RELEASE);
            if (ts.header.count < 17) {
                ts.header.count = ts.header.count + 1;
            }
            __atomic_thread_fence(__ATOMIC_RELEASE);
        }

        /* Advance Handheld Npad Lifo + SystemExt Lifo (connected Handheld Joy-Con Dual on rails) */
        {
            const u32 conn_attr = HidNpadAttribute_IsConnected |
                                  HidNpadAttribute_IsWired |
                                  HidNpadAttribute_IsLeftConnected |
                                  HidNpadAttribute_IsLeftWired |
                                  HidNpadAttribute_IsRightConnected |
                                  HidNpadAttribute_IsRightWired;

            auto advance_npad_lifo = [&](::HidNpadCommonLifo &lifo) {
                const u64 next = (lifo.header.tail + 1) % 17;
                const u64 begin_seq = (lifo.storage[next].sampling_number + 1ULL) | 1ULL;
                lifo.storage[next].sampling_number       = begin_seq;
                __atomic_thread_fence(__ATOMIC_RELEASE);
                lifo.storage[next].state.sampling_number = s;
                lifo.storage[next].state.buttons         = s_virt_btns;
                lifo.storage[next].state.analog_stick_l  = { 0, 0 };
                lifo.storage[next].state.analog_stick_r  = { 0, 0 };
                lifo.storage[next].state.attributes      = conn_attr;
                __atomic_thread_fence(__ATOMIC_RELEASE);
                lifo.storage[next].sampling_number       = begin_seq + 1ULL;
                __atomic_thread_fence(__ATOMIC_RELEASE);
                lifo.header.tail = next;
                __atomic_thread_fence(__ATOMIC_RELEASE);
                if (lifo.header.count < 17) {
                    lifo.header.count = lifo.header.count + 1;
                }
                __atomic_thread_fence(__ATOMIC_RELEASE);
            };
            advance_npad_lifo(g_shmem_ptr->npad.entries[8].internal_state.handheld_lifo);
            advance_npad_lifo(g_shmem_ptr->npad.entries[8].internal_state.system_ext_lifo);
            advance_npad_lifo(g_shmem_ptr->npad.entries[0].internal_state.full_key_lifo);
            advance_npad_lifo(g_shmem_ptr->npad.entries[0].internal_state.system_ext_lifo);
        }
    }

}
