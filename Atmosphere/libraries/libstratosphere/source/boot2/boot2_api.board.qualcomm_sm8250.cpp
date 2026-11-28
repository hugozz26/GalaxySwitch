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

namespace ams::boot2 {

    namespace {

        /* Launch lists. */

        /* psc, bus, pcv is the minimal set of required programs to get SD card. */
        /* bus depends on pcie, and pcv depends on settings. */
        constexpr const ncm::SystemProgramId PreSdCardLaunchPrograms[] = {
            ncm::SystemProgramId::Psc,         /* psc */
            ncm::SystemProgramId::Pcie,        /* pcie */
            ncm::SystemProgramId::Bus,         /* bus */
            ncm::SystemProgramId::Settings,    /* settings */
            ncm::SystemProgramId::Pcv,         /* pcv */
            ncm::SystemProgramId::Usb,         /* usb */
        };
        constexpr size_t NumPreSdCardLaunchPrograms = util::size(PreSdCardLaunchPrograms);

        [[maybe_unused]] constexpr const ncm::SystemProgramId AdditionalLaunchPrograms[] = {
            ncm::SystemProgramId::Omm,         /* omm */
            ncm::SystemProgramId::Am,          /* am */
            ncm::SystemProgramId::NvServices,  /* nvservices */
            ncm::SystemProgramId::NvnFlinger,  /* nvnflinger */
            ncm::SystemProgramId::Vi,          /* vi */
            ncm::SystemProgramId::Pgl,         /* pgl */
            ncm::SystemProgramId::Ns,          /* ns */
            //ncm::SystemProgramId::LogManager,  /* lm */
            ncm::SystemProgramId::Ppc,         /* ppc */
            ncm::SystemProgramId::Ptm,         /* ptm */
            ncm::SystemProgramId::Hid,         /* hid */
            ncm::SystemProgramId::Audio,       /* audio */
            ncm::SystemProgramId::Lbl,         /* lbl */
            ncm::SystemProgramId::Wlan,        /* wlan */
            ncm::SystemProgramId::Bluetooth,   /* bluetooth */
            ncm::SystemProgramId::BsdSockets,  /* bsdsockets */
            ncm::SystemProgramId::Eth,         /* eth */
            ncm::SystemProgramId::Nifm,        /* nifm */
            ncm::SystemProgramId::Ldn,         /* ldn */
            ncm::SystemProgramId::Account,     /* account */
            ncm::SystemProgramId::Friends,     /* friends */
            ncm::SystemProgramId::Nfc,         /* nfc */
            ncm::SystemProgramId::JpegDec,     /* jpegdec */
            ncm::SystemProgramId::CapSrv,      /* capsrv */
            ncm::SystemProgramId::Ssl,         /* ssl */
            ncm::SystemProgramId::Nim,         /* nim */
            ncm::SystemProgramId::Bcat,        /* bcat */
            ncm::SystemProgramId::Erpt,        /* erpt */
            ncm::SystemProgramId::Es,          /* es */
            ncm::SystemProgramId::Pctl,        /* pctl */
            ncm::SystemProgramId::Btm,         /* btm */
            ncm::SystemProgramId::Eupld,       /* eupld */
            ncm::SystemProgramId::Glue,        /* glue */
         /* ncm::SystemProgramId::Eclct, */    /* eclct */      /* Skip launching error collection in Atmosphere to lessen telemetry. */
            ncm::SystemProgramId::Npns,        /* npns */
            ncm::SystemProgramId::Fatal,       /* fatal */
            ncm::SystemProgramId::Ro,          /* ro */
            ncm::SystemProgramId::Profiler,    /* profiler */
            ncm::SystemProgramId::Sdb,         /* sdb */
            ncm::SystemProgramId::Olsc,        /* olsc */
            ncm::SystemProgramId::Ngc,         /* ngc */
            ncm::SystemProgramId::Ngct,        /* ngct */
        };
        [[maybe_unused]] constexpr size_t NumAdditionalLaunchPrograms = util::size(AdditionalLaunchPrograms);

        [[maybe_unused]] constexpr const ncm::SystemProgramId AdditionalMaintenanceLaunchPrograms[] = {
            ncm::SystemProgramId::Omm,         /* omm */
            ncm::SystemProgramId::Am,          /* am */
            ncm::SystemProgramId::NvServices,  /* nvservices */
            ncm::SystemProgramId::NvnFlinger,  /* nvnflinger */
            ncm::SystemProgramId::Vi,          /* vi */
            ncm::SystemProgramId::Pgl,         /* pgl */
            ncm::SystemProgramId::Ns,          /* ns */
            //ncm::SystemProgramId::LogManager,  /* lm */
            ncm::SystemProgramId::Ppc,         /* ppc */
            ncm::SystemProgramId::Ptm,         /* ptm */
            ncm::SystemProgramId::Hid,         /* hid */
            ncm::SystemProgramId::Audio,       /* audio */
            ncm::SystemProgramId::Lbl,         /* lbl */
            ncm::SystemProgramId::Wlan,        /* wlan */
            ncm::SystemProgramId::Bluetooth,   /* bluetooth */
            ncm::SystemProgramId::BsdSockets,  /* bsdsockets */
            ncm::SystemProgramId::Eth,         /* eth */
            ncm::SystemProgramId::Nifm,        /* nifm */
            ncm::SystemProgramId::Ldn,         /* ldn */
            ncm::SystemProgramId::Account,     /* account */
            ncm::SystemProgramId::Nfc,         /* nfc */
            ncm::SystemProgramId::JpegDec,     /* jpegdec */
            ncm::SystemProgramId::CapSrv,      /* capsrv */
            ncm::SystemProgramId::Ssl,         /* ssl */
            ncm::SystemProgramId::Nim,         /* nim */
            ncm::SystemProgramId::Erpt,        /* erpt */
            ncm::SystemProgramId::Es,          /* es */
            ncm::SystemProgramId::Pctl,        /* pctl */
            ncm::SystemProgramId::Btm,         /* btm */
            ncm::SystemProgramId::Glue,        /* glue */
         /* ncm::SystemProgramId::Eclct, */    /* eclct */      /* Skip launching error collection in Atmosphere to lessen telemetry. */
            ncm::SystemProgramId::Fatal,       /* fatal */
            ncm::SystemProgramId::Ro,          /* ro */
            ncm::SystemProgramId::Profiler,    /* profiler */
            ncm::SystemProgramId::Sdb,         /* sdb */
            ncm::SystemProgramId::Olsc,        /* olsc */
            ncm::SystemProgramId::Ngc,         /* ngc */
            ncm::SystemProgramId::Ngct,        /* ngct */
        };
        [[maybe_unused]] constexpr size_t NumAdditionalMaintenanceLaunchPrograms = util::size(AdditionalMaintenanceLaunchPrograms);

        /* Helpers. */
        [[maybe_unused]] inline bool IsHexadecimal(const char *str) {
            while (*str) {
                if (!std::isxdigit(static_cast<unsigned char>(*(str++)))) {
                    return false;
                }
            }
            return true;
        }

        [[maybe_unused]] inline bool IsNewLine(char c) {
            return c == '\r' || c == '\n';
        }

        [[maybe_unused]] inline bool IsAllowedLaunchProgram(const ncm::ProgramLocation &loc) {
            AMS_UNUSED(loc);
            return true;
        }

        void LaunchProgram(os::ProcessId *out_process_id, const ncm::ProgramLocation &loc, u32 launch_flags) {
            os::ProcessId process_id = os::InvalidProcessId;

            /* Only launch the process if we're allowed to. */
            if (IsAllowedLaunchProgram(loc)) {
                char msg[96];

                /* Launch, lightly validate result. */
                {
                    util::SNPrintf(msg, sizeof(msg), "[BOOT2] Launching 0x%016lx...\n", loc.program_id.value);
                    (void)svc::OutputDebugString(msg, std::strlen(msg));

                    const auto launch_result = pm::shell::LaunchProgram(std::addressof(process_id), loc, launch_flags);
                    if (launch_result.IsFailure()) {
                        util::SNPrintf(msg, sizeof(msg), "[BOOT2_ERR] 0x%016lx FAILED rc=0x%x\n", loc.program_id.value, launch_result.GetValue());
                        (void)svc::OutputDebugString(msg, std::strlen(msg));
                    } else {
                        util::SNPrintf(msg, sizeof(msg), "[BOOT2] 0x%016lx -> PID %lu\n", loc.program_id.value, static_cast<unsigned long>(process_id.value));
                        (void)svc::OutputDebugString(msg, std::strlen(msg));
                    }
                    #if !defined(ATMOSPHERE_BOARD_QUALCOMM_SM8250)
                    AMS_ABORT_UNLESS(!(svc::ResultOutOfResource::Includes(launch_result)));
                    AMS_ABORT_UNLESS(!(svc::ResultOutOfMemory::Includes(launch_result)));
                    AMS_ABORT_UNLESS(!(svc::ResultLimitReached::Includes(launch_result)));
                    #endif
                }

                if (out_process_id) {
                    *out_process_id = process_id;
                }
            }
        }

        [[maybe_unused]] void LaunchList(const ncm::SystemProgramId *launch_list, size_t num_entries) {
            for (size_t i = 0; i < num_entries; i++) {
                LaunchProgram(nullptr, ncm::ProgramLocation::Make(launch_list[i], ncm::StorageId::None), 0);
            }
        }

        [[maybe_unused]] bool GetGpioPadLow(DeviceCode device_code) {
            gpio::GpioPadSession button{};
            if (R_FAILED(gpio::OpenSession(std::addressof(button), device_code))) {
                return false;
            }

            /* Ensure we close even on early return. */
            ON_SCOPE_EXIT { gpio::CloseSession(std::addressof(button)); };

            /* Set direction input. */
            gpio::SetDirection(std::addressof(button), gpio::Direction_Input);

            return gpio::GetValue(std::addressof(button)) == gpio::GpioValue_Low;
        }

        [[maybe_unused]] bool IsForceMaintenance() {
            u8 force_maintenance = 1;
            settings::fwdbg::GetSettingsItemValue(std::addressof(force_maintenance), sizeof(force_maintenance), "boot", "force_maintenance");
            return force_maintenance != 0;
        }

        [[maybe_unused]] bool IsHtcEnabled() {
            u8 enable_htc = 0;
            settings::fwdbg::GetSettingsItemValue(std::addressof(enable_htc), sizeof(enable_htc), "atmosphere", "enable_htc");
            return enable_htc != 0;
        }

        [[maybe_unused]] bool IsStandaloneGdbstubEnabled() {
            u8 enable_gdbstub = 0;
            settings::fwdbg::GetSettingsItemValue(std::addressof(enable_gdbstub), sizeof(enable_gdbstub), "atmosphere", "enable_standalone_gdbstub");
            return enable_gdbstub != 0;
        }

        [[maybe_unused]] bool IsAtmosphereLogManagerEnabled() {
            /* If htc is enabled, ams log manager is enabled. */
            if (IsHtcEnabled()) {
                return true;
            }

            u8 enable_ams_lm = 0;
            settings::fwdbg::GetSettingsItemValue(std::addressof(enable_ams_lm), sizeof(enable_ams_lm), "atmosphere", "enable_log_manager");
            return enable_ams_lm != 0;
        }

        [[maybe_unused]] bool IsMaintenanceMode() {
            /* Contact set:sys, retrieve boot!force_maintenance. */
            if (IsForceMaintenance()) {
                return true;
            }

            /* Contact GPIO, read plus/minus buttons. */
            {
                return GetGpioPadLow(gpio::DeviceCode_ButtonVolUp) && GetGpioPadLow(gpio::DeviceCode_ButtonVolDn);
            }
        }

        template<typename F>
        void IterateOverFlaggedProgramsOnSdCard(F f) {
            AMS_UNUSED(f);
            /* Skip SD card programs iteration if SD is not mounted. */
        }

        [[maybe_unused]] void DetectAndDeclareFutureMitms() {
            IterateOverFlaggedProgramsOnSdCard([](ncm::ProgramId program_id) {
                /* When we find a flagged program, check if it has a mitm list. */
                char mitm_list[0x400];
                size_t mitm_list_size = 0;

                /* Read the mitm list off the SD card. */
                {
                    char path[fs::EntryNameLengthMax];
                    util::SNPrintf(path, sizeof(path), "sdmc:/atmosphere/contents/%016" PRIx64 "/mitm.lst", static_cast<u64>(program_id));

                    fs::FileHandle f;
                    if (R_FAILED(fs::OpenFile(std::addressof(f), path, fs::OpenMode_Read))) {
                        return;
                    }
                    ON_SCOPE_EXIT { fs::CloseFile(f); };

                    if (R_FAILED(fs::ReadFile(std::addressof(mitm_list_size), f, 0, mitm_list, sizeof(mitm_list)))) {
                        return;
                    }
                }

                /* Validate read size. */
                if (mitm_list_size > sizeof(mitm_list) || mitm_list_size == 0) {
                    return;
                }

                /* Iterate over the contents of the file. */
                /* We expect one service name per non-empty line, 1-8 characters. */
                size_t offset = 0;
                while (offset < mitm_list_size) {
                    /* Continue to the start of the next name. */
                    while (IsNewLine(mitm_list[offset])) {
                        offset++;
                    }
                    if (offset >= mitm_list_size) {
                        break;
                    }

                    /* Get the length of the current name. */
                    size_t name_len;
                    for (name_len = 0; name_len <= sizeof(sm::ServiceName) && offset + name_len < mitm_list_size; name_len++) {
                        if (IsNewLine(mitm_list[offset + name_len])) {
                            break;
                        }
                    }

                    /* Allow empty lines. */
                    if (name_len == 0) {
                        continue;
                    }

                    /* Don't allow invalid lines. */
                    if (name_len > sizeof(sm::ServiceName)) {
                        break;
                    }

                    /* Declare the service. */
                    sm::mitm::DeclareFutureMitm(sm::ServiceName::Encode(mitm_list + offset, name_len));

                    /* Advance to the next line. */
                    offset += name_len;
                }
            });
        }

        [[maybe_unused]] void LaunchFlaggedProgramsOnSdCard() {
            IterateOverFlaggedProgramsOnSdCard([](ncm::ProgramId program_id) {
                /* Check if we've already launched the program. */
                if (pm::info::HasLaunchedBootProgram(program_id)) {
                    return;
                }

                /* Launch the program. */
                LaunchProgram(nullptr, ncm::ProgramLocation::Make(program_id, ncm::StorageId::None), 0);
            });
        }

        [[maybe_unused]] bool IsUsbRequiredToMountSdCard() {
            return hos::GetVersion() >= hos::Version_9_0_0;
        }

    }

    /* Boot2 API. */

    void LaunchPreSdCardBootProgramsAndBoot2() {
        /* This code is normally run by PM. */
        const char msg1[] = "[BOOT2] LaunchPreSdCardBootProgramsAndBoot2 entered!\n";
        svc::OutputDebugString(msg1, sizeof(msg1) - 1);

        #if !defined(ATMOSPHERE_BOARD_QUALCOMM_SM8250)
        /* Wait until fs.mitm has installed itself. We want this to happen as early as possible. */
        R_ABORT_UNLESS(sm::mitm::WaitMitm(sm::ServiceName::Encode("fsp-srv")));

        /* Launch programs required to mount the SD card. */
        /* psc, bus, pcv (and usb on newer firmwares) is the minimal set of required programs. */
        /* bus depends on pcie, and pcv depends on settings. */
        {
            /* Launch psc. */
            LaunchProgram(nullptr, ncm::ProgramLocation::Make(ncm::SystemProgramId::Psc, ncm::StorageId::BuiltInSystem), 0);

            /* Launch pcie. */
            LaunchProgram(nullptr, ncm::ProgramLocation::Make(ncm::SystemProgramId::Pcie, ncm::StorageId::BuiltInSystem), 0);

            /* Launch bus. */
            LaunchProgram(nullptr, ncm::ProgramLocation::Make(ncm::SystemProgramId::Bus, ncm::StorageId::BuiltInSystem), 0);

            /* Launch settings. */
            LaunchProgram(nullptr, ncm::ProgramLocation::Make(ncm::SystemProgramId::Settings, ncm::StorageId::BuiltInSystem), 0);

            /* NOTE: Here we work around a race condition in the boot process by ensuring that settings initializes its db. */
            {
                /* Connect to set:sys. */
                R_ABORT_UNLESS(::setsysInitialize());
                ON_SCOPE_EXIT { ::setsysExit(); };

                /* Retrieve setting from the database. */
                u8 force_maintenance = 0;
                settings::fwdbg::GetSettingsItemValue(std::addressof(force_maintenance), sizeof(force_maintenance), "boot", "force_maintenance");
            }

            /* Launch pcv. */
            LaunchProgram(nullptr, ncm::ProgramLocation::Make(ncm::SystemProgramId::Pcv, ncm::StorageId::BuiltInSystem), 0);

            /* On 9.0.0+, FS depends on the USB sysmodule having been launched in order to mount the SD card. */
            if (IsUsbRequiredToMountSdCard()) {
                LaunchProgram(nullptr, ncm::ProgramLocation::Make(ncm::SystemProgramId::Usb, ncm::StorageId::BuiltInSystem), 0);
            }
        }

        /* Wait for the SD card required services to be ready. */
        cfg::WaitSdCardRequiredServicesReady();

        /* Wait for other atmosphere mitm modules to initialize. */
        R_ABORT_UNLESS(sm::mitm::WaitMitm(sm::ServiceName::Encode("set:sys")));
        if (spl::GetSocType() == spl::SocType_Erista) {
            if (hos::GetVersion() >= hos::Version_2_0_0) {
                R_ABORT_UNLESS(sm::mitm::WaitMitm(sm::ServiceName::Encode("bpc")));
            } else {
                R_ABORT_UNLESS(sm::mitm::WaitMitm(sm::ServiceName::Encode("bpc:c")));
            }
        }

        /* Launch Atmosphere boot2, using NcmStorageId_None to force SD card boot. */
        LaunchProgram(nullptr, ncm::ProgramLocation::Make(ncm::SystemProgramId::Boot2, ncm::StorageId::None), 0);
        #else
        const char msg2[] = "[BOOT2] Launching PostSdCardBootPrograms...\n";
        svc::OutputDebugString(msg2, sizeof(msg2) - 1);
        LaunchPostSdCardBootPrograms();
        #endif
    }

    void LaunchPostSdCardBootPrograms() {
        /* This code is normally run by boot2. */

        #if defined(ATMOSPHERE_BOARD_QUALCOMM_SM8250)
        /* On Snapdragon 865, launch only available sysmodules with full logging. */

        /* Ensure SM user session is initialized for HasService() queries */
        R_ABORT_UNLESS(sm::Initialize());

        /* Phase 1: Stratosphere core foundation modules (from embedded romfs) */
        /* Wait up to 2 seconds for spl.kip to register spl: service */
        for (int i = 0; i < 100; i++) {
            bool has_spl = false;
            if (R_SUCCEEDED(sm::HasService(std::addressof(has_spl), sm::ServiceName::Encode("spl:"))) && has_spl) {
                (void)svc::OutputDebugString("[BOOT2_CRIT] *** spl: REGISTERED! ***\n", 37);
                break;
            }
            os::SleepThread(TimeSpan::FromMilliSeconds(20));
        }

        /* Launch LogManager FIRST so the "lm" logging service is immediately available to all modules! */
        LaunchProgram(nullptr, ncm::ProgramLocation::Make(ncm::AtmosphereProgramId::AtmosphereLogManager, ncm::StorageId::None), 0);
        LaunchProgram(nullptr, ncm::ProgramLocation::Make(ncm::SystemProgramId::Fatal, ncm::StorageId::None), 0); /* 0100000000000034: fatal:u, fatal:p */
        LaunchProgram(nullptr, ncm::ProgramLocation::Make(ncm::SystemProgramId::Settings, ncm::StorageId::None), 0); /* 0100000000000009: set, set:sys, set:cal */
        LaunchProgram(nullptr, ncm::ProgramLocation::Make(ncm::SystemProgramId::Ro, ncm::StorageId::None), 0);

        /* Wait up to 1 second for fatal to initialize and register fatal:u */
        for (int i = 0; i < 50; i++) {
            if (i % 20 == 0) {
                char msg[64];
                util::SNPrintf(msg, sizeof(msg), "[BOOT2] wait fatal:u loop i=%d/50\n", i);
                (void)svc::OutputDebugString(msg, std::strlen(msg));
            }
            bool has_fatal = false;
            if (R_SUCCEEDED(sm::HasService(std::addressof(has_fatal), sm::ServiceName::Encode("fatal:u"))) && has_fatal) {
                (void)svc::OutputDebugString("[BOOT2_CRIT] *** fatal:u REGISTERED! ***\n", 40);
                break;
            }
            os::SleepThread(TimeSpan::FromMilliSeconds(20));
        }

        /* Wait up to 3 seconds for settings to register set:sys */
        bool has_set = false;
        for (int i = 0; i < 150; i++) {
            if (i % 20 == 0) {
                char msg[64];
                util::SNPrintf(msg, sizeof(msg), "[BOOT2] wait set:sys loop i=%d/150\n", i);
                (void)svc::OutputDebugString(msg, std::strlen(msg));
            }
            if (R_SUCCEEDED(sm::HasService(std::addressof(has_set), sm::ServiceName::Encode("set:sys"))) && has_set) {
                (void)svc::OutputDebugString("[BOOT2_CRIT] *** set:sys REGISTERED! ***\n", 38);
                break;
            }
            os::SleepThread(TimeSpan::FromMilliSeconds(20));
        }
        {
            char msg[64];
            util::SNPrintf(msg, sizeof(msg), "[BOOT2] set:sys loop done (has_set=%d)\n", has_set ? 1 : 0);
            (void)svc::OutputDebugString(msg, std::strlen(msg));
        }

        /* Phase 2: Core System Hardware & Foundation Services (Prerequisites for Graphics & Flinger) */
        os::ProcessId psc_pid = os::InvalidProcessId;
        LaunchProgram(std::addressof(psc_pid), ncm::ProgramLocation::Make(ncm::SystemProgramId::Psc, ncm::StorageId::None), 0); /* 0100000000000021: psc:m, psc:c, time:su */
        bool has_psc = false;
        for (int i = 0; i < 100; i++) {
            if (R_SUCCEEDED(sm::HasService(std::addressof(has_psc), sm::ServiceName::Encode("psc:m"))) && has_psc) {
                (void)svc::OutputDebugString("[BOOT2_CRIT] *** psc:m REGISTERED! ***\n", 37);
                break;
            }
            os::SleepThread(TimeSpan::FromMilliSeconds(20));
        }

        os::ProcessId ptm_pid = os::InvalidProcessId;
        LaunchProgram(std::addressof(ptm_pid), ncm::ProgramLocation::Make(ncm::SystemProgramId::Ptm, ncm::StorageId::None), 0); /* 0100000000000010: apm:am, apm:sys, psm */
        bool has_ptm = false;
        for (int i = 0; i < 100; i++) {
            if (R_SUCCEEDED(sm::HasService(std::addressof(has_ptm), sm::ServiceName::Encode("psm"))) && has_ptm) {
                (void)svc::OutputDebugString("[BOOT2_CRIT] *** psm REGISTERED! ***\n", 35);
                break;
            }
            os::SleepThread(TimeSpan::FromMilliSeconds(20));
        }

        /* Phase 3: Launch SM8250 Graphics & Native HID HAL (NvServices: nvdrv*, hid, hid:sys, hid:dbg)
         * Do NOT launch retail Tegra Hid (0100000000000013), which deadlocks on missing Tegra X1 buses when am calls hid:sys. */
        os::ProcessId nv_pid = os::InvalidProcessId;
        LaunchProgram(std::addressof(nv_pid), ncm::ProgramLocation::Make(ncm::SystemProgramId::NvServices, ncm::StorageId::None), 0); /* 0100000000000019 */
        {
            char msg[96];
            if (nv_pid != os::InvalidProcessId) {
                util::SNPrintf(msg, sizeof(msg), "[BOOT2_CRIT] NVSERVICES+HID SUCCESS -> PID %lu\n", static_cast<unsigned long>(nv_pid.value));
            } else {
                util::SNPrintf(msg, sizeof(msg), "[BOOT2_CRIT] NVSERVICES LAUNCH FAILED!\n");
            }
            (void)svc::OutputDebugString(msg, std::strlen(msg));
        }

        bool has_nvdrv = false;
        bool has_hid   = false;
        for (int i = 0; i < 150; i++) {
            (void)sm::HasService(std::addressof(has_nvdrv), sm::ServiceName::Encode("nvdrv:s"));
            (void)sm::HasService(std::addressof(has_hid),   sm::ServiceName::Encode("hid:sys"));
            if (has_nvdrv && has_hid) {
                (void)svc::OutputDebugString("[BOOT2_CRIT] *** nvdrv:s & hid:sys REGISTERED! ***\n", 51);
                break;
            }
            os::SleepThread(TimeSpan::FromMilliSeconds(20));
        }

        /* Launch Glue to provide pl:u (Shared Font) for qlaunch UI */
        os::ProcessId glue_pid = os::InvalidProcessId;
        LaunchProgram(std::addressof(glue_pid), ncm::ProgramLocation::Make(ncm::SystemProgramId::Glue, ncm::StorageId::None), 0); /* 0100000000000031: pl:u */
        bool has_pl = false;
        for (int i = 0; i < 100; i++) {
            if (R_SUCCEEDED(sm::HasService(std::addressof(has_pl), sm::ServiceName::Encode("pl:u"))) && has_pl) {
                (void)svc::OutputDebugString("[BOOT2_CRIT] *** pl:u REGISTERED! ***\n", 36);
                break;
            }
            os::SleepThread(TimeSpan::FromMilliSeconds(20));
        }

        /* Phase 4: Launch NvnFlinger Display Compositor (All dependencies: psc:m, nvdrv:s, fsp-srv, set:sys active) */
        os::ProcessId flinger_pid = os::InvalidProcessId;
        LaunchProgram(std::addressof(flinger_pid), ncm::ProgramLocation::Make(ncm::SystemProgramId::NvnFlinger, ncm::StorageId::None), 0); /* 010000000000001c: dispdrv */
        {
            char msg[96];
            util::SNPrintf(msg, sizeof(msg), "[BOOT2_CRIT] FLINGER -> PID %lu\n", static_cast<unsigned long>(flinger_pid.value));
            (void)svc::OutputDebugString(msg, std::strlen(msg));
        }

        bool has_disp = false;
        for (int i = 0; i < 200; i++) {
            if (R_SUCCEEDED(sm::HasService(std::addressof(has_disp), sm::ServiceName::Encode("dispdrv"))) && has_disp) {
                (void)svc::OutputDebugString("[BOOT2_CRIT] *** dispdrv REGISTERED BY NVNFLINGER! ***\n", 53);
                break;
            }
            os::SleepThread(TimeSpan::FromMilliSeconds(20));
        }

        /* Phase 5: Launch Vi (All dependencies: dispdrv, pl:u, psc:m, nvdrv:s active) */
        os::ProcessId vi_pid = os::InvalidProcessId;
        LaunchProgram(std::addressof(vi_pid), ncm::ProgramLocation::Make(ncm::SystemProgramId::Vi, ncm::StorageId::None), 0); /* 010000000000002d: vi:m, vi:u, vi:s */
        {
            char msg[96];
            util::SNPrintf(msg, sizeof(msg), "[BOOT2_CRIT] VI -> PID %lu\n", static_cast<unsigned long>(vi_pid.value));
            (void)svc::OutputDebugString(msg, std::strlen(msg));
        }

        bool has_vi = false;
        for (int i = 0; i < 200; i++) {
            if (R_SUCCEEDED(sm::HasService(std::addressof(has_vi), sm::ServiceName::Encode("vi:m"))) && has_vi) {
                (void)svc::OutputDebugString("[BOOT2_CRIT] *** vi:m REGISTERED BY VI! ***\n", 42);
                break;
            }
            os::SleepThread(TimeSpan::FromMilliSeconds(20));
        }

        struct ViPowerLog {
            u32 init  = 0xFFFFFFFFU;
            u32 d_int = 0xFFFFFFFFU;
            u32 p_int = 0xFFFFFFFFU;
            u32 d_def = 0xFFFFFFFFU;
            u32 p_def = 0xFFFFFFFFU;
            u32 vis   = 0xFFFFFFFFU;
        };
        ViPowerLog vi_log_boot = {};
        ViPowerLog vi_log_preql = {};

        auto try_vi_power_on = [&](const char *tag, ViPowerLog &out) {
            /* Give vi time after registering "vi:m" to finish display setup (0x5da44..0x5ddbc). */
            os::SleepThread(TimeSpan::FromMilliSeconds(250));

            ::Result vrc = 0xFFFFFFFFU;
            for (int attempt = 0; attempt < 5; ++attempt) {
                vrc = ::viInitialize(ViServiceType_Manager);
                if (vrc == 0) {
                    break;
                }
                os::SleepThread(TimeSpan::FromMilliSeconds(100));
            }
            out.init = static_cast<u32>(vrc);

            if (vrc == 0) {
                ViDisplay disp_int = {};
                ::Result d_int = 0xFFFFFFFFU;
                for (int attempt = 0; attempt < 3; ++attempt) {
                    d_int = ::viOpenDisplay("Internal", std::addressof(disp_int));
                    if (d_int == 0) {
                        break;
                    }
                    os::SleepThread(TimeSpan::FromMilliSeconds(100));
                }
                out.d_int = static_cast<u32>(d_int);
                if (d_int == 0) {
                    ::Result p_int = 0xFFFFFFFFU;
                    for (int attempt = 0; attempt < 3; ++attempt) {
                        p_int = ::viSetDisplayPowerState(std::addressof(disp_int), ViPowerState_On);
                        if (p_int == 0) {
                            break;
                        }
                        os::SleepThread(TimeSpan::FromMilliSeconds(100));
                    }
                    out.p_int = static_cast<u32>(p_int);
                    ::viCloseDisplay(std::addressof(disp_int));
                }

                ViDisplay disp_def = {};
                ::Result d_def = 0xFFFFFFFFU;
                for (int attempt = 0; attempt < 3; ++attempt) {
                    d_def = ::viOpenDefaultDisplay(std::addressof(disp_def));
                    if (d_def == 0) {
                        break;
                    }
                    os::SleepThread(TimeSpan::FromMilliSeconds(100));
                }
                out.d_def = static_cast<u32>(d_def);
                if (d_def == 0) {
                    ::Result p_def = 0xFFFFFFFFU;
                    for (int attempt = 0; attempt < 3; ++attempt) {
                        p_def = ::viSetDisplayPowerState(std::addressof(disp_def), ViPowerState_On);
                        if (p_def == 0) {
                            break;
                        }
                        os::SleepThread(TimeSpan::FromMilliSeconds(100));
                    }
                    out.p_def = static_cast<u32>(p_def);
                    ::viCloseDisplay(std::addressof(disp_def));
                }

                ::Result crc = ::viSetContentVisibility(true);
                out.vis = static_cast<u32>(crc);
                ::viExit();
            }

            char msg[160];
            util::SNPrintf(msg, sizeof(msg),
                "[BOOT2_CRIT] VI(%s): init=0x%x int=0x%x/0x%x def=0x%x/0x%x vis=0x%x\n",
                tag, out.init, out.d_int, out.p_int, out.d_def, out.p_def, out.vis);
            (void)svc::OutputDebugString(msg, std::strlen(msg));
        };

        if (has_vi) {
            try_vi_power_on("boot", vi_log_boot);
        }

        /* Launch Pgl */
        os::ProcessId pgl_pid = os::InvalidProcessId;
        LaunchProgram(std::addressof(pgl_pid), ncm::ProgramLocation::Make(ncm::SystemProgramId::Pgl, ncm::StorageId::None), 0);
        for (int i = 0; i < 50; i++) {
            bool has_pgl = false;
            if (R_SUCCEEDED(sm::HasService(std::addressof(has_pgl), sm::ServiceName::Encode("pgl"))) && has_pgl) break;
            os::SleepThread(TimeSpan::FromMilliSeconds(20));
        }

        /* Launch SSL */
        os::ProcessId ssl_pid = os::InvalidProcessId;
        LaunchProgram(std::addressof(ssl_pid), ncm::ProgramLocation::Make(ncm::SystemProgramId::Ssl, ncm::StorageId::None), 0);
        for (int i = 0; i < 50; i++) {
            bool has_ssl = false;
            if (R_SUCCEEDED(sm::HasService(std::addressof(has_ssl), sm::ServiceName::Encode("ssl"))) && has_ssl) break;
            os::SleepThread(TimeSpan::FromMilliSeconds(20));
        }

        /* Phase 6: Core Runtime Dependencies for Qlaunch */
        os::ProcessId acc_pid = os::InvalidProcessId;
        LaunchProgram(std::addressof(acc_pid), ncm::ProgramLocation::Make(ncm::SystemProgramId::Account, ncm::StorageId::None), 0);
        bool has_acc = false;
        for (int i = 0; i < 100; i++) {
            if (R_SUCCEEDED(sm::HasService(std::addressof(has_acc), sm::ServiceName::Encode("acc:u0"))) && has_acc) {
                (void)svc::OutputDebugString("[BOOT2_CRIT] *** acc:u0 REGISTERED BY ACCOUNT! ***\n", 49);
                break;
            }
            os::SleepThread(TimeSpan::FromMilliSeconds(20));
        }

        os::ProcessId ns_pid = os::InvalidProcessId;
        LaunchProgram(std::addressof(ns_pid), ncm::ProgramLocation::Make(ncm::SystemProgramId::Ns, ncm::StorageId::None), 0);
        bool has_ns = false;
        for (int i = 0; i < 150; i++) {
            if (R_SUCCEEDED(sm::HasService(std::addressof(has_ns), sm::ServiceName::Encode("ns:am2"))) && has_ns) {
                (void)svc::OutputDebugString("[BOOT2_CRIT] *** ns:am2 REGISTERED BY NS! ***\n", 45);
                break;
            }
            os::SleepThread(TimeSpan::FromMilliSeconds(20));
        }

        (void)svc::OutputDebugString("[BOOT2] Launching am (0100000000000023)...\n", 43);

        os::ProcessId am_pid = os::InvalidProcessId;
        LaunchProgram(std::addressof(am_pid), ncm::ProgramLocation::Make(ncm::SystemProgramId::Am, ncm::StorageId::None), 0);
        bool has_am = false;
        for (int i = 0; i < 1000; i++) {
            bool has_ae = false;
            bool has_oe = false;
            bool has_idle = false;
            bool has_omm = false;
            (void)sm::HasService(std::addressof(has_ae), sm::ServiceName::Encode("appletAE"));
            (void)sm::HasService(std::addressof(has_oe), sm::ServiceName::Encode("appletOE"));
            (void)sm::HasService(std::addressof(has_idle), sm::ServiceName::Encode("idle:sys"));
            (void)sm::HasService(std::addressof(has_omm), sm::ServiceName::Encode("omm"));

            if (has_ae || has_oe) {
                has_am = true;
                char msg[96];
                util::SNPrintf(msg, sizeof(msg), "[BOOT2_CRIT] *** AM REGISTERED (iter %d, ae=%d, oe=%d)! ***\n", i, has_ae ? 1 : 0, has_oe ? 1 : 0);
                (void)svc::OutputDebugString(msg, std::strlen(msg));
                break;
            }
            if (i > 0 && (i % 25) == 0) {
                char wait_msg[80];
                util::SNPrintf(wait_msg, sizeof(wait_msg), "[BOOT2] wait am i=%d/1000 (%ds) ae=%d oe=%d id=%d om=%d\n",
                    i, i / 25, has_ae ? 1 : 0, has_oe ? 1 : 0, has_idle ? 1 : 0, has_omm ? 1 : 0);
                (void)svc::OutputDebugString(wait_msg, std::strlen(wait_msg));
            }
            os::SleepThread(TimeSpan::FromMilliSeconds(40));
        }
        if (!has_am) {
            const char msg_am_timeout[] = "\n[BOOT2_ERR] AM timeout waiting for appletAE/OE! HALTING TO INSPECT AM STATE...\n";
            (void)svc::OutputDebugString(msg_am_timeout, sizeof(msg_am_timeout) - 1);
            {
                char hud[128];
                util::SNPrintf(hud, sizeof(hud), "[STATUS_HUD] FL:%s VI:%s AM:NO QL:PAUSE\n",
                    has_disp ? "OK" : "NO",
                    has_vi   ? "OK" : "NO");
                (void)svc::OutputDebugString(hud, std::strlen(hud));
            }
            while (true) {
                os::SleepThread(TimeSpan::FromSeconds(1));
            }
        }

        /* Re-assert display power-on right before qlaunch in case am/omm modified power state. */
        if (has_vi) {
            try_vi_power_on("preql", vi_log_preql);
        }

        /* Phase 7: Launch Qlaunch (Home Menu) */
        {
            char hud[128];
            util::SNPrintf(hud, sizeof(hud), "[STATUS_HUD] FL:%s VI:%s AM:%s QL:WAIT\n",
                has_disp ? "OK" : "NO",
                has_vi   ? "OK" : "NO",
                has_am   ? "OK" : "NO");
            (void)svc::OutputDebugString(hud, std::strlen(hud));
        }
        (void)svc::OutputDebugString("[STATUS_HUD] LAUNCHING QLAUNCH!\n", 32);
        (void)svc::OutputDebugString("[BOOT2_CRIT] >>> Launching qlaunch (0100000000001000)...\n", 57);

        os::ProcessId ql_pid = os::InvalidProcessId;
        LaunchProgram(std::addressof(ql_pid), ncm::ProgramLocation::Make(ncm::SystemAppletId::Qlaunch, ncm::StorageId::None), 0);
        {
            char msg[96];
            if (ql_pid != os::InvalidProcessId) {
                util::SNPrintf(msg, sizeof(msg), "[BOOT2_CRIT] QLAUNCH SUCCESS -> PID %lu\n", static_cast<unsigned long>(ql_pid.value));
            } else {
                util::SNPrintf(msg, sizeof(msg), "[BOOT2_CRIT] QLAUNCH LAUNCH FAILED!\n");
            }
            (void)svc::OutputDebugString(msg, std::strlen(msg));
        }
        {
            char summary[128];
            util::SNPrintf(summary, sizeof(summary), "[BOOT2_SUM] NS=%lu AM=%lu QL=%lu\n",
                static_cast<unsigned long>(ns_pid.value),
                static_cast<unsigned long>(am_pid.value),
                static_cast<unsigned long>(ql_pid.value));
            (void)svc::OutputDebugString(summary, std::strlen(summary));
            if (ql_pid != os::InvalidProcessId) {
                const char msg_complete[] = "[BOOT2_CRIT] *** QLAUNCH IS ACTIVE AND RUNNING! ***\n";
                (void)svc::OutputDebugString(msg_complete, sizeof(msg_complete) - 1);
            }
        }
        /* Update persistent on-screen HUD with final status */
        {
            char hud[128];
            util::SNPrintf(hud, sizeof(hud), "[STATUS_HUD] FL:%s VI:%s AM:%s QL:%lu\n",
                has_disp ? "OK" : "NO",
                has_vi   ? "OK" : "NO",
                has_am   ? "OK" : "NO",
                static_cast<unsigned long>(ql_pid.value));
            (void)svc::OutputDebugString(hud, std::strlen(hud));
        }

        const char msg_all_done[] = "[BOOT2] ALL SYSTEM MODULES & QLAUNCH INITIALIZED!\n";
        (void)svc::OutputDebugString(msg_all_done, sizeof(msg_all_done) - 1);

        os::SleepThread(TimeSpan::FromSeconds(4));
        {
            char vi_sum[160];
            util::SNPrintf(vi_sum, sizeof(vi_sum),
                "[BOOT2_VI] b:i=%x,int=%x/%x,def=%x/%x p:i=%x,int=%x/%x,def=%x/%x\n",
                vi_log_boot.init, vi_log_boot.d_int, vi_log_boot.p_int, vi_log_boot.d_def, vi_log_boot.p_def,
                vi_log_preql.init, vi_log_preql.d_int, vi_log_preql.p_int, vi_log_preql.d_def, vi_log_preql.p_def);
            (void)svc::OutputDebugString(vi_sum, std::strlen(vi_sum));
        }
        #else
        /* Launch the usb system module, if we haven't already. */
        if (!IsUsbRequiredToMountSdCard()) {
            LaunchProgram(nullptr, ncm::ProgramLocation::Make(ncm::SystemProgramId::Usb, ncm::StorageId::BuiltInSystem), 0);
        }

        /* Activate the system fs content storage. */
        ncm::ActivateFsContentStorage(fs::ContentStorageId::System);

        /* Find out whether we are maintenance mode. */
        const bool maintenance = IsMaintenanceMode();
        if (maintenance) {
            pm::bm::SetMaintenanceBoot();
        }

        /* Check for and forward declare non-atmosphere mitm modules. */
        DetectAndDeclareFutureMitms();

        /* Decide whether to launch tma or htc. */
        if (IsHtcEnabled()) {
            LaunchProgram(nullptr, ncm::ProgramLocation::Make(ncm::SystemProgramId::Htc,      ncm::StorageId::None), 0);
            LaunchProgram(nullptr, ncm::ProgramLocation::Make(ncm::SystemProgramId::Cs,       ncm::StorageId::None), 0);
            LaunchProgram(nullptr, ncm::ProgramLocation::Make(ncm::SystemProgramId::DmntGen2, ncm::StorageId::None), 0);
        } else if (IsStandaloneGdbstubEnabled()) {
            LaunchProgram(nullptr, ncm::ProgramLocation::Make(ncm::SystemProgramId::DmntGen2, ncm::StorageId::None), 0);
            LaunchProgram(nullptr, ncm::ProgramLocation::Make(ncm::SystemProgramId::Tma,  ncm::StorageId::BuiltInSystem), 0);
        } else {
            LaunchProgram(nullptr, ncm::ProgramLocation::Make(ncm::SystemProgramId::Dmnt, ncm::StorageId::None), 0);
            LaunchProgram(nullptr, ncm::ProgramLocation::Make(ncm::SystemProgramId::Tma,  ncm::StorageId::BuiltInSystem), 0);
        }

        /* Decide whether to launch atmosphere or nintendo's log manager. */
        if (IsAtmosphereLogManagerEnabled()) {
            LaunchProgram(nullptr, ncm::ProgramLocation::Make(ncm::AtmosphereProgramId::AtmosphereLogManager, ncm::StorageId::None), 0);
        } else {
            LaunchProgram(nullptr, ncm::ProgramLocation::Make(ncm::SystemProgramId::LogManager, ncm::StorageId::BuiltInSystem), 0);
        }

        /* Launch additional programs. */
        if (maintenance) {
            LaunchList(AdditionalMaintenanceLaunchPrograms, NumAdditionalMaintenanceLaunchPrograms);
            /* Starting in 7.0.0, npns is launched during maintenance boot. */
            if (hos::GetVersion() >= hos::Version_7_0_0) {
                LaunchProgram(nullptr, ncm::ProgramLocation::Make(ncm::SystemProgramId::Npns, ncm::StorageId::BuiltInSystem), 0);
            }
        } else {
            LaunchList(AdditionalLaunchPrograms, NumAdditionalLaunchPrograms);
        }

        /* Prior to 12.0.0, boot2 was responsible for launching grc and migration. */
        if (hos::GetVersion() < hos::Version_12_0_0) {
            LaunchProgram(nullptr, ncm::ProgramLocation::Make(ncm::SystemProgramId::Grc, ncm::StorageId::BuiltInSystem), 0);
            LaunchProgram(nullptr, ncm::ProgramLocation::Make(ncm::SystemProgramId::Migration, ncm::StorageId::BuiltInSystem), 0);
        }

        /* Launch atmosphere's applet memory service program. */
        LaunchProgram(nullptr, ncm::ProgramLocation::Make(ncm::AtmosphereProgramId::AtmosphereMemlet, ncm::StorageId::None), 0);

        /* Launch user programs off of the SD. */
        LaunchFlaggedProgramsOnSdCard();
        #endif

        const char msg3[] = "[BOOT2] LaunchPostSdCardBootPrograms Complete! System Running!\n";
        (void)svc::OutputDebugString(msg3, sizeof(msg3) - 1);
    }

}
