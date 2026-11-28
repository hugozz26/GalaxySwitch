/*
 * kern_k_system_control.cpp
 * Qualcomm Snapdragon 865 (SM8250) System Control Implementation
 * Horizon OS Port Project
 */

#include <mesosphere.hpp>

namespace ams::kern::board::qualcomm::sm8250 {

    void KSystemControl::Init::CpuOnImpl(u64 core_id, uintptr_t entrypoint, uintptr_t arg) {
        /* On Samsung Knox / SM8250 bringup, bypass SMC PSCI calls to prevent TrustZone lockup.
         * Secondary cores will be enabled once single-core bringup and userland are verified.
         */
        MESOSPHERE_UNUSED(core_id, entrypoint, arg);
    }

    void KSystemControl::Init::GenerateRandom(u64 *dst, size_t count) {
        /* Pseudo-random generation via Xorshift64 seeded with ARM generic timer counter */
        static uint64_t seed = 0x55AA55AA12345678ul;
        if (seed == 0x55AA55AA12345678ul) {
            uint64_t pct;
            __asm__ volatile("mrs %0, cntpct_el0" : "=r"(pct));
            seed ^= pct;
        }

        for (size_t i = 0; i < count; ++i) {
            seed ^= seed << 13;
            seed ^= seed >> 7;
            seed ^= seed << 17;
            dst[i] = seed;
        }
    }

    u64 KSystemControl::Init::GenerateRandomRange(u64 min, u64 max) {
        if (max <= min) {
            return min;
        }
        u64 val;
        GenerateRandom(&val, 1);
        return min + (val % (max - min));
    }

    void KSystemControl::CallSecureMonitorFromUser(ams::svc::lp64::SecureMonitorArguments *args) {
        u32 func_id = static_cast<u32>(args->r[0]);
        switch (func_id) {
            case 0xC3000002: { /* FunctionId::GetConfig */
                u32 key = static_cast<u32>(args->r[1]);
                switch (key) {
                    case 1:  /* DisableProgramVerification */
                        args->r[1] = 1;
                        break;
                    case 2:  /* DramId */
                    case 3:  /* SecurityEngineInterruptNumber */
                    case 4:  /* FuseVersion */
                        args->r[1] = 0;
                        break;
                    case 5:  /* HardwareType */
                        args->r[1] = 0; /* Icosa (Original Switch) */
                        break;
                    case 6:  /* HardwareState */
                        args->r[1] = 1; /* Production */
                        break;
                    case 7:  /* IsRecoveryBoot */
                        args->r[1] = 0;
                        break;
                    case 8:  /* DeviceId */
                        args->r[1] = 0x12345678ULL;
                        break;
                    case 9:  /* BootReason */
                    case 10: /* MemoryMode */
                        args->r[1] = 0;
                        break;
                    case 11: /* IsDevelopmentFunctionEnabled */
                        args->r[1] = 1;
                        break;
                    case 14: /* RetailInteractiveDisplayState */
                        args->r[1] = 0; /* Disabled */
                        break;
                    case 65000: /* ExosphereApiVersion */
                    case 65011: /* ExosphereSupportedHosVersion */
                    case 65012: /* ExosphereApproximateApiVersion */
                        /* Dynamic: Major=1, Minor=11, Micro=2, MasterKeyRev=0x10, TargetFirmware=TargetFirmware_Current */
                        args->r[1] = (static_cast<u64>(ATMOSPHERE_RELEASE_VERSION_MAJOR) << 56) |
                                     (static_cast<u64>(ATMOSPHERE_RELEASE_VERSION_MINOR) << 48) |
                                     (static_cast<u64>(ATMOSPHERE_RELEASE_VERSION_MICRO) << 40) |
                                     (0x10ULL << 32) |
                                     static_cast<u64>(ams::TargetFirmware_Current);
                        break;
                    default:
                        args->r[1] = 0;
                        break;
                }
                args->r[0] = 0; /* ResultSuccess */
                break;
            }
            case 0xC3000401: { /* FunctionId::SetConfig */
                args->r[0] = 0; /* ResultSuccess */
                args->r[1] = 0; /* AsyncOperationKey */
                break;
            }
            case 0xC3000006: { /* FunctionId::GenerateRandomBytes */
                size_t size = static_cast<size_t>(args->r[1]);
                size_t count = (size + 7) / 8;
                u64 rand_buf[8] = {};
                Init::GenerateRandom(rand_buf, std::min(count, size_t(8)));
                std::memcpy(std::addressof(args->r[1]), rand_buf, std::min(size, sizeof(rand_buf)));
                args->r[0] = 0; /* ResultSuccess */
                break;
            }
            default: {
                args->r[0] = 0; /* Stub success for generic SMC requests */
                break;
            }
        }
    }

    void KSystemControl::ConfigureKTargetSystem() {
        volatile auto *ts = const_cast<volatile KTargetSystem::KTargetSystemData *>(std::addressof(KTargetSystem::s_data));
        ts->is_not_debug_mode               = false;
        ts->disable_debug_logging           = false;
        ts->disable_debug_memory_fill       = true;
        ts->disable_user_exception_handlers = false;
        ts->disable_dynamic_resource_limits = false;
        ts->disable_user_pmu_access         = false;
        ts->disable_kernel_debugging        = false;
    }

    void KSystemControl::InitializePhase1() {
        KTargetSystem::SetInitialized();
        u64 seed;
        Init::GenerateRandom(std::addressof(seed), 1);
        KSystemControlBase::InitializePhase1Base(seed);
    }

    void KSystemControl::InitializePhase2() {
        KSystemControlBase::InitializePhase2();
    }

    u32 KSystemControl::GetCreateProcessMemoryPool() {
        return KMemoryManager::Pool_Application;
    }

    void KSystemControl::SleepSystem() {
        __asm__ __volatile__("msr daifset, #0xf" ::: "memory");
        while (true) {
            __asm__ __volatile__("wfi" ::: "memory");
        }
    }

    NORETURN void KSystemControl::StopSystem(void *arg) {
        MESOSPHERE_UNUSED(arg);
        /* On SM8250 panic, halt cleanly with all interrupts disabled */
        __asm__ __volatile__("msr daifset, #0xf" ::: "memory");
        while (true) {
            __asm__ __volatile__("wfi" ::: "memory");
        }
    }

}
