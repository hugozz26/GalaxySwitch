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
#include "../os/impl/os_rng_manager.hpp"

namespace ams::os {

    void Initialize();

}

#if defined(ATMOSPHERE_OS_HORIZON)
extern "C" {

    /* Provide libnx address space allocation shim. */
    uintptr_t __libnx_virtmem_rng(void) {
        return static_cast<uintptr_t>(::ams::os::impl::GetRngManager().GenerateRandomU64());
    }

}
#endif

namespace ams::hos {

    namespace {

        bool CanAllowTemporaryApproximateVersion() {
            /* Check if we're a program that can use a temporary approximate version. */
            const auto program_id = os::GetCurrentProgramId();

            return program_id == ncm::SystemProgramId::Pm   || /* Needed so that boot has permissions to use fsp-srv. */
                   program_id == ncm::SystemProgramId::Sm   || /* Needed so that boot can acquire fsp-srv. */
                   program_id == ncm::SystemProgramId::Boot || /* Needed so that boot can set the true target firmware. */
                   program_id == ncm::SystemProgramId::Spl  || /* Needed so that FS can complete initialization. */
                   program_id == ncm::SystemProgramId::Ncm;    /* Needed so that FS can determine where SystemVersion is located. */
        }

    }

    bool IsUnitTestProgramForSetVersion();
    void InitializeVersionInternal(bool allow_approximate);

    void InitializeForStratosphere() {
        const char m1[] = "  hos: os::Initialize()...\n";
        ::ams::svc::OutputDebugString(m1, sizeof(m1) - 1);

        /* Initialize the global os resource managers. This *must* be done before anything else in stratosphere. */
        os::Initialize();

        const char m2[] = "  hos: InitializeVersionInternal()...\n";
        ::ams::svc::OutputDebugString(m2, sizeof(m2) - 1);

        /* Initialize hos::Version API. */
        hos::InitializeVersionInternal(CanAllowTemporaryApproximateVersion());

        #if defined(ATMOSPHERE_OS_HORIZON)
        const char m3[] = "  hos: Check Mesosphere...\n";
        ::ams::svc::OutputDebugString(m3, sizeof(m3) - 1);

        /* Check that we're running under mesosphere. */
        AMS_ABORT_UNLESS(IsUnitTestProgramForSetVersion() || svc::IsKernelMesosphere());
        #endif

        const char m4[] = "  hos: Stratosphere OK!\n";
        ::ams::svc::OutputDebugString(m4, sizeof(m4) - 1);
    }

}
