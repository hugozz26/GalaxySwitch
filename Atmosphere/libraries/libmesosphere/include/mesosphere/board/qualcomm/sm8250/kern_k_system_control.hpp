/*
 * kern_k_system_control.hpp
 * Qualcomm Snapdragon 865 (SM8250) System Control Header
 * Horizon OS Port Project
 */

#pragma once
#include <mesosphere/kern_common.hpp>
#include <mesosphere/kern_k_system_control_base.hpp>

namespace ams::kern::board::qualcomm::sm8250 {

    class KSystemControl : public KSystemControlBase {
        public:
            /* This can be overridden as needed. */
            static constexpr size_t SecureAppletMemorySize = 0;
        public:
            class Init : public KSystemControlBase::Init {
                private:
                    friend class KSystemControlBase::Init;
                private:
                    static void CpuOnImpl(u64 core_id, uintptr_t entrypoint, uintptr_t arg);
                public:
                    /* Initialization. */
                    static size_t GetRealMemorySize() { return 4_GB; }
                    static size_t GetIntendedMemorySize() { return 4_GB; }
                    static bool ShouldIncreaseThreadResourceLimit() { return false; }
                    static size_t GetApplicationPoolSize() { return 1536_MB; }
                    static size_t GetAppletPoolSize() { return 1024_MB; }
                    static size_t GetMinimumNonSecureSystemPoolSize() { return 64_MB; }
                    static u8 GetDebugLogUartPort() { return 0; }

                    /* Randomness. */
                    static void GenerateRandom(u64 *dst, size_t count);
                    static u64  GenerateRandomRange(u64 min, u64 max);
            };
        public:
            /* User access. */
            static void CallSecureMonitorFromUser(ams::svc::lp64::SecureMonitorArguments *args);
            static void ConfigureKTargetSystem();
            static void InitializePhase1();
            static void InitializePhase2();
            static u32  GetCreateProcessMemoryPool();
            static void SleepSystem();
            NORETURN static void StopSystem(void *arg);
    };

}
