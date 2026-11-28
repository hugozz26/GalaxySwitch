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
#include "ldr_capabilities.hpp"
#include "ldr_content_management.hpp"
#include "ldr_development_manager.hpp"
#include "ldr_launch_record.hpp"
#include "ldr_meta.hpp"
#include "ldr_patcher.hpp"
#include "ldr_process_creation.hpp"
#include "ldr_ro_manager.hpp"

namespace ams::ldr {

    namespace {

        /* Convenience defines. */
        constexpr size_t SystemResourceSizeMax = 0x1FE00000;
        constexpr size_t AutoLoadModuleSizeMax = 0x800000000;

        /* Types. */
        enum NsoIndex {
            Nso_Rtld    =  0,
            Nso_Main    =  1,
            Nso_Wkc0    =  2,
            Nso_Wkc1    =  3,
            Nso_Wkc2    =  4,
            Nso_Wkc3    =  5,
            Nso_Wkc4    =  6,
            Nso_Wkc5    =  7,
            Nso_Wkc6    =  8,
            Nso_Wkc7    =  9,
            Nso_Wkc8    = 10,
            Nso_Wkc9    = 11,
            Nso_SubSdk0 = 12,
            Nso_SubSdk1 = 13,
            Nso_SubSdk2 = 14,
            Nso_SubSdk3 = 15,
            Nso_SubSdk4 = 16,
            Nso_SubSdk5 = 17,
            Nso_SubSdk6 = 18,
            Nso_SubSdk7 = 19,
            Nso_SubSdk8 = 20,
            Nso_SubSdk9 = 21,
            Nso_Sdk     = 22,
            Nso_Count,
        };

        constexpr inline const char *NsoPaths[Nso_Count] = {
            ENCODE_ATMOSPHERE_CODE_PATH("/rtld"),
            ENCODE_ATMOSPHERE_CODE_PATH("/main"),
            ENCODE_ATMOSPHERE_BDLL_PATH("/wkc0"),
            ENCODE_ATMOSPHERE_BDLL_PATH("/wkc1"),
            ENCODE_ATMOSPHERE_BDLL_PATH("/wkc2"),
            ENCODE_ATMOSPHERE_BDLL_PATH("/wkc3"),
            ENCODE_ATMOSPHERE_BDLL_PATH("/wkc4"),
            ENCODE_ATMOSPHERE_BDLL_PATH("/wkc5"),
            ENCODE_ATMOSPHERE_BDLL_PATH("/wkc6"),
            ENCODE_ATMOSPHERE_BDLL_PATH("/wkc7"),
            ENCODE_ATMOSPHERE_BDLL_PATH("/wkc8"),
            ENCODE_ATMOSPHERE_BDLL_PATH("/wkc9"),
            ENCODE_ATMOSPHERE_CODE_PATH("/subsdk0"),
            ENCODE_ATMOSPHERE_CODE_PATH("/subsdk1"),
            ENCODE_ATMOSPHERE_CODE_PATH("/subsdk2"),
            ENCODE_ATMOSPHERE_CODE_PATH("/subsdk3"),
            ENCODE_ATMOSPHERE_CODE_PATH("/subsdk4"),
            ENCODE_ATMOSPHERE_CODE_PATH("/subsdk5"),
            ENCODE_ATMOSPHERE_CODE_PATH("/subsdk6"),
            ENCODE_ATMOSPHERE_CODE_PATH("/subsdk7"),
            ENCODE_ATMOSPHERE_CODE_PATH("/subsdk8"),
            ENCODE_ATMOSPHERE_CODE_PATH("/subsdk9"),
            ENCODE_ATMOSPHERE_CODE_PATH("/sdk"),
        };

        constexpr const char *GetNsoPath(size_t idx) {
            AMS_ABORT_UNLESS(idx < Nso_Count);
            return NsoPaths[idx];
        }

        struct ProcessInfo {
            os::NativeHandle process_handle;
            uintptr_t code_address;
            size_t    total_size;
            uintptr_t args_address;
            size_t    args_size;
            uintptr_t nso_address[Nso_Count];
            size_t    nso_size[Nso_Count];
        };

        struct AutoLoadModuleInfo {
            bool has_rtld;
            bool has_main;
            bool has_sdk;
            bool has_subsdk;
            s8   nso_indices[Nso_Count];
        };

        struct AutoLoadModuleContext {
            NsoHeader *headers;
            int        nso_count;
            int        rtld_idx;
            int        main_nso_idx;
            int        sdk_nso_idx;
            AutoLoadModuleInfo ali;
            fs::FileHandle files[Nso_Count];
        };

        inline void CleanupAutoLoadContext(AutoLoadModuleContext &ctx) {
            for (int i = 0; i < ctx.nso_count; i++) {
                if (ctx.files[i].handle != nullptr) {
                    fs::CloseFile(ctx.files[i]);
                    ctx.files[i].handle = nullptr;
                }
            }
        }

        /* Global NSO header cache. */
        NsoHeader g_nso_headers[Nso_Count];

        /* Global Zstd decompression context. */
        alignas(8) u8 g_zstd_dctx_workspace[util::DecompressZstdWithBicWorkBufferSizeDefault];

        /* Page-aligned buffer for IPC file reads into Loader's own address space. */
        alignas(os::MemoryPageSize) u8 g_ipc_read_buffer[0x40000];

        Result ValidateProgramVersion(ncm::ProgramId program_id, u32 version) {
            /* No version verification is done before 8.1.0. */
            R_SUCCEED_IF(hos::GetVersion() < hos::Version_8_1_0);

            /* No verification is done if development. */
            R_SUCCEED_IF(IsDevelopmentForAntiDowngradeCheck());

            /* TODO: Anti-downgrade checking does not make very much sense for us. Should we do anything? */
            AMS_UNUSED(program_id, version);

            R_SUCCEED();
        }

        /* Helpers. */
        Result GetProgramInfoFromMeta(ProgramInfo *out, const Meta *meta) {
            if (out == nullptr) {
                R_SUCCEED();
            }

            /* Copy basic info. */
            out->main_thread_priority   = meta->npdm->main_thread_priority;
            out->default_cpu_id         = meta->npdm->default_cpu_id;
            out->main_thread_stack_size = meta->npdm->main_thread_stack_size;
            out->program_id             = meta->aci->program_id;

            /* Copy access controls. */
            size_t offset = 0;
#define COPY_ACCESS_CONTROL(source, which) \
            ({ \
                const size_t size = meta->source->which##_size; \
                R_UNLESS(offset + size <= sizeof(out->ac_buffer), ldr::ResultInternalError()); \
                out->source##_##which##_size = size; \
                std::memcpy(out->ac_buffer + offset, meta->source##_##which, size); \
                offset += size; \
            })

            /* Copy all access controls to buffer. */
            COPY_ACCESS_CONTROL(acid, sac);
            COPY_ACCESS_CONTROL(aci, sac);
            COPY_ACCESS_CONTROL(acid, fac);
            COPY_ACCESS_CONTROL(aci, fah);
#undef COPY_ACCESS_CONTROL

            /* Copy flags. */
            out->flags = MakeProgramInfoFlag(static_cast<const util::BitPack32 *>(meta->aci_kac), meta->aci->kac_size / sizeof(util::BitPack32));
            R_SUCCEED();
        }

        bool IsApplet(const Meta *meta) {
            return (MakeProgramInfoFlag(static_cast<const util::BitPack32 *>(meta->aci_kac), meta->aci->kac_size / sizeof(util::BitPack32)) & ProgramInfoFlag_ApplicationTypeMask) == ProgramInfoFlag_Applet;
        }

        bool IsApplication(const Meta *meta) {
            return (MakeProgramInfoFlag(static_cast<const util::BitPack32 *>(meta->aci_kac), meta->aci->kac_size / sizeof(util::BitPack32)) & ProgramInfoFlag_ApplicationTypeMask) == ProgramInfoFlag_Application;
        }

        Npdm::AddressSpaceType GetAddressSpaceType(const Meta *meta) {
            return static_cast<Npdm::AddressSpaceType>((meta->npdm->flags & Npdm::MetaFlag_AddressSpaceTypeMask) >> Npdm::MetaFlag_AddressSpaceTypeShift);
        }

        Acid::PoolPartition GetPoolPartition(const Meta *meta) {
            return static_cast<Acid::PoolPartition>((meta->acid->flags & Acid::AcidFlag_PoolPartitionMask) >> Acid::AcidFlag_PoolPartitionShift);
        }

        Result LoadAutoLoadHeaders(AutoLoadModuleContext &ctx, u32 acid_flags) {
            ::ams::svc::OutputDebugString("[LDR:H] START LoadAutoLoadHeaders\n", 33);
            /* Clear NSOs. */
            std::memset(g_nso_headers, 0, sizeof(g_nso_headers));
            ctx.headers      = g_nso_headers;
            ctx.nso_count    = 0;
            ctx.rtld_idx     = -1;
            ctx.main_nso_idx = -1;
            ctx.sdk_nso_idx  = -1;
            ctx.ali          = {};
            for (size_t i = 0; i < Nso_Count; i++) {
                ctx.files[i] = {};
            }

            for (size_t i = 0; i < Nso_Count; i++) {
                /* Only load browser DLLs if acid flags say to do so. */
                switch (i) {
                    case Nso_Wkc0:
                    case Nso_Wkc1:
                    case Nso_Wkc2:
                    case Nso_Wkc3:
                    case Nso_Wkc4:
                    case Nso_Wkc5:
                    case Nso_Wkc6:
                    case Nso_Wkc7:
                    case Nso_Wkc8:
                    case Nso_Wkc9:
                        if ((acid_flags & Acid::AcidFlag_LoadBrowserCoreDll) == 0) {
                            continue;
                        }
                        break;
                }

                /* SubSDK optimization: SubSDKs are strictly contiguous (0, 1, ...). */
                /* If subsdk0 doesn't exist, no subsequent subsdk can exist. */
                if (i > Nso_SubSdk0 && i <= Nso_SubSdk9 && !ctx.ali.has_subsdk) {
                    continue;
                }

                /* SDK optimization: SDK NSO is only valid when RTLD is present. */
                if (i == Nso_Sdk && !ctx.ali.has_rtld) {
                    continue;
                }

                char msg[96];
                util::SNPrintf(msg, sizeof(msg), "[LDR:H] [%zu] '%s'...\n", i, GetNsoPath(i));
                ::ams::svc::OutputDebugString(msg, std::strlen(msg));

                fs::FileHandle file;
                const auto open_res = fs::OpenFile(std::addressof(file), GetNsoPath(i), fs::OpenMode_Read);
                if (R_SUCCEEDED(open_res)) {
                    util::SNPrintf(msg, sizeof(msg), "[LDR:H] [%zu] Open OK, reading...\n", i);
                    ::ams::svc::OutputDebugString(msg, std::strlen(msg));

                    /* Read NSO header. */
                    size_t read_size = 0;
                    auto read_res = fs::ReadFile(std::addressof(read_size), file, 0, g_nso_headers + ctx.nso_count, sizeof(NsoHeader));
                    util::SNPrintf(msg, sizeof(msg), "[LDR:H] [%zu] Read res=0x%x sz=%zu\n", i, read_res.GetValue(), read_size);
                    ::ams::svc::OutputDebugString(msg, std::strlen(msg));

                    if (R_FAILED(read_res) || read_size != sizeof(NsoHeader)) {
                        fs::CloseFile(file);
                        R_TRY(read_res);
                        R_UNLESS_LOG(read_size == sizeof(NsoHeader), ldr::ResultInvalidNso(), "[ldr] NSO header truncated!\n");
                    }

                    /* Note nso is present. */
                    switch (i) {
                        case Nso_Rtld:
                            ctx.rtld_idx = ctx.nso_count;
                            ctx.ali.has_rtld = true;
                            break;
                        case Nso_Main:
                            ctx.main_nso_idx = ctx.nso_count;
                            ctx.ali.has_main = true;
                            break;
                        case Nso_SubSdk0:
                        case Nso_SubSdk1:
                        case Nso_SubSdk2:
                        case Nso_SubSdk3:
                        case Nso_SubSdk4:
                        case Nso_SubSdk5:
                        case Nso_SubSdk6:
                        case Nso_SubSdk7:
                        case Nso_SubSdk8:
                        case Nso_SubSdk9:
                            ctx.ali.has_subsdk = true;
                            break;
                        case Nso_Sdk:
                            ctx.sdk_nso_idx = ctx.nso_count;
                            ctx.ali.has_sdk = true;
                            break;
                    }
                    /* Keep open file handle for LoadAutoLoadModules */
                    ctx.files[ctx.nso_count] = file;
                    ctx.ali.nso_indices[ctx.nso_count] = static_cast<s8>(i);
                    ctx.nso_count++;
                } else {
                    /* SubSDK optimization: If any subsdk is missing, skip remaining subsdks */
                    if (i >= Nso_SubSdk0 && i <= Nso_SubSdk9) {
                        i = Nso_SubSdk9;
                    }
                }
            }

            ::ams::svc::OutputDebugString("[LDR:H] DONE LoadAutoLoadHeaders\n", 32);
            R_SUCCEED();
        }

        Result CheckAutoLoad(const AutoLoadModuleContext &ctx, u32 acid_flags) {
            /* We must always have a main. */
            R_UNLESS_LOG(ctx.ali.has_main, ldr::ResultInvalidNso(), "[ldr] Missing main!\n");

            /* Validate flags and extents for all present NSOs. */
            for (int i = 0; i < ctx.nso_count; ++i) {
                const auto &hdr = ctx.headers[i];

                /* All NSOs must not be --X. */
                /* This is "probably" not checked on Ounce? */
                R_UNLESS_LOG((hdr.flags & NsoHeader::Flag_PreventCodeReads) == 0, ldr::ResultInvalidNso(), "[ldr] NSO[%d] --x not allowed!\n", i);

                /* Zstd compression only allowed on main, and only when both rtld+sdk are present. */
                if (i != ctx.main_nso_idx || ctx.rtld_idx < 0 || ctx.sdk_nso_idx < 0) {
                    R_UNLESS_LOG((hdr.flags & NsoHeader::Flag_UseZbicCompression) == 0, ldr::ResultInvalidNso(), "[ldr] NSO[%d] zbic not allowed!\n", i);
                }

                /* NSOs must have page-aligned segments. */
                R_UNLESS(util::IsAligned(hdr.text_dst_offset, os::MemoryPageSize), ldr::ResultInvalidNso());
                R_UNLESS(util::IsAligned(hdr.ro_dst_offset,   os::MemoryPageSize), ldr::ResultInvalidNso());
                R_UNLESS(util::IsAligned(hdr.rw_dst_offset,   os::MemoryPageSize), ldr::ResultInvalidNso());

                /* NSOs must have zero text offset. */
                R_UNLESS(hdr.text_dst_offset == 0, ldr::ResultInvalidNso());

                /* NSO .text must precede .rodata. */
                const size_t text_end = static_cast<size_t>(hdr.text_dst_offset) + static_cast<size_t>(hdr.text_size);
                R_UNLESS(text_end <= static_cast<size_t>(hdr.ro_dst_offset), ldr::ResultInvalidNso());

                /* NSO .rodata must precede .rwdata. */
                const size_t ro_end = static_cast<size_t>(hdr.ro_dst_offset) + static_cast<size_t>(hdr.ro_size);
                R_UNLESS(ro_end <= static_cast<size_t>(hdr.rw_dst_offset), ldr::ResultInvalidNso());
            }

            const bool has_browser_dll = (acid_flags & Acid::AcidFlag_LoadBrowserCoreDll) != 0;
            if (ctx.ali.has_rtld || ctx.ali.has_sdk) {
                /* If we have sdk we must have rtld. */
                R_UNLESS_LOG(ctx.ali.has_rtld, ldr::ResultInvalidNso(), "[ldr] Missing rtld!\n");

                /* If we have rtld, we must not have browser core dll. */
                R_UNLESS_LOG(!has_browser_dll, ldr::ResultInvalidNso(), "[ldr] BrowserCoreDll must not be present!\n");
            } else {
                /* We must not have both subsdk and browser dll. */
                R_UNLESS_LOG(!(ctx.ali.has_subsdk && has_browser_dll), ldr::ResultInvalidNso(), "[ldr] Can't have both subsdk and BrowserCoreDll!\n");
            }

            R_SUCCEED();
        }

        constexpr const ncm::ProgramId UnqualifiedApprovalProgramIds[] = {
            { 0x010003F003A34000 }, /* Pokemon: Let's Go, Pikachu! */
            { 0x0100152000022000 }, /* Mario Kart 8 Deluxe */
            { 0x0100165003504000 }, /* Nintendo Labo Toy-Con 04: VR Kit */
            { 0x0100187003A36000 }, /* Pokemon: Let's Go, Eevee! */
            { 0x01002E5008C56000 }, /* Pokemon Sword [Live Tournament] */
            { 0x01002FF008C24000 }, /* Ring Fit Adventure */
            { 0x010049900F546001 }, /* Super Mario 3D All-Stars: Super Mario 64 */
            { 0x010057D00ECE4000 }, /* Nintendo Switch Online (Nintendo 64) [for Japan] */
            { 0x01006F8002326000 }, /* Animal Crossing: New Horizons */
            { 0x01006FB00F50E000 }, /* 宝可梦 走吧！伊布 [Pokemon: Let's Go, Eevee! for China] */
            { 0x010070300F50C000 }, /* 宝可梦 走吧！皮卡丘 [Pokemon: Let's Go, Pikachu! for China] */
            { 0x010075100E8EC000 }, /* 马力欧卡丁车8 豪华版 [Mario Kart 8 Deluxe for China] */
            { 0x01008DB008C2C000 }, /* Pokemon Shield */
            { 0x01009AD008C4C000 }, /* Pokemon: Let's Go, Pikachu! [Kiosk] */
            { 0x0100A66003384000 }, /* Hulu */
            { 0x0100ABF008968000 }, /* Pokemon Sword */
            { 0x0100C9A00ECE6000 }, /* Nintendo Switch Online (Nintendo 64) [for America] */
            { 0x0100ED100BA3A000 }, /* Mario Kart Live: Home Circuit */
            { 0x0100F38011CFE000 }, /* Animal Crossing: New Horizons Island Transfer Tool */
            { 0x0100F6B011028000 }, /* 健身环大冒险 [Ring Fit Adventure for China] */
        };

        /* Check that the unqualified approval programs are sorted. */
        static_assert([]() -> bool {
            for (size_t i = 0; i < util::size(UnqualifiedApprovalProgramIds) - 1; ++i) {
                if (UnqualifiedApprovalProgramIds[i].value >= UnqualifiedApprovalProgramIds[i + 1].value) {
                    return false;
                }
            }

            return true;
        }());

        [[maybe_unused]] bool IsUnqualifiedApprovalProgramId(ncm::ProgramId program_id) {
            /* Check if the program id is one with unqualified approval. */
            return std::binary_search(std::begin(UnqualifiedApprovalProgramIds), std::end(UnqualifiedApprovalProgramIds), program_id);
        }

        [[maybe_unused]] bool IsUnqualifiedApproval(const Meta *meta) {
            /* If the meta has unqualified approval flag, it's unqualified approval. */
            if (meta->acid->flags & ldr::Acid::AcidFlag_UnqualifiedApproval) {
                return true;
            }

            /* If the unqualified approval flag is not set, the program must be an application. */
            if (!IsApplication(meta)) {
                return false;
            }

            /* The program id must be a force unqualified approval program id. */
            return IsUnqualifiedApprovalProgramId(meta->acid->program_id_min) && meta->acid->program_id_min == meta->acid->program_id_max;
        }

        Result ValidateMeta(const Meta *meta, const ncm::ProgramLocation &loc, const fs::CodeVerificationData &code_verification_data) {
            /* Validate version. */
            R_TRY(ValidateProgramVersion(loc.program_id, meta->npdm->version));

            /* Validate program id. */
            R_UNLESS(meta->aci->program_id >= meta->acid->program_id_min, ldr::ResultInvalidProgramId());
            R_UNLESS(meta->aci->program_id <= meta->acid->program_id_max, ldr::ResultInvalidProgramId());

            #if !defined(ATMOSPHERE_BOARD_QUALCOMM_SM8250)
            /* Validate the kernel capabilities. */
            R_TRY(TestCapability(static_cast<const util::BitPack32 *>(meta->acid_kac), meta->acid->kac_size / sizeof(util::BitPack32), static_cast<const util::BitPack32 *>(meta->aci_kac), meta->aci->kac_size / sizeof(util::BitPack32)));
            #endif

            /* If we have data to validate, validate it. */
            #if !defined(ATMOSPHERE_BOARD_QUALCOMM_SM8250)
            if (meta->check_verification_data) {
                const u8 *sig         = code_verification_data.signature;
                const size_t sig_size = sizeof(code_verification_data.signature);
                const u8 *mod         = static_cast<u8 *>(meta->modulus);
                const size_t mod_size = crypto::Rsa2048PssSha256Verifier::ModulusSize;
                const u8 *exp         = fssystem::GetAcidSignatureKeyPublicExponent();
                const size_t exp_size = fssystem::AcidSignatureKeyPublicExponentSize;
                const u8 *hsh         = code_verification_data.target_hash;
                const size_t hsh_size = sizeof(code_verification_data.target_hash);
                const bool is_signature_valid = crypto::VerifyRsa2048PssSha256WithHash(sig, sig_size, mod, mod_size, exp, exp_size, hsh, hsh_size);

                /* If the signature check fails, we need to check if this is allowable. */
                if (!is_signature_valid) {
                    AMS_LOG("[ldr] invalid signature!\n");

                    /* We have to enforce signature checks on prod and when we have a signature to check on dev. */
                    R_UNLESS(IsDevelopmentForAcidProductionCheck(), ldr::ResultInvalidNcaSignature());
                    R_UNLESS(!code_verification_data.has_data,      ldr::ResultInvalidNcaSignature());

                    /* There was no signature to check on dev. Check if this is acceptable. */
                    R_UNLESS(IsUnqualifiedApproval(meta), ldr::ResultInvalidNcaSignature());
                }
            }
            #else
            AMS_UNUSED(code_verification_data);
            #endif

            /* All good. */
            R_SUCCEED();
        }

        Result GetCreateProcessFlags(u32 *out, const Meta *meta, const u32 ldr_flags) {
            const u8 meta_flags = meta->npdm->flags;

            u32 flags = 0;

            /* Set Is64Bit. */
            if (meta_flags & Npdm::MetaFlag_Is64Bit) {
                flags |= svc::CreateProcessFlag_Is64Bit;
            }

            /* Set AddressSpaceType. */
            switch (GetAddressSpaceType(meta)) {
                case Npdm::AddressSpaceType_32Bit:
                    flags |= svc::CreateProcessFlag_AddressSpace32Bit;
                    break;
                case Npdm::AddressSpaceType_64BitDeprecated:
                    flags |= svc::CreateProcessFlag_AddressSpace64BitDeprecated;
                    break;
                case Npdm::AddressSpaceType_32BitWithoutAlias:
                    flags |= svc::CreateProcessFlag_AddressSpace32BitWithoutAlias;
                    break;
                case Npdm::AddressSpaceType_64Bit:
                    flags |= svc::CreateProcessFlag_AddressSpace64Bit;
                    break;
                default:
                    R_THROW(ldr::ResultInvalidMeta());
            }

            /* Set Enable Debug. */
            if (ldr_flags & CreateProcessFlag_EnableDebug) {
                flags |= svc::CreateProcessFlag_EnableDebug;
            }

            /* Set Enable ASLR. */
            if (!(ldr_flags & CreateProcessFlag_DisableAslr)) {
                flags |= svc::CreateProcessFlag_EnableAslr;
            }

            /* Set Is Application. */
            if (IsApplication(meta)) {
                flags |= svc::CreateProcessFlag_IsApplication;

                /* 7.0.0+: Set OptimizeMemoryAllocation if relevant. */
                if (hos::GetVersion() >= hos::Version_7_0_0) {
                    if (meta_flags & Npdm::MetaFlag_OptimizeMemoryAllocation) {
                        flags |= svc::CreateProcessFlag_OptimizeMemoryAllocation;
                    }
                }
            }

            /* 5.0.0+ Set Pool Partition. */
            if (hos::GetVersion() >= hos::Version_5_0_0) {
                /* TODO: Nintendo no longer accepts Applet when pool partition == application. Would this break hbl/anything else in the hb ecosystem? */
                /* TODO: Nintendo uses a helper bool MakeSvcPoolPartitionFlag(u32 *out, Acid::PoolPartition partition); */
                switch (GetPoolPartition(meta)) {
                    case Acid::PoolPartition_Application:
                        if (IsApplet(meta)) {
                            flags |= svc::CreateProcessFlag_PoolPartitionApplet;
                        } else {
                            flags |= svc::CreateProcessFlag_PoolPartitionApplication;
                        }
                        break;
                    case Acid::PoolPartition_Applet:
                        flags |= svc::CreateProcessFlag_PoolPartitionApplet;
                        break;
                    case Acid::PoolPartition_System:
                        flags |= svc::CreateProcessFlag_PoolPartitionSystem;
                        break;
                    case Acid::PoolPartition_SystemNonSecure:
                        flags |= svc::CreateProcessFlag_PoolPartitionSystemNonSecure;
                        break;
                    default:
                        R_THROW(ldr::ResultInvalidMeta());
                }
            } else if (hos::GetVersion() >= hos::Version_4_0_0) {
                /* On 4.0.0+, the corresponding bit was simply "UseSecureMemory". */
                if (meta->acid->flags & Acid::AcidFlag_DeprecatedUseSecureMemory) {
                    flags |= svc::CreateProcessFlag_DeprecatedUseSecureMemory;
                }
            }

            /* 11.0.0+/meso Set Disable DAS merge. */
            if (meta_flags & Npdm::MetaFlag_DisableDeviceAddressSpaceMerge) {
                flags |= svc::CreateProcessFlag_DisableDeviceAddressSpaceMerge;
            }

            /* 18.0.0+/meso Set Alias region extra size. */
            if (meta_flags & Npdm::MetaFlag_EnableAliasRegionExtraSize) {
                flags |= svc::CreateProcessFlag_EnableAliasRegionExtraSize;
            }

            *out = flags;
            R_SUCCEED();
        }

        Result GetCreateProcessParameter(svc::CreateProcessParameter *out, const Meta *meta, u32 flags, os::NativeHandle resource_limit) {
            /* Clear output. */
            std::memset(out, 0, sizeof(*out));

            /* Set name, version, program id, resource limit handle. */
            std::memcpy(out->name, meta->npdm->program_name, sizeof(out->name) - 1);
            out->version    = meta->npdm->version;
            out->program_id = meta->aci->program_id.value;
            out->reslimit   = resource_limit;

            /* Set flags. */
            R_TRY(GetCreateProcessFlags(std::addressof(out->flags), meta, flags));

            /* 3.0.0+ System Resource Size. */
            if (hos::GetVersion() >= hos::Version_3_0_0) {
                /* Validate size is aligned. */
                R_UNLESS(util::IsAligned(meta->npdm->system_resource_size, os::MemoryBlockUnitSize), ldr::ResultInvalidSize());

                /* Validate system resource usage. */
                if (meta->npdm->system_resource_size) {
                    /* Process must be 64-bit. */
                    R_UNLESS((out->flags & svc::CreateProcessFlag_AddressSpace64Bit), ldr::ResultInvalidMeta());

                    /* Process must be application or applet. */
                    R_UNLESS(IsApplication(meta) || IsApplet(meta), ldr::ResultInvalidMeta());

                    /* Size must be less than or equal to max. */
                    R_UNLESS(meta->npdm->system_resource_size <= SystemResourceSizeMax, ldr::ResultInvalidMeta());
                }
                out->system_resource_num_pages = meta->npdm->system_resource_size >> 12;
            }

            R_SUCCEED();
        }

        u64 GenerateSecureRandom(u64 max) {
            /* Generate a cryptographically random number. */
            u64 rand;
            crypto::GenerateCryptographicallyRandomBytes(std::addressof(rand), sizeof(rand));

            /* Coerce into range. */
            return rand % (max + 1);
        }

        Result DecideAddressSpaceLayout(ProcessInfo *out, svc::CreateProcessParameter *out_param, const AutoLoadModuleContext &ctx, const ArgumentStore::Entry *argument) {
            /* Clear output. */
            out->args_address = 0;
            out->args_size = 0;
            std::memset(out->nso_address, 0, sizeof(out->nso_address));
            std::memset(out->nso_size, 0, sizeof(out->nso_size));

            size_t total_size = 0;
            bool argument_allocated = false;

            /* Calculate base offsets. */
            for (int i = 0; i < ctx.nso_count; i++) {
                out->nso_address[i] = total_size;
                const size_t text_end = static_cast<size_t>(ctx.headers[i].text_dst_offset) + static_cast<size_t>(ctx.headers[i].text_size);
                const size_t ro_end   = static_cast<size_t>(ctx.headers[i].ro_dst_offset)   + static_cast<size_t>(ctx.headers[i].ro_size);
                const size_t rw_end   = static_cast<size_t>(ctx.headers[i].rw_dst_offset)   + static_cast<size_t>(ctx.headers[i].rw_size);
                out->nso_size[i] = text_end;
                out->nso_size[i] = std::max(out->nso_size[i], ro_end);
                out->nso_size[i] = std::max(out->nso_size[i], rw_end);
                out->nso_size[i] += static_cast<size_t>(ctx.headers[i].bss_size);

                const size_t aligned_up_size = util::AlignUp(out->nso_size[i], os::MemoryPageSize) & (AutoLoadModuleSizeMax - 1);
                R_UNLESS(out->nso_size[i] <= aligned_up_size, ldr::ResultInvalidNso());
                R_UNLESS(aligned_up_size > 0,                 ldr::ResultInvalidNso());

                out->nso_size[i] = aligned_up_size;

                R_UNLESS(util::CanAddWithoutOverflow(total_size, out->nso_size[i]), ldr::ResultInvalidNso());
                total_size += out->nso_size[i];

                if (!argument_allocated && argument != nullptr) {
                    out->args_address = total_size;
                    out->args_size    = util::AlignUp(2 * sizeof(u32) + argument->argument_size * 2 + ArgumentStore::ArgumentBufferSize, os::MemoryPageSize);

                    R_UNLESS(util::CanAddWithoutOverflow(total_size, out->args_size), ldr::ResultInvalidNso());
                    total_size += out->args_size;

                    argument_allocated = true;
                }
            }

            /* Calculate ASLR. */
            uintptr_t aslr_start = 0;
            size_t aslr_size     = 0;
            if (hos::GetVersion() >= hos::Version_2_0_0) {
                switch (out_param->flags & svc::CreateProcessFlag_AddressSpaceMask) {
                    case svc::CreateProcessFlag_AddressSpace32Bit:
                    case svc::CreateProcessFlag_AddressSpace32BitWithoutAlias:
                        aslr_start = svc::AddressSmallMap32Start;
                        aslr_size  = svc::AddressSmallMap32Size;
                        break;
                    case svc::CreateProcessFlag_AddressSpace64BitDeprecated:
                        aslr_start = svc::AddressSmallMap36Start;
                        aslr_size  = svc::AddressSmallMap36Size;
                        break;
                    case svc::CreateProcessFlag_AddressSpace64Bit:
                        aslr_start = svc::AddressMap39Start;
                        aslr_size  = svc::AddressMap39Size;
                        break;
                    AMS_UNREACHABLE_DEFAULT_CASE();
                }
            } else {
                /* On 1.0.0, only 2 address space types existed. */
                if (out_param->flags & svc::CreateProcessFlag_AddressSpace64BitDeprecated) {
                    aslr_start = svc::AddressSmallMap36Start;
                    aslr_size  = svc::AddressSmallMap36Size;
                } else {
                    aslr_start = svc::AddressSmallMap32Start;
                    aslr_size  = svc::AddressSmallMap32Size;
                }
            }
            R_UNLESS(total_size <= aslr_size, svc::ResultOutOfMemory());

            /* Set Create Process output. */
            uintptr_t aslr_slide = 0;
            size_t free_size     = (aslr_size - total_size);
            if (out_param->flags & svc::CreateProcessFlag_EnableAslr) {
                aslr_slide = GenerateSecureRandom(free_size / os::MemoryBlockUnitSize) * os::MemoryBlockUnitSize;
            }

            /* Set out. */
            aslr_start += aslr_slide;
            for (int i = 0; i < ctx.nso_count; i++) {
                R_UNLESS(util::CanAddWithoutOverflow(out->nso_address[i], aslr_start), ldr::ResultInvalidNso());
                out->nso_address[i] += aslr_start;
            }
            if (out->args_address) {
                R_UNLESS(util::CanAddWithoutOverflow(out->args_address, aslr_start), ldr::ResultInvalidNso());
                out->args_address += aslr_start;
            }

            out_param->code_address   = aslr_start;
            out_param->code_num_pages = total_size >> 12;
            out->total_size = total_size;

            R_SUCCEED();
        }

        Result LoadAutoLoadModuleSegment(fs::FileHandle file, size_t file_offset, size_t compressed_size, size_t segment_size, bool is_compressed, bool is_zbic, uintptr_t map_base, uintptr_t map_end, const char *seg_name) {
            /* Select read size based on compression. */
            size_t file_size = is_compressed ? compressed_size : segment_size;

            char msg[128];
            util::SNPrintf(msg, sizeof(msg), "[LDR:S] %s off=0x%zx fsz=0x%zx segsz=0x%zx comp=%d\n", seg_name, file_offset, file_size, segment_size, is_compressed);
            ::ams::svc::OutputDebugString(msg, std::strlen(msg));

            /* Validate size and mapping. */
            R_UNLESS(map_base != 0,                                   ldr::ResultInvalidNso());
            R_UNLESS(file_size <= segment_size,                       ldr::ResultInvalidNso());
            R_UNLESS(file_size    <= std::numeric_limits<s32>::max(), ldr::ResultInvalidNso());
            R_UNLESS(segment_size <= std::numeric_limits<s32>::max(), ldr::ResultInvalidNso());

            /* Load data from file. */
            uintptr_t load_address = is_compressed ? map_end - compressed_size : map_base;
            util::SNPrintf(msg, sizeof(msg), "[LDR:S] %s load_addr=%p\n", seg_name, reinterpret_cast<void *>(load_address));
            ::ams::svc::OutputDebugString(msg, std::strlen(msg));

            /* Test write to target memory to verify accessibility */
            volatile u8 *test_w = reinterpret_cast<volatile u8 *>(load_address);
            *test_w = 0;
            util::SNPrintf(msg, sizeof(msg), "[LDR:S] %s test write OK\n", seg_name);
            ::ams::svc::OutputDebugString(msg, std::strlen(msg));

            /* Read in chunks of 64KB into page-aligned BSS buffer, then memcpy to target */
            size_t total_read = 0;
            int chunk_idx = 0;
            while (total_read < file_size) {
                const size_t cur_chunk = std::min(file_size - total_read, static_cast<size_t>(0x10000));
                size_t chunk_read = 0;

                if (chunk_idx <= 4 || (chunk_idx % 16) == 0 || (total_read + cur_chunk >= file_size)) {
                    util::SNPrintf(msg, sizeof(msg), "[LDR:S] C[%d] Read off=0x%zx cur=0x%zx\n", chunk_idx, file_offset + total_read, cur_chunk);
                    ::ams::svc::OutputDebugString(msg, std::strlen(msg));
                }

                auto rf_res = fs::ReadFile(std::addressof(chunk_read), file, file_offset + total_read, g_ipc_read_buffer, cur_chunk);
                if (R_FAILED(rf_res)) {
                    util::SNPrintf(msg, sizeof(msg), "[LDR_ERR] %s ReadChunk[%d] at 0x%zx failed rc=0x%x\n", seg_name, chunk_idx, file_offset + total_read, rf_res.GetValue());
                    ::ams::svc::OutputDebugString(msg, std::strlen(msg));
                    R_THROW(rf_res);
                }
                if (chunk_read != cur_chunk) {
                    util::SNPrintf(msg, sizeof(msg), "[LDR_ERR] %s short read: exp=%zu got=%zu\n", seg_name, cur_chunk, chunk_read);
                    ::ams::svc::OutputDebugString(msg, std::strlen(msg));
                    return ldr::ResultInvalidNso();
                }

                if (chunk_idx <= 4 || (chunk_idx % 32) == 0 || (total_read + cur_chunk >= file_size)) {
                    util::SNPrintf(msg, sizeof(msg), "[LDR:S] C[%d] Copying to %p...\n", chunk_idx, reinterpret_cast<void *>(load_address + total_read));
                    ::ams::svc::OutputDebugString(msg, std::strlen(msg));
                }

                std::memcpy(reinterpret_cast<void *>(load_address + total_read), g_ipc_read_buffer, chunk_read);

                if (chunk_idx <= 4 || (chunk_idx % 32) == 0 || (total_read + cur_chunk >= file_size)) {
                    util::SNPrintf(msg, sizeof(msg), "[LDR:S] C[%d] OK\n", chunk_idx);
                    ::ams::svc::OutputDebugString(msg, std::strlen(msg));
                }

                total_read += chunk_read;
                chunk_idx++;
            }

            util::SNPrintf(msg, sizeof(msg), "[LDR:S] %s Read %zu bytes OK (%d chunks)\n", seg_name, total_read, chunk_idx);
            ::ams::svc::OutputDebugString(msg, std::strlen(msg));

            /* Uncompress if necessary. */
            if (!is_compressed) {
                R_SUCCEED();
            }

            auto compressed_data_buf = reinterpret_cast<const void *>(load_address);

            util::SNPrintf(msg, sizeof(msg), "[LDR:S] %s Decompressing %s...\n", seg_name, is_zbic ? "Zstd" : "LZ4");
            ::ams::svc::OutputDebugString(msg, std::strlen(msg));

            if (is_zbic) {
                bool decompressed = util::DecompressZstdWithBic(reinterpret_cast<void *>(g_zstd_dctx_workspace), sizeof(g_zstd_dctx_workspace), reinterpret_cast<void *>(map_base), static_cast<size_t>(map_end - map_base), segment_size, compressed_data_buf, file_size);
                if (!decompressed) {
                    util::SNPrintf(msg, sizeof(msg), "[LDR_ERR] %s Zstd decompression failed!\n", seg_name);
                    ::ams::svc::OutputDebugString(msg, std::strlen(msg));
                    return ldr::ResultInvalidNso();
                }
            } else {
                int decomp_sz = util::DecompressLZ4(reinterpret_cast<void *>(map_base), segment_size, compressed_data_buf, file_size);
                if (decomp_sz != static_cast<int>(segment_size)) {
                    util::SNPrintf(msg, sizeof(msg), "[LDR_ERR] %s LZ4 decomp failed: exp=%zu got=%d\n", seg_name, segment_size, decomp_sz);
                    ::ams::svc::OutputDebugString(msg, std::strlen(msg));
                    return ldr::ResultInvalidNso();
                }
            }

            util::SNPrintf(msg, sizeof(msg), "[LDR:S] %s Decompress OK!\n", seg_name);
            ::ams::svc::OutputDebugString(msg, std::strlen(msg));

            R_SUCCEED();
        }

        Result CheckSegmentHash(const NsoHeader *nso_header, uintptr_t map_address, NsoHeader::Segment segment) {
            if ((nso_header->flags & (NsoHeader::Flag_CheckHashText << segment)) == 0) {
                R_SUCCEED();
            }

            u8 hash[crypto::Sha256Generator::HashSize];
            crypto::GenerateSha256(hash, sizeof(hash),
                reinterpret_cast<void *>(map_address + nso_header->segments[segment].dst_offset),
                nso_header->segments[segment].size);
            R_UNLESS_LOG(std::memcmp(hash, nso_header->segment_hashes[segment], sizeof(hash)) == 0, ldr::ResultInvalidNso(), "[ldr] Invalid segment hash!\n");
            R_SUCCEED();
        }

        Result LoadAutoLoadModule(os::NativeHandle process_handle, fs::FileHandle file, const NsoHeader *nso_header, uintptr_t nso_address, size_t nso_size, size_t map_size) {
            const bool is_zbic = (nso_header->flags & NsoHeader::Flag_UseZbicCompression) != 0;

            /* Map and read data from file. */
            {
                /* Map the process memory. */
                void *mapped_memory = nullptr;
                ::ams::svc::OutputDebugString("[LDR] MapProcMem calling...\n", 28);
                const auto map_res = os::MapProcessMemory(std::addressof(mapped_memory), process_handle, nso_address, map_size, GenerateSecureRandom);
                char m_msg[128];
                util::SNPrintf(m_msg, sizeof(m_msg), "[LDR] MapProcMem res=0x%x ptr=%p sz=0x%zx\n", map_res.GetValue(), mapped_memory, map_size);
                ::ams::svc::OutputDebugString(m_msg, std::strlen(m_msg));
                R_TRY(map_res);
                ON_SCOPE_EXIT { os::UnmapProcessMemory(mapped_memory, process_handle, nso_address, map_size); };

                const uintptr_t map_address = reinterpret_cast<uintptr_t>(mapped_memory);
                const uintptr_t map_end     = map_address + map_size;

                /* Load NSO segments. */
                auto seg_res = LoadAutoLoadModuleSegment(file, nso_header->segments[NsoHeader::Segment_Text].file_offset, nso_header->text_compressed_size, nso_header->text_size,
                                                      (nso_header->flags & NsoHeader::Flag_CompressedText) != 0, is_zbic, map_address + nso_header->text_dst_offset, map_end, "Text");
                if (R_FAILED(seg_res)) {
                    char err_m[128];
                    util::SNPrintf(err_m, sizeof(err_m), "[LDR_ERR] Text seg failed rc=0x%x\n", seg_res.GetValue());
                    ::ams::svc::OutputDebugString(err_m, std::strlen(err_m));
                    R_THROW(seg_res);
                }
                seg_res = LoadAutoLoadModuleSegment(file, nso_header->segments[NsoHeader::Segment_Ro].file_offset, nso_header->ro_compressed_size, nso_header->ro_size,
                                                      (nso_header->flags & NsoHeader::Flag_CompressedRo) != 0, is_zbic, map_address + nso_header->ro_dst_offset, map_end, "Ro");
                if (R_FAILED(seg_res)) {
                    char err_m[128];
                    util::SNPrintf(err_m, sizeof(err_m), "[LDR_ERR] Ro seg failed rc=0x%x\n", seg_res.GetValue());
                    ::ams::svc::OutputDebugString(err_m, std::strlen(err_m));
                    R_THROW(seg_res);
                }
                seg_res = LoadAutoLoadModuleSegment(file, nso_header->segments[NsoHeader::Segment_Rw].file_offset, nso_header->rw_compressed_size, nso_header->rw_size,
                                                      (nso_header->flags & NsoHeader::Flag_CompressedRw) != 0, is_zbic, map_address + nso_header->rw_dst_offset, map_end, "Rw");
                if (R_FAILED(seg_res)) {
                    char err_m[128];
                    util::SNPrintf(err_m, sizeof(err_m), "[LDR_ERR] Rw seg failed rc=0x%x\n", seg_res.GetValue());
                    ::ams::svc::OutputDebugString(err_m, std::strlen(err_m));
                    R_THROW(seg_res);
                }

                /* Clear unused space to zero. */
                const size_t text_end = static_cast<size_t>(nso_header->text_dst_offset) + static_cast<size_t>(nso_header->text_size);
                const size_t ro_end   = static_cast<size_t>(nso_header->ro_dst_offset)   + static_cast<size_t>(nso_header->ro_size);
                const size_t rw_end   = static_cast<size_t>(nso_header->rw_dst_offset)   + static_cast<size_t>(nso_header->rw_size);
                std::memset(reinterpret_cast<void *>(map_address + text_end), 0, nso_header->ro_dst_offset - text_end);
                std::memset(reinterpret_cast<void *>(map_address + ro_end),   0, nso_header->rw_dst_offset - ro_end);
                std::memset(reinterpret_cast<void *>(map_address + rw_end),   0, nso_size - rw_end);

                /* Check segment hashes. */
                ::ams::svc::OutputDebugString("[LDR:H] Check Text hash...\n", 27);
                auto hash_res = CheckSegmentHash(nso_header, map_address, NsoHeader::Segment_Text);
                if (R_FAILED(hash_res)) {
                    char err_m[128];
                    util::SNPrintf(err_m, sizeof(err_m), "[LDR_ERR] Text hash failed rc=0x%x\n", hash_res.GetValue());
                    ::ams::svc::OutputDebugString(err_m, std::strlen(err_m));
                    R_THROW(hash_res);
                }
                ::ams::svc::OutputDebugString("[LDR:H] Check Ro hash...\n", 25);
                hash_res = CheckSegmentHash(nso_header, map_address, NsoHeader::Segment_Ro);
                if (R_FAILED(hash_res)) {
                    char err_m[128];
                    util::SNPrintf(err_m, sizeof(err_m), "[LDR_ERR] Ro hash failed rc=0x%x\n", hash_res.GetValue());
                    ::ams::svc::OutputDebugString(err_m, std::strlen(err_m));
                    R_THROW(hash_res);
                }
                ::ams::svc::OutputDebugString("[LDR:H] Check Rw hash...\n", 25);
                hash_res = CheckSegmentHash(nso_header, map_address, NsoHeader::Segment_Rw);
                if (R_FAILED(hash_res)) {
                    char err_m[128];
                    util::SNPrintf(err_m, sizeof(err_m), "[LDR_ERR] Rw hash failed rc=0x%x\n", hash_res.GetValue());
                    ::ams::svc::OutputDebugString(err_m, std::strlen(err_m));
                    R_THROW(hash_res);
                }
                ::ams::svc::OutputDebugString("[LDR:H] Hashes OK!\n", 19);

                /* Apply embedded patches. */
                ApplyEmbeddedPatchesToModule(nso_header->module_id, map_address, nso_size);

                /* Apply IPS patches. */
                LocateAndApplyIpsPatchesToModule(nso_header->module_id, map_address, nso_size);
                ::ams::svc::OutputDebugString("[LDR:P] Patches applied, unmapping...\n", 38);
            }

            /* Set permissions. */
            char perm_log[160];
            const size_t text_size = util::AlignUp(nso_header->text_size, os::MemoryPageSize);
            const size_t ro_size   = util::AlignUp(nso_header->ro_size, os::MemoryPageSize);
            const size_t rw_size   = util::AlignUp(nso_header->rw_size + nso_header->bss_size, os::MemoryPageSize);
            util::SNPrintf(perm_log, sizeof(perm_log), "[LDR:P] T:0x%lx(0x%zx) RO:0x%lx(0x%zx) RW:0x%lx(0x%zx)\n",
                static_cast<unsigned long>(nso_address + nso_header->text_dst_offset), text_size,
                static_cast<unsigned long>(nso_address + nso_header->ro_dst_offset), ro_size,
                static_cast<unsigned long>(nso_address + nso_header->rw_dst_offset), rw_size);
            ::ams::svc::OutputDebugString(perm_log, std::strlen(perm_log));

            if (text_size) {
                const bool prevent_code_reads = (nso_header->flags & NsoHeader::Flag_PreventCodeReads);
                const auto t_perm = prevent_code_reads ? svc::MemoryPermission_Execute : svc::MemoryPermission_ReadExecute;
                auto perm_res = svc::SetProcessMemoryPermission(process_handle, nso_address + nso_header->text_dst_offset, text_size, t_perm);
                util::SNPrintf(perm_log, sizeof(perm_log), "[LDR:P] SetText rc=0x%x\n", perm_res.GetValue());
                ::ams::svc::OutputDebugString(perm_log, std::strlen(perm_log));
                if (R_FAILED(perm_res)) {
                    R_THROW(perm_res);
                }
            }
            if (ro_size) {
                auto perm_res = svc::SetProcessMemoryPermission(process_handle, nso_address + nso_header->ro_dst_offset, ro_size, svc::MemoryPermission_Read);
                util::SNPrintf(perm_log, sizeof(perm_log), "[LDR:P] SetRo rc=0x%x\n", perm_res.GetValue());
                ::ams::svc::OutputDebugString(perm_log, std::strlen(perm_log));
                if (R_FAILED(perm_res)) {
                    R_THROW(perm_res);
                }
            }
            if (rw_size) {
                auto perm_res = svc::SetProcessMemoryPermission(process_handle, nso_address + nso_header->rw_dst_offset, rw_size, svc::MemoryPermission_ReadWrite);
                util::SNPrintf(perm_log, sizeof(perm_log), "[LDR:P] SetRw rc=0x%x\n", perm_res.GetValue());
                ::ams::svc::OutputDebugString(perm_log, std::strlen(perm_log));
                if (R_FAILED(perm_res)) {
                    R_THROW(perm_res);
                }
            }
            ::ams::svc::OutputDebugString("[LDR:P] SetPerm OK!\n", 20);

            R_SUCCEED();
        }

        Result LoadAutoLoadModules(const ProcessInfo *process_info, AutoLoadModuleContext &ctx, const ArgumentStore::Entry *argument) {
            /* Load each NSO. */
            const uintptr_t total_end = process_info->code_address + process_info->total_size;

            for (int i = 0; i < ctx.nso_count; i++) {
                const NsoIndex nso_idx = static_cast<NsoIndex>(ctx.ali.nso_indices[i]);
                const bool is_zbic    = (ctx.headers[i].flags & NsoHeader::Flag_UseZbicCompression) != 0;
                const size_t map_size = is_zbic ? (total_end - process_info->nso_address[i]) : process_info->nso_size[i];

                char lm[128];
                util::SNPrintf(lm, sizeof(lm), "[LDR] Loading NSO[%d] '%s' sz=0x%zx\n", i, GetNsoPath(nso_idx), map_size);
                ::ams::svc::OutputDebugString(lm, std::strlen(lm));

                fs::FileHandle file = ctx.files[i];
                ctx.files[i].handle = nullptr;
                if (file.handle == nullptr) {
                    auto open_res = fs::OpenFile(std::addressof(file), GetNsoPath(nso_idx), fs::OpenMode_Read);
                    if (R_FAILED(open_res)) {
                        char em[128];
                        util::SNPrintf(em, sizeof(em), "[LDR_ERR] OpenFile('%s') failed rc=0x%x\n", GetNsoPath(nso_idx), open_res.GetValue());
                        ::ams::svc::OutputDebugString(em, std::strlen(em));
                        R_THROW(open_res);
                    }
                }
                ON_SCOPE_EXIT { fs::CloseFile(file); };

                auto mod_res = LoadAutoLoadModule(process_info->process_handle, file, ctx.headers + i,
                      process_info->nso_address[i], process_info->nso_size[i], map_size);
                if (R_FAILED(mod_res)) {
                    char em[128];
                    util::SNPrintf(em, sizeof(em), "[LDR_ERR] LoadModule[%d] failed rc=0x%x\n", i, mod_res.GetValue());
                    ::ams::svc::OutputDebugString(em, std::strlen(em));
                    R_THROW(mod_res);
                }

                util::SNPrintf(lm, sizeof(lm), "[LDR] Loaded NSO[%d] OK!\n", i);
                ::ams::svc::OutputDebugString(lm, std::strlen(lm));
            }

            /* Load arguments, if present. */
            if (argument != nullptr) {
                /* Write argument data into memory. */
                {
                    void *map_address = nullptr;
                    R_TRY(os::MapProcessMemory(std::addressof(map_address), process_info->process_handle, process_info->args_address, process_info->args_size, GenerateSecureRandom));
                    ON_SCOPE_EXIT { os::UnmapProcessMemory(map_address, process_info->process_handle, process_info->args_address, process_info->args_size); };

                    ProgramArguments *args = static_cast<ProgramArguments *>(map_address);
                    std::memset(args, 0, sizeof(*args));
                    args->allocated_size = process_info->args_size;
                    args->arguments_size = argument->argument_size;
                    std::memcpy(args->arguments, argument->argument, argument->argument_size);
                }

                /* Set argument region permissions. */
                /* NOTE: Nintendo uses svc::SetProcessMemoryPermission directly here. */
                R_TRY(os::SetProcessMemoryPermission(process_info->process_handle, process_info->args_address, process_info->args_size, os::MemoryPermission_ReadWrite));
            }

            R_SUCCEED();
        }

        Result CreateProcessAndLoadAutoLoadModules(ProcessInfo *out, const Meta *meta, AutoLoadModuleContext &ctx, const ArgumentStore::Entry *argument, u32 flags, os::NativeHandle resource_limit) {
            /* Get CreateProcessParameter. */
            ::ams::svc::OutputDebugString("[LDR:7a] GetCreateProcessParam...\n", 35);
            svc::CreateProcessParameter param;
            auto g_res = GetCreateProcessParameter(std::addressof(param), meta, flags, resource_limit);
            if (R_FAILED(g_res)) {
                char em[128];
                util::SNPrintf(em, sizeof(em), "[LDR_ERR] GetCreateProcessParam failed rc=0x%x\n", g_res.GetValue());
                ::ams::svc::OutputDebugString(em, std::strlen(em));
                R_THROW(g_res);
            }

            /* Decide on an NSO layout. */
            ::ams::svc::OutputDebugString("[LDR:7b] DecideAddressSpaceLayout...\n", 38);
            auto d_res = DecideAddressSpaceLayout(out, std::addressof(param), ctx, argument);
            if (R_FAILED(d_res)) {
                char em[128];
                util::SNPrintf(em, sizeof(em), "[LDR_ERR] DecideAddressSpaceLayout failed rc=0x%x\n", d_res.GetValue());
                ::ams::svc::OutputDebugString(em, std::strlen(em));
                R_THROW(d_res);
            }

            char im[128];
            util::SNPrintf(im, sizeof(im), "[LDR] svcCreateProcess: '%s' pg=%d as=0x%lx\n", param.name, (int)param.code_num_pages, (unsigned long)param.code_address);
            ::ams::svc::OutputDebugString(im, std::strlen(im));

            /* Actually create process. */
            svc::Handle process_handle;
            auto cp_res = svc::CreateProcess(std::addressof(process_handle), std::addressof(param), static_cast<const u32 *>(meta->aci_kac), meta->aci->kac_size / sizeof(u32));
            if (R_FAILED(cp_res)) {
                char em[128];
                util::SNPrintf(em, sizeof(em), "[LDR_ERR] svcCreateProcess failed rc=0x%x\n", cp_res.GetValue());
                ::ams::svc::OutputDebugString(em, std::strlen(em));
                R_THROW(cp_res);
            }

            util::SNPrintf(im, sizeof(im), "[LDR] svcCreateProcess OK! h=0x%x\n", process_handle);
            ::ams::svc::OutputDebugString(im, std::strlen(im));

            /* Set the output handle, and ensure that if we fail after this point we clean it up. */
            out->process_handle = process_handle;
            out->code_address   = param.code_address;
            ON_RESULT_FAILURE { svc::CloseHandle(process_handle); };

            /* Load all auto load modules. */
            R_RETURN(LoadAutoLoadModules(out, ctx, argument));
        }

    }

    /* Process Creation API. */
    Result CreateProcess(os::NativeHandle *out, PinId pin_id, const ncm::ProgramLocation &loc, const cfg::OverrideStatus &override_status, const char *path, const ArgumentStore::Entry *argument, u32 flags, os::NativeHandle resource_limit, const ldr::ProgramAttributes &attrs) {
        char start_cp_m[128];
        util::SNPrintf(start_cp_m, sizeof(start_cp_m), "[LDR] CreateProcess(0x%016lx) ENTER\n", loc.program_id.value);
        ::ams::svc::OutputDebugString(start_cp_m, std::strlen(start_cp_m));

        /* Mount code. */
        AMS_UNUSED(path);
        ::ams::svc::OutputDebugString("[LDR:1] mount code...\n", 22);
        ScopedCodeMountForCode mount(loc, override_status, attrs);
        if (R_FAILED(mount.GetResult())) {
            char em[128];
            util::SNPrintf(em, sizeof(em), "[LDR_ERR] Mount code (0x%016lx) failed rc=0x%x\n", loc.program_id.value, mount.GetResult().GetValue());
            ::ams::svc::OutputDebugString(em, std::strlen(em));
            R_THROW(mount.GetResult());
        }
        ::ams::svc::OutputDebugString("[LDR:2] mount OK, load meta...\n", 32);

        /* Load meta, possibly from cache. */
        Meta meta;
        auto meta_res = LoadMetaFromCache(std::addressof(meta), loc, override_status, attrs.platform);
        if (R_FAILED(meta_res)) {
            char em[128];
            util::SNPrintf(em, sizeof(em), "[LDR_ERR] LoadMeta (0x%016lx) failed rc=0x%x\n", loc.program_id.value, meta_res.GetValue());
            ::ams::svc::OutputDebugString(em, std::strlen(em));
            R_THROW(meta_res);
        }
        ::ams::svc::OutputDebugString("[LDR:3] meta OK, validate meta...\n", 35);

        /* Validate meta. */
        auto val_res = ValidateMeta(std::addressof(meta), loc, mount.GetCodeVerificationData());
        if (R_FAILED(val_res)) {
            char em[128];
            util::SNPrintf(em, sizeof(em), "[LDR_ERR] ValidateMeta (0x%016lx) failed rc=0x%x\n", loc.program_id.value, val_res.GetValue());
            ::ams::svc::OutputDebugString(em, std::strlen(em));
            R_THROW(val_res);
        }
        ::ams::svc::OutputDebugString("[LDR:4] meta val OK, load headers...\n", 38);

        /* If we should, load/validate the browser core dll. */
        util::optional<ScopedCodeMountForBrowserCoreDll> bdll_mount;
        #if !defined(ATMOSPHERE_BOARD_QUALCOMM_SM8250)
        if ((meta.acid->flags & Acid::AcidFlag_LoadBrowserCoreDll)) {
            const ncm::ProgramLocation bdll_loc            = ncm::ProgramLocation::Make(ncm::SystemProgramId::BrowserCoreDll, ncm::StorageId::BuiltInSystem);
            const cfg::OverrideStatus bdll_override_status = override_status;
            const ldr::ProgramAttributes bdll_attrs        = attrs;
            bdll_mount.emplace(bdll_loc, bdll_override_status, bdll_attrs);
            if (R_SUCCEEDED(bdll_mount->GetResult())) {
                /* Load browser dll meta, possibly from cache. */
                Meta bdll_meta;
                if (R_SUCCEEDED(LoadMetaFromCacheForBrowserCoreDll(std::addressof(bdll_meta), bdll_loc, bdll_override_status, bdll_attrs.platform))) {
                    /* Validate browser dll meta. */
                    (void)ValidateMeta(std::addressof(bdll_meta), loc, mount.GetCodeVerificationData());
                }
            } else {
                char msg[128];
                util::SNPrintf(msg, sizeof(msg), "[LDR] BDLL absent, skipping for 0x%016lx\n", loc.program_id.value);
                (void)::ams::svc::OutputDebugString(msg, std::strlen(msg));
                bdll_mount.reset();
            }
        }
        #else
        if ((meta.acid->flags & Acid::AcidFlag_LoadBrowserCoreDll)) {
            char msg[128];
            util::SNPrintf(msg, sizeof(msg), "[LDR] SM8250: BDLL bypassed for 0x%016lx\n", loc.program_id.value);
            (void)::ams::svc::OutputDebugString(msg, std::strlen(msg));
        }
        #endif

        /* Load, validate NSO headers. */
        AutoLoadModuleContext ctx;
        ON_SCOPE_EXIT { CleanupAutoLoadContext(ctx); };
        const u32 effective_acid_flags = bdll_mount.has_value() ? meta.acid->flags : (meta.acid->flags & ~Acid::AcidFlag_LoadBrowserCoreDll);
        auto h_res = LoadAutoLoadHeaders(ctx, effective_acid_flags);
        if (R_FAILED(h_res)) {
            char em[128];
            util::SNPrintf(em, sizeof(em), "[LDR_ERR] LoadHeaders (0x%016lx) failed rc=0x%x\n", loc.program_id.value, h_res.GetValue());
            ::ams::svc::OutputDebugString(em, std::strlen(em));
            R_THROW(h_res);
        }
        char h_msg[96];
        util::SNPrintf(h_msg, sizeof(h_msg), "[LDR:5] headers OK, nso_count=%d\n", ctx.nso_count);
        ::ams::svc::OutputDebugString(h_msg, std::strlen(h_msg));

        auto c_res = CheckAutoLoad(ctx, effective_acid_flags);
        if (R_FAILED(c_res)) {
            char em[128];
            util::SNPrintf(em, sizeof(em), "[LDR_ERR] CheckAutoLoad (0x%016lx) failed rc=0x%x\n", loc.program_id.value, c_res.GetValue());
            ::ams::svc::OutputDebugString(em, std::strlen(em));
            R_THROW(c_res);
        }
        ::ams::svc::OutputDebugString("[LDR:6] CheckAutoLoad OK, CreateProcessAndLoad...\n", 50);

        /* Actually create the process and load NSOs into process memory. */
        ProcessInfo info;
        auto cp_res = CreateProcessAndLoadAutoLoadModules(std::addressof(info), std::addressof(meta), ctx, argument, flags, resource_limit);
        if (R_FAILED(cp_res)) {
            char em[128];
            util::SNPrintf(em, sizeof(em), "[LDR_ERR] CreateProcessAndLoad (0x%016lx) failed rc=0x%x\n", loc.program_id.value, cp_res.GetValue());
            ::ams::svc::OutputDebugString(em, std::strlen(em));
            R_THROW(cp_res);
        }

        /* Register NSOs with the RoManager. */
        {
            /* Nintendo doesn't validate this get, but we do. */
            os::ProcessId process_id = os::GetProcessId(info.process_handle);

            /* Register new process. */
            const auto as_type = GetAddressSpaceType(std::addressof(meta));
            RoManager::GetInstance().RegisterProcess(pin_id, process_id, meta.aci->program_id, as_type == Npdm::AddressSpaceType_64Bit || as_type == Npdm::AddressSpaceType_64BitDeprecated);

            /* Register all NSOs. */
            for (int i = 0; i < ctx.nso_count; i++) {
                RoManager::GetInstance().AddNso(pin_id, ctx.headers[i].module_id, info.nso_address[i], info.nso_size[i]);
            }
        }

        /* If we're overriding for HBL, perform HTML document redirection. */
        if (override_status.IsHbl()) {
            /* Don't validate result, failure is okay. */
            RedirectHtmlDocumentPathForHbl(loc);
        }

        /* Clear the external code for the program. */
        fssystem::DestroyExternalCode(loc.program_id);

        /* Note that we've created the program. */
        SetLaunchedBootProgram(loc.program_id);

        /* Move the process handle to output. */
        *out = info.process_handle;

        char cm[128];
        util::SNPrintf(cm, sizeof(cm), "[LDR] CreateProcess(0x%016lx) COMPLETE! h=0x%x\n", loc.program_id.value, info.process_handle);
        ::ams::svc::OutputDebugString(cm, std::strlen(cm));

        R_SUCCEED();
    }

    Result GetProgramInfo(ProgramInfo *out, cfg::OverrideStatus *out_status, const ncm::ProgramLocation &loc, const char *path, const ldr::ProgramAttributes &attrs) {
        Meta meta;

        /* Load Meta. */
        {
            AMS_UNUSED(path);

            ScopedCodeMountForCode mount(loc, attrs);
            R_TRY(mount.GetResult());
            R_TRY(LoadMeta(std::addressof(meta), loc, mount.GetOverrideStatus(), attrs.platform, false));
            if (out_status != nullptr) {
                *out_status = mount.GetOverrideStatus();
            }
        }

        return GetProgramInfoFromMeta(out, std::addressof(meta));
    }

    Result PinProgram(PinId *out_id, const ncm::ProgramLocation &loc, const cfg::OverrideStatus &override_status) {
        R_UNLESS(RoManager::GetInstance().Allocate(out_id, loc, override_status), ldr::ResultMaxProcess());
        R_SUCCEED();
    }

    Result UnpinProgram(PinId id) {
        R_UNLESS(RoManager::GetInstance().Free(id), ldr::ResultNotPinned());
        R_SUCCEED();
    }

    Result GetProcessModuleInfo(u32 *out_count, ldr::ModuleInfo *out, size_t max_out_count, os::ProcessId process_id) {
        R_UNLESS(RoManager::GetInstance().GetProcessModuleInfo(out_count, out, max_out_count, process_id), ldr::ResultNotPinned());
        R_SUCCEED();
    }

    Result GetProgramLocationAndOverrideStatusFromPinId(ncm::ProgramLocation *out, cfg::OverrideStatus *out_status, PinId pin_id) {
        R_UNLESS(RoManager::GetInstance().GetProgramLocationAndStatus(out, out_status, pin_id), ldr::ResultNotPinned());
        R_SUCCEED();
    }

}
