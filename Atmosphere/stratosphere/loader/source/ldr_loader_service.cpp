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
#include "ldr_argument_store.hpp"
#include "ldr_content_management.hpp"
#include "ldr_development_manager.hpp"
#include "ldr_process_creation.hpp"
#include "ldr_launch_record.hpp"
#include "ldr_loader_service.hpp"

namespace ams::ldr {

    namespace {

        constinit ArgumentStore g_argument_store;

        bool IsValidProgramAttributes(const ldr::ProgramAttributes &attrs) {
            /* Check that the attributes are valid; on NX, this means Platform = NX + no content attrs. */
            if (attrs.platform != ncm::ContentMetaPlatform::Nx) {
                return false;
            }
            if (attrs.content_attributes != fs::ContentAttributes_None) {
                return false;
            }

            return true;
        }

    }


    Result LoaderService::CreateProcess(os::NativeHandle *out, PinId pin_id, u32 flags, os::NativeHandle resource_limit, const ProgramAttributes &attrs) {
        char cp_msg[128];
        util::SNPrintf(cp_msg, sizeof(cp_msg), "[LDR] SvcCreateProc(pin=%u) ENTER\n", static_cast<unsigned int>(pin_id.value));
        (void)::ams::svc::OutputDebugString(cp_msg, std::strlen(cp_msg));

        /* Check that the program attributes are valid. */
        R_UNLESS(IsValidProgramAttributes(attrs), ldr::ResultInvalidProgramAttributes());

        /* Get the location and override status. */
        ncm::ProgramLocation loc;
        cfg::OverrideStatus override_status;
        auto pin_loc_res = ldr::GetProgramLocationAndOverrideStatusFromPinId(std::addressof(loc), std::addressof(override_status), pin_id);
        if (R_FAILED(pin_loc_res)) {
            util::SNPrintf(cp_msg, sizeof(cp_msg), "[LDR_ERR] GetLocFromPinId(pin=%u) failed rc=0x%x\n", static_cast<unsigned int>(pin_id.value), pin_loc_res.GetValue());
            (void)::ams::svc::OutputDebugString(cp_msg, std::strlen(cp_msg));
            R_THROW(pin_loc_res);
        }

        /* Get the program path. */
        char path[fs::EntryNameLengthMax];
        auto path_res = GetProgramPath(path, sizeof(path), loc, attrs);
        if (R_FAILED(path_res)) {
            util::SNPrintf(cp_msg, sizeof(cp_msg), "[LDR_ERR] GetProgPath(0x%016lx) failed rc=0x%x\n", loc.program_id.value, path_res.GetValue());
            (void)::ams::svc::OutputDebugString(cp_msg, std::strlen(cp_msg));
            R_THROW(path_res);
        }
        path[sizeof(path) - 1] = '\x00';

        /* Create the process. */
        auto cp_res = ldr::CreateProcess(out, pin_id, loc, override_status, path, g_argument_store.Get(loc.program_id), flags, resource_limit, attrs);
        util::SNPrintf(cp_msg, sizeof(cp_msg), "[LDR] SvcCreateProc(0x%016lx) rc=0x%x\n", loc.program_id.value, cp_res.GetValue());
        (void)::ams::svc::OutputDebugString(cp_msg, std::strlen(cp_msg));
        R_RETURN(cp_res);
    }

    Result LoaderService::GetProgramInfo(ProgramInfo *out, cfg::OverrideStatus *out_status, const ncm::ProgramLocation &loc, const ProgramAttributes &attrs) {
        /* Check that the program attributes are valid. */
        R_UNLESS(IsValidProgramAttributes(attrs), ldr::ResultInvalidProgramAttributes());

        ProgramInfo local_info{};
        ProgramInfo *info_ptr = (out != nullptr) ? out : &local_info;

        /* Zero output. */
        std::memset(info_ptr, 0, sizeof(*info_ptr));

        /* Get the program path. */
        char path[fs::EntryNameLengthMax];
        R_TRY(GetProgramPath(path, sizeof(path), loc, attrs));
        path[sizeof(path) - 1] = '\x00';

        /* Get the program info. */
        char gpi_msg[128];
        util::SNPrintf(gpi_msg, sizeof(gpi_msg), "[LDR] GetProgramInfo(0x%016lx)\n", loc.program_id.value);
        (void)::ams::svc::OutputDebugString(gpi_msg, std::strlen(gpi_msg));

        cfg::OverrideStatus status;
        auto gpi_res = ldr::GetProgramInfo(info_ptr, std::addressof(status), loc, path, attrs);
        if (R_FAILED(gpi_res)) {
            util::SNPrintf(gpi_msg, sizeof(gpi_msg), "[LDR_ERR] ldr::GetProgramInfo failed rc=0x%x\n", gpi_res.GetValue());
            (void)::ams::svc::OutputDebugString(gpi_msg, std::strlen(gpi_msg));
            R_THROW(gpi_res);
        }

        if (loc.program_id != info_ptr->program_id) {
            /* Redirect the program path. */
            const ncm::ProgramLocation new_loc = ncm::ProgramLocation::Make(info_ptr->program_id, static_cast<ncm::StorageId>(loc.storage_id));
            R_TRY(RedirectProgramPath(path, sizeof(path), new_loc));

            /* Update the arguments, as needed. */
            if (const auto *entry = g_argument_store.Get(loc.program_id); entry != nullptr) {
                R_TRY(g_argument_store.Set(new_loc.program_id, entry->argument, entry->argument_size));
            }
        }

        /* If we should, set the output status. */
        if (out_status != nullptr) {
            *out_status = status;
        }

        util::SNPrintf(gpi_msg, sizeof(gpi_msg), "[LDR] GetProgramInfo(0x%016lx) OK!\n", loc.program_id.value);
        (void)::ams::svc::OutputDebugString(gpi_msg, std::strlen(gpi_msg));
        R_SUCCEED();
    }

    Result LoaderService::PinProgram(PinId *out, const ncm::ProgramLocation &loc, const cfg::OverrideStatus &status) {
        char pin_msg[128];
        util::SNPrintf(pin_msg, sizeof(pin_msg), "[LDR] PinProgram(0x%016lx)\n", loc.program_id.value);
        (void)::ams::svc::OutputDebugString(pin_msg, std::strlen(pin_msg));

        if (out != nullptr) {
            *out = {};
        }
        auto pin_res = ldr::PinProgram(out, loc, status);
        util::SNPrintf(pin_msg, sizeof(pin_msg), "[LDR] PinProgram(0x%016lx) rc=0x%x (pin=%u)\n", loc.program_id.value, pin_res.GetValue(), out ? static_cast<unsigned int>(out->value) : 0);
        (void)::ams::svc::OutputDebugString(pin_msg, std::strlen(pin_msg));
        R_RETURN(pin_res);
    }

    Result LoaderService::UnpinProgram(PinId id) {
        R_RETURN(ldr::UnpinProgram(id));
    }

    Result LoaderService::SetProgramArgument(ncm::ProgramId program_id, const void *argument, size_t size) {
        R_RETURN(g_argument_store.Set(program_id, argument, size));
    }

    Result LoaderService::FlushArguments() {
        R_RETURN(g_argument_store.Flush());
    }

    Result LoaderService::GetProcessModuleInfo(u32 *out_count, ModuleInfo *out, size_t max_out_count, os::ProcessId process_id) {
        if (out_count != nullptr) {
            *out_count = 0;
        }
        if (out != nullptr && max_out_count > 0) {
            std::memset(out, 0, max_out_count * sizeof(*out));
        }
        R_RETURN(ldr::GetProcessModuleInfo(out_count, out, max_out_count, process_id));
    }

    Result LoaderService::RegisterExternalCode(os::NativeHandle *out, ncm::ProgramId program_id) {
        R_RETURN(fssystem::CreateExternalCode(out, program_id));
    }

    void LoaderService::UnregisterExternalCode(ncm::ProgramId program_id) {
        fssystem::DestroyExternalCode(program_id);
    }

    void LoaderService::HasLaunchedBootProgram(bool *out, ncm::ProgramId program_id) {
        if (out != nullptr) {
            *out = ldr::HasLaunchedBootProgram(program_id);
        }
    }

    Result LoaderService::SetEnabledProgramVerification(bool enabled) {
        ldr::SetEnabledProgramVerification(enabled);
        R_SUCCEED();
    }

}
