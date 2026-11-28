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
#include <mesosphere.hpp>

namespace ams::kern::svc {

    void TraceSvcEntry(const u64 *data) {
        MESOSPHERE_KTRACE_SVC_ENTRY(GetCurrentThread().GetSvcId(), data[0], data[1], data[2], data[3], data[4], data[5], data[6], data[7]);
    }

    void TraceSvcExit(const u64 *data) {
        #if defined(ATMOSPHERE_BOARD_QUALCOMM_SM8250)
        /* Only log unexpected SVC failures on qlaunch (0100000000001000), ignoring normal Wait/Timeout/Arbitration results */
        if (data[0] != 0 && data[0] != 0xea01ULL && data[0] != 0xec01ULL && data[0] != 0xf601ULL) {
            const u8 svc_id = GetCurrentThread().GetSvcId();
            if (svc_id != 0x10 && svc_id != 0x1e) {
                KProcess *proc = GetCurrentProcessPointer();
                if (proc != nullptr && proc->GetProgramId() == 0x0100000000001000ULL) {
                    static u32 s_ql_svc_err_logs = 0;
                    if (s_ql_svc_err_logs < 24) {
                        s_ql_svc_err_logs++;
                        debug::ScreenConsolePrintf(0xFFFFAA55, "[QL:SVC_ERR] svc=0x%02x rc=0x%lx\n",
                            static_cast<unsigned int>(svc_id),
                            static_cast<unsigned long>(data[0]));
                    }
                }
            }
        }
        #endif
        MESOSPHERE_KTRACE_SVC_EXIT(GetCurrentThread().GetSvcId(), data[0], data[1], data[2], data[3], data[4], data[5], data[6], data[7]);
    }

}
