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
#if defined(ATMOSPHERE_OS_HORIZON)
#include "mitm_pm.os.horizon.h"
#endif

namespace ams::mitm::pm {

    /* PM API. */
    #if defined(ATMOSPHERE_OS_HORIZON)
    void Initialize() {
        #if defined(ATMOSPHERE_BOARD_QUALCOMM_SM8250)
        /* On Qualcomm SM8250, do NOT call smGetService for mitm:pm to prevent SM deferral hang */
        #else
        R_ABORT_UNLESS(amsMitmPmInitialize());
        #endif
    }

    void Finalize() {
        #if defined(ATMOSPHERE_BOARD_QUALCOMM_SM8250)
        /* No-op */
        #else
        amsMitmPmExit();
        #endif
    }

    Result PrepareLaunchProgram(u64 *out, ncm::ProgramId program_id, const cfg::OverrideStatus &status, bool is_application) {
        #if defined(ATMOSPHERE_BOARD_QUALCOMM_SM8250)
        AMS_UNUSED(program_id, status, is_application);
        if (out) {
            *out = 0;
        }
        R_SUCCEED();
        #else
        static_assert(sizeof(status) == sizeof(CfgOverrideStatus), "CfgOverrideStatus definition!");
        R_RETURN(amsMitmPmPrepareLaunchProgram(out, program_id.value, reinterpret_cast<const CfgOverrideStatus *>(std::addressof(status)), is_application));
        #endif
    }
    #endif

}
