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

namespace ams::kern::arch::arm64 {

    void KSupervisorPageTable::Initialize(s32 core_id) {
        /* Ensure that sctlr_el1 has the wxn bit set. */
        #if defined(ATMOSPHERE_BOARD_QUALCOMM_SM8250)
        if (!cpu::SystemControlRegisterAccessor().GetWxn()) {
            cpu::SetSctlrEl1(cpu::GetSctlrEl1() | (1ULL << 19));
            cpu::InstructionMemoryBarrier();
        }
        #else
        MESOSPHERE_ABORT_UNLESS(cpu::SystemControlRegisterAccessor().GetWxn());
        #endif

        /* Invalidate the entire TLB. */
        cpu::InvalidateEntireTlb();

        /* If core 0, initialize our base page table. */
        if (core_id == 0) {
            /* TODO: constexpr defines. */
            const u64 ttbr1 = cpu::GetTtbr1El1() & 0xFFFFFFFFFFFFul;
            const u64 kernel_vaddr_start = 0xFFFFFF8000000000ul;
            const u64 kernel_vaddr_end   = 0xFFFFFFFFFFE00000ul;
            void *table = GetVoidPointer(KPageTableBase::GetLinearMappedVirtualAddress(ttbr1));
            m_page_table.InitializeForKernel(table, kernel_vaddr_start, kernel_vaddr_end);
        }
    }

}
