/*
 * Copyright (c) Atmosphère-NX
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms and conditions of the GNU General Public License,
 * version 2, as published by the Free Software Foundation.
 *
 * This program is distributed in the hope it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License for
 * more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */
#include <stratosphere.hpp>
#include "sm_tipc_server.hpp"
#include "sm_user_service.hpp"
#include "sm_manager_service.hpp"
#include "sm_wait_list.hpp"
#include "impl/sm_service_manager.hpp"

namespace ams::sm {

    namespace {

        /* Server limit definitions. */
        enum PortIndex : size_t {
            PortIndex_Manager,
            PortIndex_User,
            PortIndex_Count,
        };

        constexpr inline size_t NumTipcPorts            = static_cast<size_t>(PortIndex_Count);
        constexpr inline size_t MaxSessionsManager      = 1;
        constexpr inline size_t MaxSessionsUser         = 0x50 + 8 - MaxSessionsManager;

        constexpr inline size_t MaxSessionsTotal   = MaxSessionsManager + MaxSessionsUser;


        static_assert(MaxSessionsTotal % NumTipcPorts == 0);

        /* Define port metadata. */
        using UserPortMeta         = tipc::PortMeta<MaxSessionsUser,    impl::IUserInterface,    UserService,    tipc::SlabAllocator>;
        using ManagerPortMeta      = tipc::PortMeta<MaxSessionsManager, impl::IManagerInterface, ManagerService, tipc::SingletonAllocator>;

        /* Define server manager global. */
        using ServerManager = tipc::ServerManager<ManagerPortMeta, UserPortMeta>;

        ServerManager g_server_manager;

        #if defined(ATMOSPHERE_BOARD_QUALCOMM_SM8250)
        constexpr size_t NumDummyWorkers      = 8;
        constexpr s32    MaxSessionsPerWorker = 62; /* 1 wake_event + 62 sessions = 63 <= 64 (ArgumentHandleCountMax) */
        constexpr s32    MaxInboxPerWorker    = 32;

        struct DummySession {
            os::NativeHandle handle;
            char             srv[9];
            u8               depth;
            u8               tag;
            bool             is_domain;
            u32              next_obj_id;
            u8               domain_depths[64];
            u8               domain_tags[64];

            void Init(os::NativeHandle h, const char *name_in, u8 d, u8 t = 0) {
                this->handle = h;
                std::memset(this->srv, 0, sizeof(this->srv));
                if (name_in != nullptr) {
                    std::memcpy(this->srv, name_in, 8);
                    this->srv[8] = '\0';
                }
                this->depth       = d;
                this->tag         = t;
                this->is_domain   = false;
                this->next_obj_id = 2;
                std::memset(this->domain_depths, 0, sizeof(this->domain_depths));
                std::memset(this->domain_tags,   0, sizeof(this->domain_tags));
                this->domain_depths[1] = d;
                this->domain_tags[1]   = t;
            }
        };

        struct DummyWorker {
            os::SdkMutex     mutex;
            os::NativeHandle wake_w;
            os::NativeHandle wake_r;
            s32              active_load;
            s32              inbox_count;
            DummySession     inbox[MaxInboxPerWorker];
        };

        constinit DummyWorker g_dummy_workers[NumDummyWorkers] = {};
        os::ThreadType g_dummy_threads[NumDummyWorkers];
        alignas(os::ThreadStackAlignment) u8 g_dummy_thread_stacks[NumDummyWorkers][0x3000];
        alignas(16) u8 g_dummy_pointer_buffers[NumDummyWorkers][0x1000];
        os::NativeHandle g_dummy_event_w = os::InvalidNativeHandle;
        os::NativeHandle g_dummy_event_r = os::InvalidNativeHandle;
        os::SharedMemoryType g_time_shmem        = {};
        os::NativeHandle     g_time_shmem_handle = os::InvalidNativeHandle;
        u32 g_rr_worker = 0;

        enum class StubReplyKind : u8 {
            PlainOk                = 0,
            SubObject              = 1,
            CopyEvent1             = 2,
            CopyEvent2             = 3,
            SubObjectAndCopyEvent1 = 4,
            CopyTimeSharedMem      = 5,
        };

        bool SrvStartsWith(const char *srv, const char *prefix) {
            return std::strncmp(srv, prefix, std::strlen(prefix)) == 0;
        }

        bool SrvEquals(const char *srv, const char *target) {
            return std::strcmp(srv, target) == 0;
        }

        void PosixToCalendarUtc(s64 posix, s16 &out_year, s8 &out_month, s8 &out_day,
                                s8 &out_hour, s8 &out_min, s8 &out_sec,
                                s32 &out_dow, s32 &out_yday) {
            /* Howard Hinnant civil-from-days algorithm over proleptic Gregorian calendar */
            s64 days = posix / 86400LL;
            s64 rem  = posix % 86400LL;
            if (rem < 0) { rem += 86400LL; --days; }
            out_hour = static_cast<s8>(rem / 3600LL);
            rem %= 3600LL;
            out_min  = static_cast<s8>(rem / 60LL);
            out_sec  = static_cast<s8>(rem % 60LL);

            s64 dow = (days + 4LL) % 7LL;
            if (dow < 0) dow += 7LL;
            out_dow = static_cast<s32>(dow);

            auto civil_to_days = [](s64 y, u32 m, u32 d) -> s64 {
                y -= (m <= 2U) ? 1LL : 0LL;
                const s64 era   = (y >= 0 ? y : y - 399LL) / 400LL;
                const u32 yoe   = static_cast<u32>(y - era * 400LL);
                const u32 adj_m = (m > 2U) ? (m - 3U) : (m + 9U);
                const u32 doy   = (153U * adj_m + 2U) / 5U + d - 1U;
                const u32 doe   = yoe * 365U + yoe / 4U - yoe / 100U + doy;
                return era * 146097LL + static_cast<s64>(doe) - 719468LL;
            };

            const s64 orig_days = days;
            days += 719468LL;
            const s64 era = (days >= 0 ? days : days - 146096LL) / 146097LL;
            const u32 doe = static_cast<u32>(days - era * 146097LL);
            const u32 yoe = (doe - doe / 1460U + doe / 36524U - doe / 146096U) / 365U;
            s64 y         = static_cast<s64>(yoe) + era * 400LL;
            const u32 doy = doe - (365U * yoe + yoe / 4U - yoe / 100U);
            const u32 mp  = (5U * doy + 2U) / 153U;
            const u32 d   = doy - (153U * mp + 2U) / 5U + 1U;
            const u32 m   = (mp < 10U) ? (mp + 3U) : (mp - 9U);
            y += (m <= 2U) ? 1LL : 0LL;

            out_year  = static_cast<s16>(y);
            out_month = static_cast<s8>(m);
            out_day   = static_cast<s8>(d);
            out_yday  = static_cast<s32>(orig_days - civil_to_days(y, 1U, 1U));
        }

        StubReplyKind ClassifyStubCommand(const char *srv, u8 depth, u32 cmd, u8 tag = 0) {
            /* 1. Audio services (aud:a, aud:d, audctl, audout:u, audren:u, audin:u) */
            if (SrvEquals(srv, "aud:a") || SrvEquals(srv, "aud:d") || SrvEquals(srv, "audctl")) {
                if (cmd == 5000) return StubReplyKind::SubObject;
                if (cmd == 6 || cmd == 34 || cmd == 10101) return StubReplyKind::CopyEvent1;
                return StubReplyKind::PlainOk;
            }
            if (SrvEquals(srv, "audout:u") || SrvEquals(srv, "audin:u")) {
                if (depth == 0 && (cmd == 1 || cmd == 3)) return StubReplyKind::SubObject;
                if (depth >= 1 && (cmd == 3 || cmd == 4)) return StubReplyKind::CopyEvent1;
                return StubReplyKind::PlainOk;
            }
            if (SrvEquals(srv, "audren:u")) {
                if (depth == 0 && (cmd == 0 || cmd == 2 || cmd == 3 || cmd == 4 || cmd == 5)) return StubReplyKind::SubObject;
                if (depth >= 1 && (cmd == 4 || cmd == 5 || cmd == 7 || cmd == 11 || cmd == 12 || cmd == 15 || cmd == 17)) return StubReplyKind::CopyEvent1;
                return StubReplyKind::PlainOk;
            }

            /* 2. Bluetooth (btm:sys explicitly separated; btm, btm:dbg, btm:u) */
            if (SrvEquals(srv, "btm:sys")) {
                if (depth == 0 && cmd == 0) return StubReplyKind::SubObject;
                if (depth == 1 && (cmd == 7 || cmd == 8 || cmd == 14 || cmd == 19)) return StubReplyKind::CopyEvent1;
                return StubReplyKind::PlainOk;
            }
            if (SrvStartsWith(srv, "btm")) {
                if (cmd == 2 || cmd == 7 || cmd == 8 || cmd == 14 || cmd == 18 || cmd == 19 || cmd == 23 ||
                    cmd == 34 || cmd == 40 || cmd == 45 || cmd == 52 || cmd == 60 || cmd == 69 ||
                    cmd == 100 || cmd == 111) {
                    return StubReplyKind::CopyEvent1;
                }
                return StubReplyKind::PlainOk;
            }

            /* 3. Network Interface Manager (nifm:u, nifm:s, nifm:a) */
            if (SrvStartsWith(srv, "nifm:")) {
                if (depth == 0 && (cmd == 4 || cmd == 5)) return StubReplyKind::SubObject;
                if (depth == 1 && (cmd == 1 || cmd == 2 || cmd == 4 || cmd == 14 || cmd == 48)) return StubReplyKind::SubObject;
                if (depth == 1 && cmd == 31) return StubReplyKind::CopyEvent1;
                if (depth >= 2 && cmd == 2) return StubReplyKind::CopyEvent2;
                if (depth >= 2 && cmd == 3) return StubReplyKind::CopyEvent1;
                return StubReplyKind::PlainOk;
            }

            /* 4. Local wireless (ldn:*, lp2p:*) */
            if (SrvStartsWith(srv, "ldn:") || SrvStartsWith(srv, "lp2p:")) {
                if (depth == 0 && (cmd == 0 || cmd == 1)) return StubReplyKind::SubObject;
                if (cmd == 100) return StubReplyKind::CopyEvent1;
                return StubReplyKind::PlainOk;
            }

            /* 5. BCAT (bcat:a, bcat:s, bcat:m, bcat:u) */
            if (SrvStartsWith(srv, "bcat:")) {
                if (depth == 0 && (cmd == 0 || cmd == 1 || cmd == 2)) return StubReplyKind::SubObject;
                if (depth == 1 && (cmd == 10100 || cmd == 10101 || cmd == 20100 || cmd == 20101 || cmd == 20300 || cmd == 20301)) return StubReplyKind::SubObject;
                if (depth >= 1 && cmd == 0) return StubReplyKind::CopyEvent1;
                return StubReplyKind::PlainOk;
            }

            /* 6. Friend & News (friend:*, news:*) */
            if (SrvStartsWith(srv, "friend:")) {
                if (depth == 0 && (cmd == 0 || cmd == 1 || cmd == 2 || cmd == 3 || cmd == 4)) return StubReplyKind::SubObject;
                if (depth == 1 && cmd == 31000) return StubReplyKind::SubObject;
                if (depth >= 1 && (cmd == 0 || cmd == 1)) return StubReplyKind::CopyEvent1;
                return StubReplyKind::PlainOk;
            }
            if (SrvStartsWith(srv, "news:")) {
                if (depth == 0 && (cmd == 0 || cmd == 1 || cmd == 2 || cmd == 3 || cmd == 4)) return StubReplyKind::SubObject;
                if (depth == 1 && cmd == 30500) return StubReplyKind::SubObject;
                if (depth >= 1 && (cmd == 0 || cmd == 1)) return StubReplyKind::CopyEvent1;
                return StubReplyKind::PlainOk;
            }

            /* 7. Capture & Game Recording (caps:*, grc:c, capmtp) */
            if (SrvStartsWith(srv, "caps:")) {
                if (depth == 0 && (cmd == 0 && SrvEquals(srv, "caps:su"))) return StubReplyKind::SubObject;
                if (depth == 0 && (cmd == 1 || cmd == 32 || cmd == 201 || cmd == 210 || cmd == 60001)) return StubReplyKind::SubObject;
                return StubReplyKind::PlainOk;
            }
            if (SrvStartsWith(srv, "grc:")) {
                if (depth == 0 && (cmd == 1 || cmd == 2 || cmd == 3 || cmd == 10 || cmd == 101 || cmd == 110)) return StubReplyKind::SubObject;
                if (cmd == 2 || cmd == 10 || cmd == 50 || cmd == 52 || cmd == 2048) return StubReplyKind::CopyEvent1;
                return StubReplyKind::PlainOk;
            }
            if (SrvStartsWith(srv, "capmtp")) {
                if (depth == 0 && cmd == 0) return StubReplyKind::SubObject;
                if (depth >= 1 && (cmd == 5 || cmd == 7)) return StubReplyKind::CopyEvent1;
                return StubReplyKind::PlainOk;
            }

            /* 8. Mii (mii:e, mii:u) */
            if (SrvStartsWith(srv, "mii:")) {
                if (depth == 0 && cmd == 0) return StubReplyKind::SubObject;
                return StubReplyKind::PlainOk;
            }

            /* 9. NFC / NFP (nfc:*, nfp:*) */
            if (SrvStartsWith(srv, "nfc:") || SrvStartsWith(srv, "nfp:")) {
                if (depth == 0 && (cmd == 0 || cmd == 1)) return StubReplyKind::SubObject;
                if (cmd == 17 || cmd == 18 || cmd == 20 || cmd == 21 || cmd == 23 ||
                    cmd == 400 || cmd == 407 || cmd == 411 || cmd == 412) {
                    return StubReplyKind::CopyEvent1;
                }
                return StubReplyKind::PlainOk;
            }

            /* 10. Play Log, Telemetry, Backlight, Error Report, OLSC, Account, Notification, Overlay, NPNS, SSL */
            if (SrvStartsWith(srv, "pdm:")) {
                if (depth == 0 && (cmd == 100 || cmd == 101)) return StubReplyKind::SubObject;
                return StubReplyKind::PlainOk;
            }
            if (SrvStartsWith(srv, "srepo:")) {
                if (cmd == 12010 || cmd == 20200) return StubReplyKind::CopyEvent1;
                return StubReplyKind::PlainOk;
            }
            if (SrvEquals(srv, "lbl")) {
                if (cmd == 1 || cmd == 2 || cmd == 3) return StubReplyKind::CopyEvent1;
                return StubReplyKind::PlainOk;
            }
            if (SrvStartsWith(srv, "erpt:")) {
                if (SrvEquals(srv, "erpt:r") && cmd == 1) return StubReplyKind::CopyEvent1;
                return StubReplyKind::PlainOk;
            }
            if (SrvStartsWith(srv, "olsc:")) {
                if (depth == 0 && (cmd == 0 || cmd == 1 || cmd == 2 || cmd == 30 || cmd == 104 || cmd == 203 ||
                                   (cmd >= 205 && cmd <= 208) || cmd == 302 || cmd == 900 || cmd == 1000 ||
                                   cmd == 1100 || (cmd >= 1120 && cmd <= 1123) || cmd == 10000)) {
                    return StubReplyKind::SubObject;
                }
                if (depth == 1 && (cmd == 5 || cmd == 7 || cmd == 8 || cmd == 9 || cmd == 10 || cmd == 11 ||
                                   cmd == 13 || cmd == 16 || cmd == 17 || cmd == 19 || cmd == 20 || cmd == 26 ||
                                   cmd == 27 || cmd == 29 || cmd == 30 || cmd == 800)) {
                    return StubReplyKind::SubObject;
                }
                if (depth >= 1 && (cmd == 0 || cmd == 3)) return StubReplyKind::CopyEvent1;
                return StubReplyKind::PlainOk;
            }
            if (SrvStartsWith(srv, "ins:") && cmd == 1) {
                return StubReplyKind::CopyEvent1;
            }
            if (SrvStartsWith(srv, "mig:") && cmd == 40) {
                return StubReplyKind::CopyEvent1;
            }
            if (SrvStartsWith(srv, "mnpp:") && (cmd == 1 || cmd == 2 || cmd == 3)) {
                return StubReplyKind::CopyEvent1;
            }
            if (SrvEquals(srv, "ns:su")) {
                if (depth == 0 && cmd == 9) return StubReplyKind::CopyEvent1;
                if (depth == 0 && (cmd == 1 || cmd == 16 || cmd == 17)) return StubReplyKind::SubObject;
                if (depth == 0 && (cmd == 2 || cmd == 5 || cmd == 22)) return StubReplyKind::SubObjectAndCopyEvent1;
                if (depth >= 1 && cmd == 0) return StubReplyKind::CopyEvent1;
                return StubReplyKind::PlainOk;
            }
            if (SrvEquals(srv, "ns:am2") || SrvEquals(srv, "ns:ec") || SrvEquals(srv, "ns:rid") ||
                SrvEquals(srv, "ns:rt")  || SrvEquals(srv, "ns:web") || SrvEquals(srv, "ns:ro")) {
                if (depth == 0 && (cmd >= 7988 && cmd <= 7999)) return StubReplyKind::SubObject;
                return StubReplyKind::PlainOk;
            }
            if (SrvEquals(srv, "ns:7996")) {
                if (depth == 1 && (cmd == 2 || cmd == 44 || cmd == 45 || cmd == 49 || cmd == 52 ||
                                   cmd == 300 || cmd == 505 || cmd == 511 || cmd == 518 ||
                                   cmd == 1508 || cmd == 3015 || cmd == 4022 || cmd == 4088)) {
                    return StubReplyKind::CopyEvent1;
                }
                if (depth == 1 && (cmd == 62 || cmd == 65 || cmd == 201 || cmd == 929 ||
                                   cmd == 2510 || cmd == 2511 || cmd == 4026 || cmd == 4027)) {
                    return StubReplyKind::SubObject;
                }
                if (depth == 1 && (cmd == 30 || cmd == 80 || cmd == 81 || cmd == 85 || cmd == 105 || cmd == 106 ||
                                   cmd == 402 || cmd == 412 || cmd == 422 || cmd == 424 || cmd == 425 || cmd == 427 ||
                                   cmd == 502 || cmd == 503 || cmd == 504 || cmd == 514 || cmd == 519 ||
                                   cmd == 703 || cmd == 705 || cmd == 802 || cmd == 928 || cmd == 934 ||
                                   cmd == 1000 || cmd == 1003 || cmd == 1901 || cmd == 1903 || cmd == 1904 ||
                                   cmd == 2351 || cmd == 2352 || cmd == 2356 || cmd == 2365 || cmd == 2366 || cmd == 2367 ||
                                   cmd == 3101 || (cmd >= 4006 && cmd <= 4013) || cmd == 4015 || cmd == 4017 ||
                                   (cmd >= 4019 && cmd <= 4021) || cmd == 4024 || cmd == 4025 ||
                                   (cmd >= 4028 && cmd <= 4031) || cmd == 4033 || cmd == 4035 ||
                                   (cmd >= 4037 && cmd <= 4045) || cmd == 4049 || cmd == 4051 || cmd == 4052 ||
                                   cmd == 4055 || cmd == 4056 || (cmd >= 4059 && cmd <= 4061) || cmd == 4065 ||
                                   (cmd >= 4068 && cmd <= 4071) || cmd == 4073 || (cmd >= 4075 && cmd <= 4081) ||
                                   cmd == 4083 || cmd == 4086 || cmd == 4087 || (cmd >= 4090 && cmd <= 4093) ||
                                   cmd == 4095 || cmd == 5000 || cmd == 5001)) {
                    return StubReplyKind::SubObjectAndCopyEvent1;
                }
                return StubReplyKind::PlainOk;
            }
            if (SrvEquals(srv, "ns:7988")) {
                if (depth == 1 && (cmd == 0 || cmd == 1 || cmd == 4 || cmd == 5 || cmd == 7 || cmd == 9 ||
                                   cmd == 10 || cmd == 16 || cmd == 17 || cmd == 25 || cmd == 28 || cmd == 30)) {
                    return StubReplyKind::SubObjectAndCopyEvent1;
                }
                return StubReplyKind::PlainOk;
            }
            if (SrvEquals(srv, "ns:7989")) {
                if (depth == 1 && (cmd == 11 || cmd == 13 || cmd == 16)) return StubReplyKind::SubObjectAndCopyEvent1;
                return StubReplyKind::PlainOk;
            }
            if (SrvEquals(srv, "ns:7992")) {
                if (depth == 1 && ((cmd <= 8) || cmd == 10 || cmd == 12)) return StubReplyKind::SubObjectAndCopyEvent1;
                return StubReplyKind::PlainOk;
            }
            if (SrvEquals(srv, "ns:7993")) {
                if (depth == 1 && cmd == 802) return StubReplyKind::SubObjectAndCopyEvent1;
                return StubReplyKind::PlainOk;
            }
            if (SrvEquals(srv, "ns:7997")) {
                if (depth == 1 && (cmd == 703 || cmd == 705)) return StubReplyKind::SubObjectAndCopyEvent1;
                return StubReplyKind::PlainOk;
            }
            if (SrvEquals(srv, "pctl") || SrvStartsWith(srv, "pctl:")) {
                if (depth == 0 && (cmd == 0 || cmd == 1)) return StubReplyKind::SubObject;
                if (depth >= 1 && (cmd == 1035 || cmd == 1036 || cmd == 1048 || cmd == 1049 ||
                                   cmd == 1061 || cmd == 1062 || cmd == 1063 || cmd == 1207 ||
                                   cmd == 1406 || cmd == 1432 || cmd == 1453 || cmd == 1454 ||
                                   cmd == 1455 || cmd == 1457 || cmd == 1473 || cmd == 1475 ||
                                   cmd == 2001 || cmd == 2003 || cmd == 2005 || cmd == 2007 ||
                                   cmd == 2009 || cmd == 2011 || cmd == 2013 || cmd == 2016 ||
                                   cmd == 2017 || cmd == 2021 || cmd == 3001)) {
                    return StubReplyKind::CopyEvent1;
                }
                return StubReplyKind::PlainOk;
            }
            if (SrvEquals(srv, "psm")) {
                if (depth == 0 && cmd == 7) return StubReplyKind::SubObject;
                if (depth == 0 && (cmd == 16 || cmd == 18)) return StubReplyKind::CopyEvent1;
                if (depth >= 1 && cmd == 0) return StubReplyKind::CopyEvent1;
                return StubReplyKind::PlainOk;
            }
            if (SrvStartsWith(srv, "acc:")) {
                if (depth == 0 && (cmd == 5 || cmd == 22 || cmd == 99 || (cmd >= 100 && cmd <= 106) ||
                                   cmd == 120 || cmd == 130 || cmd == 151 || cmd == 170 || cmd == 205 ||
                                   (cmd >= 210 && cmd <= 215) || cmd == 230 || cmd == 250 || cmd == 251 ||
                                   (cmd >= 290 && cmd <= 293) || cmd == 299 || (cmd >= 350 && cmd <= 352))) {
                    return StubReplyKind::SubObject;
                }
                if (depth == 1 && cmd == 0) return StubReplyKind::CopyEvent1;
                if (depth == 1 && (cmd == 2 || cmd == 3 || cmd == 10 || cmd == 21 || cmd == 30 || cmd == 81 ||
                                   (cmd >= 100 && cmd <= 103) || cmd == 110 || cmd == 111 ||
                                   cmd == 131 || cmd == 132 || cmd == 134 || cmd == 135 ||
                                   cmd == 141 || cmd == 142 || (cmd >= 150 && cmd <= 152) ||
                                   cmd == 170 || cmd == 181 || cmd == 182 || (cmd >= 200 && cmd <= 202) ||
                                   (cmd >= 220 && cmd <= 223) || cmd == 230 || cmd == 251 || cmd == 252 ||
                                   cmd == 255 || cmd == 256 || cmd == 260 || cmd == 261 || cmd == 280 ||
                                   cmd == 300 || cmd == 401 || cmd == 410 || cmd == 901 || cmd == 997)) {
                    return StubReplyKind::SubObject;
                }
                if (depth >= 2 && cmd == 0) return StubReplyKind::CopyEvent1;
                return StubReplyKind::PlainOk;
            }
            if (SrvStartsWith(srv, "notif:")) {
                if (depth == 0 && cmd == 1040) return StubReplyKind::SubObject;
                if (depth >= 1 && cmd == 0) return StubReplyKind::CopyEvent1;
                return StubReplyKind::PlainOk;
            }
            if (SrvStartsWith(srv, "ovln:")) {
                if (depth == 0 && cmd == 0) return StubReplyKind::SubObject;
                return StubReplyKind::PlainOk;
            }
            if (SrvStartsWith(srv, "prepo:")) {
                if (depth == 0 && cmd == 20100) return StubReplyKind::SubObject;
                if (depth >= 1 && cmd == 0) return StubReplyKind::CopyEvent1;
                return StubReplyKind::PlainOk;
            }
            if (SrvStartsWith(srv, "npns:")) {
                if (depth == 0 && (cmd == 17 || cmd == 42 || cmd == 53 || cmd == 60 || cmd == 120 ||
                                   (cmd >= 141 && cmd <= 147) || cmd == 154 || cmd == 155 || cmd == 156)) {
                    return StubReplyKind::SubObject;
                }
                if (depth == 0 && (cmd == 5 || cmd == 7 || cmd == 40 || cmd == 105 || cmd == 152 || cmd == 153 || cmd == 161)) {
                    return StubReplyKind::CopyEvent1;
                }
                if (depth >= 1 && (cmd == 1 || cmd == 2 || cmd == 4)) return StubReplyKind::CopyEvent1;
                return StubReplyKind::PlainOk;
            }
            if (SrvEquals(srv, "ssl") || SrvStartsWith(srv, "ssl:")) {
                if (depth == 0 && (cmd == 0 || cmd == 100)) return StubReplyKind::SubObject;
                if (depth == 1 && (cmd == 2 || cmd == 100)) return StubReplyKind::SubObject;
                if (depth == 2 && cmd == 14) return StubReplyKind::SubObject;
                return StubReplyKind::PlainOk;
            }
            if (SrvStartsWith(srv, "time:")) {
                if (depth == 0 && cmd <= 5)  return StubReplyKind::SubObject;
                if (depth == 0 && cmd == 20) return StubReplyKind::CopyTimeSharedMem;
                if (depth == 1 && tag != 3 && cmd == 4) return StubReplyKind::CopyEvent1;
                return StubReplyKind::PlainOk;
            }

            return StubReplyKind::PlainOk;
        }

        void DummyServiceThreadFunction(void *arg) {
            const size_t worker_id = reinterpret_cast<uintptr_t>(arg);
            DummyWorker &worker    = g_dummy_workers[worker_id];
            u8 * const pointer_buf = g_dummy_pointer_buffers[worker_id];
            DummySession sessions[MaxSessionsPerWorker] = {};
            s32 num_sessions = 0;

            while (true) {
                os::NativeHandle wait_handles[64];
                s32 wait_count = 0;
                wait_handles[wait_count++] = worker.wake_r;
                for (s32 i = 0; i < num_sessions; ++i) {
                    wait_handles[wait_count++] = sessions[i].handle;
                }

                s32 handle_index = -1;
                Result rc = svc::WaitSynchronization(std::addressof(handle_index), wait_handles, wait_count, -1);
                if (R_FAILED(rc)) {
                    os::SleepThread(TimeSpan::FromMilliSeconds(1));
                    continue;
                }

                if (handle_index == 0) {
                    /* Drain newly created stub sessions from worker inbox */
                    (void)svc::ResetSignal(worker.wake_r);
                    std::scoped_lock lk(worker.mutex);
                    for (s32 i = 0; i < worker.inbox_count; ++i) {
                        if (num_sessions < MaxSessionsPerWorker) {
                            sessions[num_sessions++] = worker.inbox[i];
                        } else {
                            (void)svc::CloseHandle(worker.inbox[i].handle);
                            __atomic_sub_fetch(std::addressof(worker.active_load), 1, __ATOMIC_RELAXED);
                        }
                    }
                    worker.inbox_count = 0;
                    continue;
                }

                /* Incoming HIPC/CMIF/TIPC request on existing stub session */
                const s32 sess_idx = handle_index - 1;
                DummySession &sess = sessions[sess_idx];
                os::NativeHandle session = sess.handle;

                void *tls_buf = svc::ipc::GetMessageBuffer();
                hipcMakeRequestInline(tls_buf,
                    .type = 0,
                    .num_recv_statics = HIPC_AUTO_RECV_STATIC,
                ).recv_list[0] = hipcMakeRecvStatic(pointer_buf, 0x1000);

                s32 dummy_idx = -1;
                rc = svc::ReplyAndReceive(std::addressof(dummy_idx), std::addressof(session), 1, os::InvalidNativeHandle, 0);
                if (R_SUCCEEDED(rc)) {
                    u32 *msg = reinterpret_cast<u32 *>(svc::ipc::GetMessageBuffer());
                    const u32 req_type  = msg[0] & 0xFFFFU;
                    const bool has_sphdr = (msg[1] & 0x80000000U) != 0;

                    const u8 * const base = reinterpret_cast<const u8 *>(msg);
                    const u8 *ptr = base + 8;
                    if (has_sphdr) {
                        const u32 sphdr = *reinterpret_cast<const u32 *>(ptr);
                        ptr += 4;
                        if ((sphdr & 1U) != 0) {
                            ptr += 8; /* PID descriptor */
                        }
                        const u32 num_copy = (sphdr >> 1) & 0xFU;
                        const u32 num_move = (sphdr >> 5) & 0xFU;
                        const u32 *in_handles = reinterpret_cast<const u32 *>(ptr);
                        for (u32 h_i = 0; h_i < num_copy + num_move; ++h_i) {
                            if (in_handles[h_i] != 0) {
                                (void)svc::CloseHandle(in_handles[h_i]);
                            }
                        }
                        ptr += (num_copy + num_move) * 4;
                    }

                    /* HIPC Close request: close session without sending reply */
                    if (req_type == 2) {
                        (void)svc::CloseHandle(session);
                        sessions[sess_idx] = sessions[--num_sessions];
                        __atomic_sub_fetch(std::addressof(worker.active_load), 1, __ATOMIC_RELAXED);
                        continue;
                    }

                    const u32 num_send_statics = (msg[0] >> 16) & 0xFU;
                    const u32 num_send_buffers = (msg[0] >> 20) & 0xFU;
                    const u32 num_recv_buffers = (msg[0] >> 24) & 0xFU;
                    const u32 num_exch_buffers = (msg[0] >> 28) & 0xFU;
                    ptr += num_send_statics * 8 + (num_send_buffers + num_recv_buffers + num_exch_buffers) * 12;

                    const intptr_t data_offset = (ptr - base + 15) & ~15;
                    const u32 *data = reinterpret_cast<const u32 *>(base + data_offset);

                    /* 1. CMIF Control & ControlWithContext (req_type == 5 || req_type == 7) */
                    if (req_type == 5 || req_type == 7) {
                        const u32 ctrl_cmd = (data[0] == 0x49434653U) ? data[2] : 0;
                        if (ctrl_cmd == 0) {
                            /* ConvertCurrentObjectToDomain */
                            sess.is_domain = true;
                            sess.domain_depths[1] = sess.depth;
                            sess.domain_tags[1]   = sess.tag;
                            std::memset(msg, 0, 0x100);
                            msg[0] = 0;
                            msg[1] = 16;
                            msg[4] = 0x4F434653U; /* 'SFCO' */
                            msg[6] = 0;           /* ResultSuccess */
                            msg[8] = 1;           /* Domain Object ID 1 */
                        } else if (ctrl_cmd == 2 || ctrl_cmd == 4) {
                            /* CloneCurrentObject / CloneCurrentObjectEx */
                            os::NativeHandle s_srv = os::InvalidNativeHandle;
                            os::NativeHandle s_cli = os::InvalidNativeHandle;
                            if (R_SUCCEEDED(svc::CreateSession(std::addressof(s_srv), std::addressof(s_cli), false, 0))) {
                                if (num_sessions < MaxSessionsPerWorker) {
                                    DummySession &cloned = sessions[num_sessions++];
                                    cloned = sess;
                                    cloned.handle = s_srv;
                                    __atomic_add_fetch(std::addressof(worker.active_load), 1, __ATOMIC_RELAXED);
                                } else {
                                    (void)svc::CloseHandle(s_srv);
                                }
                            }
                            std::memset(msg, 0, 0x100);
                            msg[0] = 0;
                            msg[1] = 0x80000010U;
                            msg[2] = (1U << 5);
                            msg[3] = s_cli;
                            msg[4] = 0x4F434653U;
                            msg[6] = 0;
                        } else if (ctrl_cmd == 3) {
                            /* QueryPointerBufferSize */
                            std::memset(msg, 0, 0x100);
                            msg[0] = 0;
                            msg[1] = 16;
                            msg[4] = 0x4F434653U;
                            msg[6] = 0;
                            msg[8] = 0x1000;
                        } else {
                            std::memset(msg, 0, 0x100);
                            msg[0] = 0;
                            msg[1] = 16;
                            msg[4] = 0x4F434653U;
                            msg[6] = 0;
                        }
                        (void)svc::ReplyAndReceive(std::addressof(dummy_idx), nullptr, 0, session, 0);
                        continue;
                    }

                    /* 2. TIPC Requests (req_type >= 16) */
                    if (req_type >= 16) {
                        std::memset(msg, 0, 0x80);
                        msg[0] = req_type;
                        msg[1] = 4;
                        msg[2] = 0; /* ResultSuccess */
                        (void)svc::ReplyAndReceive(std::addressof(dummy_idx), nullptr, 0, session, 0);
                        continue;
                    }

                    /* 3. CMIF Domain vs Non-Domain Request (req_type == 4 || req_type == 6) */
                    const bool is_domain = sess.is_domain || (data[4] == 0x49434653U) || ((data[0] & 0xFFU) == 2 && data[0] != 0x49434653U);
                    u32 command_id = 0;
                    u8 active_depth = sess.depth;
                    u8 active_tag   = sess.tag;

                    if (is_domain) {
                        sess.is_domain = true;
                        const u32 dom_cmd_type = data[0] & 0xFFU;
                        const u32 obj_id       = data[1];
                        if (dom_cmd_type == 2) {
                            /* Domain CloseObject */
                            std::memset(msg, 0, 0x100);
                            msg[0]  = 0;
                            msg[1]  = 16;
                            msg[4]  = 0;
                            msg[8]  = 0x4F434653U;
                            msg[10] = 0;
                            (void)svc::ReplyAndReceive(std::addressof(dummy_idx), nullptr, 0, session, 0);
                            continue;
                        }
                        active_depth = sess.domain_depths[obj_id & 63];
                        active_tag   = sess.domain_tags[obj_id & 63];
                        command_id   = data[6];
                    } else if (data[0] == 0x49434653U) {
                        command_id = data[2];
                    }

                    if (SrvEquals(sess.srv, "erpt:c") && command_id == 12) {
                        const u32 rep_type = is_domain ? data[8] : data[4];
                        const u32 rep_res  = is_domain ? data[9] : data[5];
                        char rep_m[96];
                        util::SNPrintf(rep_m, sizeof(rep_m), "[ERPT:REPORT] type=%u res=0x%x\n", rep_type, rep_res);
                        (void)svc::OutputDebugString(rep_m, std::strlen(rep_m));
                    }

                    const StubReplyKind kind = ClassifyStubCommand(sess.srv, active_depth, command_id, active_tag);
                    const u8 child_depth = (active_depth < 10) ? static_cast<u8>(active_depth + 1) : active_depth;

                    os::NativeHandle temp_ev_to_close = os::InvalidNativeHandle;
                    char child_srv[9];
                    std::memcpy(child_srv, sess.srv, sizeof(child_srv));
                    if (active_depth == 0 && command_id >= 7988 && command_id <= 7999 &&
                        (SrvEquals(sess.srv, "ns:am2") || SrvEquals(sess.srv, "ns:ec") || SrvEquals(sess.srv, "ns:rid") ||
                         SrvEquals(sess.srv, "ns:rt")  || SrvEquals(sess.srv, "ns:web") || SrvEquals(sess.srv, "ns:ro"))) {
                        util::SNPrintf(child_srv, sizeof(child_srv), "ns:%u", command_id);
                    }

                    auto spawn_child_session = [&](const char *srv_name, u8 d, u8 tag = 0) -> os::NativeHandle {
                        os::NativeHandle s_srv = os::InvalidNativeHandle;
                        os::NativeHandle s_cli = os::InvalidNativeHandle;
                        if (R_SUCCEEDED(svc::CreateSession(std::addressof(s_srv), std::addressof(s_cli), false, 0))) {
                            if (num_sessions < MaxSessionsPerWorker) {
                                sessions[num_sessions++].Init(s_srv, srv_name, d, tag);
                                __atomic_add_fetch(std::addressof(worker.active_load), 1, __ATOMIC_RELAXED);
                            } else {
                                /* Hand off to CreateDummyStubSession pool fallback if current worker is full */
                                s32 placed = 0;
                                for (size_t w_i = 0; w_i < NumDummyWorkers; ++w_i) {
                                    DummyWorker &other = g_dummy_workers[w_i];
                                    std::scoped_lock lk(other.mutex);
                                    if (other.active_load < MaxSessionsPerWorker - 2 && other.inbox_count < MaxInboxPerWorker) {
                                        other.inbox[other.inbox_count++].Init(s_srv, srv_name, d, tag);
                                        __atomic_add_fetch(std::addressof(other.active_load), 1, __ATOMIC_RELAXED);
                                        (void)svc::SignalEvent(other.wake_w);
                                        placed = 1;
                                        break;
                                    }
                                }
                                if (!placed) {
                                    (void)svc::CloseHandle(s_srv);
                                }
                            }
                        }
                        return s_cli;
                    };

                    if (kind == StubReplyKind::SubObject) {
                        const bool is_audout_open = SrvEquals(sess.srv, "audout:u") && active_depth == 0 && (command_id == 1 || command_id == 3);
                        if (is_domain) {
                            const u32 new_obj = sess.next_obj_id++;
                            if (sess.next_obj_id >= 64) {
                                sess.next_obj_id = 2;
                            }
                            sess.domain_depths[new_obj & 63] = child_depth;
                            sess.domain_tags[new_obj & 63]   = static_cast<u8>(command_id & 0xFFU);

                            std::memset(msg, 0, 0x100);
                            msg[0]  = 0;
                            msg[1]  = 20;
                            msg[4]  = 1;           /* 1 out domain object */
                            msg[8]  = 0x4F434653U; /* 'SFCO' */
                            msg[10] = 0;           /* ResultSuccess */
                            if (is_audout_open) {
                                msg[12] = 48000; /* SampleRate */
                                msg[13] = 2;     /* ChannelCount */
                                msg[14] = 2;     /* PcmFormat_Int16 */
                                msg[15] = 1;     /* AudioOutState_Stopped */
                                msg[16] = new_obj;
                            } else {
                                msg[12] = new_obj;
                            }
                        } else {
                            /* Non-Domain Sub-Object: create child session and return MoveHandle! */
                            const os::NativeHandle s_cli = spawn_child_session(child_srv, child_depth, static_cast<u8>(command_id & 0xFFU));

                            std::memset(msg, 0, 0x100);
                            msg[0] = 0;
                            msg[1] = 0x80000014U; /* has_special_header = 1, 20 words */
                            msg[2] = (1U << 5);   /* num_move_handles = 1 */
                            msg[3] = s_cli;
                            msg[4] = 0x4F434653U; /* 'SFCO' (16-byte aligned at offset 0x10) */
                            msg[6] = 0;           /* ResultSuccess */
                            if (is_audout_open) {
                                msg[8]  = 48000;
                                msg[9]  = 2;
                                msg[10] = 2;
                                msg[11] = 1;
                            }
                        }
                    } else if (kind == StubReplyKind::SubObjectAndCopyEvent1) {
                        os::NativeHandle async_ev_r = g_dummy_event_r;
                        os::NativeHandle ev_w = os::InvalidNativeHandle;
                        os::NativeHandle ev_r = os::InvalidNativeHandle;
                        if (R_SUCCEEDED(svc::CreateEvent(std::addressof(ev_w), std::addressof(ev_r)))) {
                            (void)svc::SignalEvent(ev_w);
                            (void)svc::CloseHandle(ev_w);
                            async_ev_r = ev_r;
                            temp_ev_to_close = ev_r;
                        }
                        if (is_domain) {
                            const u32 new_obj = sess.next_obj_id++;
                            if (sess.next_obj_id >= 64) {
                                sess.next_obj_id = 2;
                            }
                            sess.domain_depths[new_obj & 63] = child_depth;
                            sess.domain_tags[new_obj & 63]   = static_cast<u8>(command_id & 0xFFU);

                            std::memset(msg, 0, 0x100);
                            msg[0]  = 0;
                            msg[1]  = 0x80000014U;
                            msg[2]  = (1U << 1);   /* num_copy_handles = 1 */
                            msg[3]  = async_ev_r;
                            msg[4]  = 1;           /* 1 out domain object */
                            msg[8]  = 0x4F434653U; /* 'SFCO' */
                            msg[10] = 0;           /* ResultSuccess */
                            msg[12] = new_obj;
                        } else {
                            const os::NativeHandle s_cli = spawn_child_session(child_srv, child_depth, static_cast<u8>(command_id & 0xFFU));

                            std::memset(msg, 0, 0x100);
                            msg[0]  = 0;
                            msg[1]  = 0x80000018U;
                            msg[2]  = (1U << 1) | (1U << 5); /* num_copy_handles = 1, num_move_handles = 1 */
                            msg[3]  = async_ev_r;
                            msg[4]  = s_cli;
                            msg[8]  = 0x4F434653U;
                            msg[10] = 0;
                        }
                    } else if (kind == StubReplyKind::CopyEvent1) {
                        std::memset(msg, 0, 0x100);
                        msg[0] = 0;
                        msg[1] = 0x80000014U;
                        msg[2] = (1U << 1);   /* num_copy_handles = 1 */
                        msg[3] = g_dummy_event_r;
                        if (is_domain) {
                            msg[4]  = 0;
                            msg[8]  = 0x4F434653U;
                            msg[10] = 0;
                            if (SrvStartsWith(sess.srv, "btm")) {
                                msg[12] = 1U;
                            }
                        } else {
                            msg[4]  = 0x4F434653U;
                            msg[6]  = 0;
                            if (SrvStartsWith(sess.srv, "btm")) {
                                msg[8] = 1U;
                            }
                        }
                    } else if (kind == StubReplyKind::CopyEvent2) {
                        std::memset(msg, 0, 0x100);
                        msg[0] = 0;
                        msg[1] = 0x80000018U;
                        msg[2] = (2U << 1);   /* num_copy_handles = 2 */
                        msg[3] = g_dummy_event_r;
                        msg[4] = g_dummy_event_r;
                        /* Next 16-byte aligned offset after msg[4] (0x14) is msg[8] (0x20)! */
                        if (is_domain) {
                            msg[8]  = 0;
                            msg[12] = 0x4F434653U;
                            msg[14] = 0;
                        } else {
                            msg[8]  = 0x4F434653U;
                            msg[10] = 0;
                        }
                    } else if (kind == StubReplyKind::CopyTimeSharedMem) {
                        std::memset(msg, 0, 0x100);
                        msg[0] = 0;
                        msg[1] = 0x80000014U;
                        msg[2] = (1U << 1);   /* num_copy_handles = 1 */
                        msg[3] = g_time_shmem_handle;
                        if (is_domain) {
                            msg[4]  = 0;
                            msg[8]  = 0x4F434653U;
                            msg[10] = 0;
                        } else {
                            msg[4]  = 0x4F434653U;
                            msg[6]  = 0;
                        }
                    } else {
                        /* Plain ResultSuccess (+ optional service-specific scalar defaults) */
                        s64 req_posix = 0;
                        if (SrvStartsWith(sess.srv, "time:") && active_depth == 1 && active_tag == 3 &&
                            (command_id == 100 || command_id == 101)) {
                            const u32 *in_scal = is_domain ? &data[8] : &data[4];
                            std::memcpy(std::addressof(req_posix), in_scal, sizeof(req_posix));
                        }

                        constexpr s64 kDefaultPosix = 1795262400LL; /* 2026-11-21 12:00:00 UTC */
                        constexpr u64 kTimeSrcLo    = 0x4D49545A52480101ULL;
                        constexpr u64 kTimeSrcHi    = 0x0000000000000001ULL;

                        std::memset(msg, 0, 0x100);
                        msg[0] = 0;
                        msg[1] = 28;
                        u32 *out_scalars = nullptr;
                        if (is_domain) {
                            msg[4]  = 0;
                            msg[8]  = 0x4F434653U;
                            msg[10] = 0;
                            out_scalars = &msg[12];
                        } else {
                            msg[4]  = 0x4F434653U;
                            msg[6]  = 0;
                            out_scalars = &msg[8];
                        }
                        if (SrvEquals(sess.srv, "audren:u") && active_depth == 0 && command_id == 1) {
                            /* GetWorkBufferSize -> 64 KB */
                            out_scalars[0] = 0x10000U;
                        } else if (SrvStartsWith(sess.srv, "time:") && active_depth == 1) {
                            u8 * const out_b = reinterpret_cast<u8 *>(out_scalars);
                            if (active_tag == 3) {
                                /* ITimeZoneService */
                                if (command_id == 0) {
                                    /* GetDeviceLocationName (36-byte ASCII) */
                                    std::memcpy(out_b, "UTC", 4);
                                } else if (command_id == 2) {
                                    /* GetTotalLocationNameCount */
                                    out_scalars[0] = 1U;
                                } else if (command_id == 6) {
                                    /* GetDeviceLocationNameAndUpdatedTime */
                                    std::memcpy(out_b, "UTC", 4);
                                    std::memcpy(out_b + 48, std::addressof(kTimeSrcLo), 8);
                                    std::memcpy(out_b + 56, std::addressof(kTimeSrcHi), 8);
                                } else if (command_id == 100 || command_id == 101) {
                                    /* ToCalendarTime / ToCalendarTimeWithMyRule */
                                    const s64 posix = (req_posix >= 946684800LL && req_posix <= 4102444800LL) ? req_posix : kDefaultPosix;
                                    s16 year = 0; s8 mon = 0, day = 0, hr = 0, min = 0, sec = 0;
                                    s32 dow = 0, yday = 0;
                                    PosixToCalendarUtc(posix, year, mon, day, hr, min, sec, dow, yday);
                                    std::memcpy(out_b + 0, std::addressof(year), 2);
                                    out_b[2] = static_cast<u8>(mon);
                                    out_b[3] = static_cast<u8>(day);
                                    out_b[4] = static_cast<u8>(hr);
                                    out_b[5] = static_cast<u8>(min);
                                    out_b[6] = static_cast<u8>(sec);
                                    out_b[7] = 0;
                                    std::memcpy(out_b + 8,  std::addressof(dow),  4);
                                    std::memcpy(out_b + 12, std::addressof(yday), 4);
                                    std::memcpy(out_b + 16, "UTC", 4);
                                }
                            } else if (active_tag == 0 || active_tag == 1 || active_tag == 4 || active_tag == 5) {
                                /* ISystemClock */
                                if (command_id == 0) {
                                    std::memcpy(out_b, std::addressof(kDefaultPosix), 8);
                                } else if (command_id == 2) {
                                    std::memcpy(out_b + 0,  std::addressof(kDefaultPosix), 8);
                                    std::memcpy(out_b + 16, std::addressof(kTimeSrcLo),    8);
                                    std::memcpy(out_b + 24, std::addressof(kTimeSrcHi),    8);
                                }
                            } else if (active_tag == 2) {
                                /* ISteadyClock */
                                if (command_id == 0) {
                                    std::memcpy(out_b + 8,  std::addressof(kTimeSrcLo), 8);
                                    std::memcpy(out_b + 16, std::addressof(kTimeSrcHi), 8);
                                }
                            }
                        }
                    }

                    (void)svc::ReplyAndReceive(std::addressof(dummy_idx), nullptr, 0, session, 0);
                    if (temp_ev_to_close != os::InvalidNativeHandle) {
                        (void)svc::CloseHandle(temp_ev_to_close);
                    }
                } else if (svc::ResultSessionClosed::Includes(rc)) {
                    (void)svc::CloseHandle(session);
                    sessions[sess_idx] = sessions[--num_sessions];
                    __atomic_sub_fetch(std::addressof(worker.active_load), 1, __ATOMIC_RELAXED);
                }
            }
        }
        #endif

    }

    #if defined(ATMOSPHERE_BOARD_QUALCOMM_SM8250)
    namespace impl {

        Result CreateDummyStubSession(os::NativeHandle *out_client_handle, ServiceName service) {
            os::NativeHandle s_srv = os::InvalidNativeHandle;
            os::NativeHandle s_cli = os::InvalidNativeHandle;
            R_TRY(svc::CreateSession(std::addressof(s_srv), std::addressof(s_cli), false, 0));

            /* Pick worker with room (round-robin across 8 workers -> up to 496 concurrent sessions) */
            const u32 start = __atomic_fetch_add(std::addressof(g_rr_worker), 1U, __ATOMIC_RELAXED);
            for (size_t attempt = 0; attempt < NumDummyWorkers; ++attempt) {
                DummyWorker &w = g_dummy_workers[(start + attempt) % NumDummyWorkers];
                std::scoped_lock lk(w.mutex);
                if (w.active_load < MaxSessionsPerWorker - 4 && w.inbox_count < MaxInboxPerWorker) {
                    w.inbox[w.inbox_count++].Init(s_srv, service.name, 0);
                    __atomic_add_fetch(std::addressof(w.active_load), 1, __ATOMIC_RELAXED);
                    (void)svc::SignalEvent(w.wake_w);
                    *out_client_handle = s_cli;
                    R_SUCCEED();
                }
            }

            (void)svc::CloseHandle(s_srv);
            (void)svc::CloseHandle(s_cli);
            R_THROW(sm::ResultOutOfSessions());
        }

    }
    #endif

    void InitializeTipcServer() {
        /* Initialize the server manager. */
        g_server_manager.Initialize();

        /* Create the handles for our ports. */
        os::NativeHandle user_port_handle, manager_port_handle;
        {
            /* Create the user port handle. */
            R_ABORT_UNLESS(svc::ManageNamedPort(std::addressof(user_port_handle), "sm:", MaxSessionsUser));

            /* Create the manager port handle. */
            R_ABORT_UNLESS(impl::RegisterServiceForSelf(std::addressof(manager_port_handle), sm::ServiceName::Encode("sm:m"), MaxSessionsManager));
        }

        /* Register the ports. */
        g_server_manager.RegisterPort<PortIndex_Manager>(manager_port_handle);
        g_server_manager.RegisterPort<PortIndex_User   >(user_port_handle);

        #if defined(ATMOSPHERE_BOARD_QUALCOMM_SM8250)
        /* Qualcomm SM8250: Create & initialize 4 KB TimeSharedMemory BEFORE starting worker pool */
        R_ABORT_UNLESS(os::CreateSharedMemory(std::addressof(g_time_shmem), 0x1000,
                                              os::MemoryPermission_ReadWrite, os::MemoryPermission_ReadOnly));
        u8 * const time_shm = static_cast<u8 *>(os::MapSharedMemory(std::addressof(g_time_shmem), os::MemoryPermission_ReadWrite));
        AMS_ABORT_UNLESS(time_shm != nullptr);
        std::memset(time_shm, 0, 0x1000);
        {
            constexpr s64 kDefaultPosix = 1795262400LL; /* 2026-11-21 12:00:00 UTC */
            constexpr u64 kTimeSrcLo    = 0x4D49545A52480101ULL;
            constexpr u64 kTimeSrcHi    = 0x0000000000000001ULL;
            auto WriteClockContextSlot = [&](size_t off) {
                std::memcpy(time_shm + off +  0, std::addressof(kDefaultPosix), 8);
                /* +8: steady time_point = 0 */
                std::memcpy(time_shm + off + 16, std::addressof(kTimeSrcLo),    8);
                std::memcpy(time_shm + off + 24, std::addressof(kTimeSrcHi),    8);
            };
            /* +0x38: seq=0; +0x40/+0x60: StandardLocalSystemClockContext */
            WriteClockContextSlot(0x40);
            WriteClockContextSlot(0x60);
            /* +0x80: seq=0; +0x88/+0xA8: StandardNetworkSystemClockContext */
            WriteClockContextSlot(0x88);
            WriteClockContextSlot(0xA8);
            /* +0xC8: seq=0; +0xCC/+0xCD: AutomaticCorrectionEnabled = 0 (manual, matches cmd 100) */
            /* +0xD0: seq=0; +0xD8/+0x110 (56B): StandardSteadyClock SourceId at +40..+55 */
            std::memcpy(time_shm + 0xD8  + 40, std::addressof(kTimeSrcLo), 8);
            std::memcpy(time_shm + 0xD8  + 48, std::addressof(kTimeSrcHi), 8);
            std::memcpy(time_shm + 0x110 + 40, std::addressof(kTimeSrcLo), 8);
            std::memcpy(time_shm + 0x110 + 48, std::addressof(kTimeSrcHi), 8);
        }
        __asm__ __volatile__("dmb ish" ::: "memory");
        g_time_shmem_handle = os::GetSharedMemoryHandle(std::addressof(g_time_shmem));
        (void)svc::OutputDebugString("[SM] TimeSharedMemory 4KB OK!\n", 30);

        /* Create unsignaled dummy KEvent and start 8-worker service-aware stub responder pool */
        R_ABORT_UNLESS(svc::CreateEvent(std::addressof(g_dummy_event_w), std::addressof(g_dummy_event_r)));
        for (size_t i = 0; i < NumDummyWorkers; ++i) {
            R_ABORT_UNLESS(svc::CreateEvent(std::addressof(g_dummy_workers[i].wake_w), std::addressof(g_dummy_workers[i].wake_r)));
            R_ABORT_UNLESS(os::CreateThread(std::addressof(g_dummy_threads[i]), DummyServiceThreadFunction, reinterpret_cast<void *>(i), g_dummy_thread_stacks[i], sizeof(g_dummy_thread_stacks[i]), AMS_GET_SYSTEM_THREAD_PRIORITY(sm, Main) + 1));
            os::StartThread(std::addressof(g_dummy_threads[i]));
        }
        (void)svc::OutputDebugString("[SM] 8-worker service-aware stub responder pool active!\n", 56);
        #endif
    }

    void LoopProcessTipcServer() {
        /* Loop processing the server on all threads. */
        g_server_manager.LoopAuto(AMS_GET_SYSTEM_THREAD_PRIORITY(sm, DispatcherThread), AMS_GET_SYSTEM_THREAD_NAME(sm, DispatcherThread));
    }

    void TriggerResume(sm::ServiceName service_name) {
        /* Trigger a resumption. */
        g_server_manager.TriggerResume(service_name);
    }

}
