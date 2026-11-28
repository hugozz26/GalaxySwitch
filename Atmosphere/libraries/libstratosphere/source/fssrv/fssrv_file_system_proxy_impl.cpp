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
#include <stratosphere/fs/fs_memory_storage.hpp>
#include <stratosphere/fssrv/fssrv_interface_adapters.hpp>
#include "impl/fssrv_allocator_for_service_framework.hpp"
#include "impl/fssrv_program_info.hpp"

extern "C" const u8 g_embedded_settings_0818_romfs_data[];
extern "C" const u64 g_embedded_settings_0818_romfs_size;

extern "C" const u8 g_embedded_pfcfg_sm8250_romfs_data[];
extern "C" const u64 g_embedded_pfcfg_sm8250_romfs_size;

extern "C" const u8 g_embedded_timezone_080e_romfs_data[];
extern "C" const u64 g_embedded_timezone_080e_romfs_size;

extern "C" const u8 g_embedded_qlaunch_romfs_data[];
extern "C" const u64 g_embedded_qlaunch_romfs_size;

extern "C" const u8 g_embedded_sysdata_080a_romfs_data[];
extern "C" const u64 g_embedded_sysdata_080a_romfs_size;

extern "C" const u8 g_embedded_sysdata_080b_romfs_data[];
extern "C" const u64 g_embedded_sysdata_080b_romfs_size;

extern "C" const u8 g_embedded_sysdata_080c_romfs_data[];
extern "C" const u64 g_embedded_sysdata_080c_romfs_size;

extern "C" const u8 g_embedded_sysdata_081e_romfs_data[];
extern "C" const u64 g_embedded_sysdata_081e_romfs_size;



namespace ams::fssrv {

    namespace {

        constexpr size_t MaxSaveFiles = 32;
        constexpr size_t MaxSaveFileSize = 128 * 1024; // 128KB per file

        struct SaveFileEntry {
            bool in_use;
            u64 save_id;
            char path[64];
            size_t size;
            u8 data[MaxSaveFileSize];
        };

        static SaveFileEntry s_save_files[MaxSaveFiles] = {};
        static bool s_save_files_initialized = false;

        static void EnsureSaveFilesInitialized() {
            if (!s_save_files_initialized) {
                s_save_files_initialized = true;
                for (size_t i = 0; i < MaxSaveFiles; i++) {
                    s_save_files[i].in_use = false;
                    s_save_files[i].save_id = 0;
                    s_save_files[i].path[0] = '\0';
                    s_save_files[i].size = 0;
                }
                /* Pre-populate /file with valid empty SSL certificate store header: magic "sslT", count = 0 */
                /* SSL sysmodule save data ID is 0x8000000000000024 */
                s_save_files[0].in_use = true;
                s_save_files[0].save_id = 0x8000000000000024ULL;
                util::Strlcpy(s_save_files[0].path, "/file", sizeof(s_save_files[0].path));
                s_save_files[0].size = 76784;
                std::memset(s_save_files[0].data, 0, sizeof(s_save_files[0].data));
                s_save_files[0].data[0] = 0x73; /* 's' */
                s_save_files[0].data[1] = 0x73; /* 's' */
                s_save_files[0].data[2] = 0x6C; /* 'l' */
                s_save_files[0].data[3] = 0x54; /* 'T' */
                s_save_files[0].data[4] = 0x00; /* count = 0 (32-bit LE) */
                s_save_files[0].data[5] = 0x00;
                s_save_files[0].data[6] = 0x00;
                s_save_files[0].data[7] = 0x00;
            }
        }

        class DummySaveDataFile {
            private:
                int m_file_idx = -1;
            public:
                DummySaveDataFile(int idx = -1) : m_file_idx(idx) {}

                Result Read(ams::sf::Out<s64> out, s64 offset, const ams::sf::OutNonSecureBuffer &buffer, s64 size, ams::fs::ReadOption option) {
                    AMS_UNUSED(option);
                    EnsureSaveFilesInitialized();
                    if (m_file_idx < 0 || m_file_idx >= static_cast<int>(MaxSaveFiles) || !s_save_files[m_file_idx].in_use) {
                        *out = 0;
                        R_THROW(fs::ResultTargetNotFound());
                    }
                    auto &entry = s_save_files[m_file_idx];
                    if (offset < 0 || offset >= static_cast<s64>(entry.size)) {
                        *out = 0;
                        char msg[128];
                        util::SNPrintf(msg, sizeof(msg), "[FS] Read '%s' off=%ld sz=%ld -> EOF (0)\n",
                            entry.path, static_cast<long>(offset), static_cast<long>(size));
                        (void)svc::OutputDebugString(msg, std::strlen(msg));
                        R_SUCCEED();
                    }
                    size_t avail = entry.size - static_cast<size_t>(offset);
                    size_t to_copy = std::min(avail, static_cast<size_t>(size));
                    to_copy = std::min(to_copy, buffer.GetSize());
                    if (to_copy > 0) {
                        std::memset(buffer.GetPointer(), 0, to_copy);
                        if (static_cast<size_t>(offset) < sizeof(entry.data)) {
                            size_t copy_data = std::min(to_copy, sizeof(entry.data) - static_cast<size_t>(offset));
                            std::memcpy(buffer.GetPointer(), entry.data + offset, copy_data);
                        }
                    }
                    *out = to_copy;
                    char hex_sample[32] = {};
                    if (to_copy >= 4 && static_cast<size_t>(offset + 4) <= sizeof(entry.data)) {
                        util::SNPrintf(hex_sample, sizeof(hex_sample), " [%02X %02X %02X %02X]",
                            entry.data[offset + 0], entry.data[offset + 1], entry.data[offset + 2], entry.data[offset + 3]);
                    }
                    char msg[160];
                    util::SNPrintf(msg, sizeof(msg), "[FS] Read '%s' off=%ld sz=%ld -> READ %zu%s\n",
                        entry.path, static_cast<long>(offset), static_cast<long>(size), to_copy, hex_sample);
                    (void)svc::OutputDebugString(msg, std::strlen(msg));
                    R_SUCCEED();
                }

                Result Write(s64 offset, const ams::sf::InNonSecureBuffer &buffer, s64 size, ams::fs::WriteOption option) {
                    AMS_UNUSED(option);
                    EnsureSaveFilesInitialized();
                    if (m_file_idx < 0 || m_file_idx >= static_cast<int>(MaxSaveFiles) || !s_save_files[m_file_idx].in_use) {
                        R_THROW(fs::ResultTargetNotFound());
                    }
                    if (offset < 0) {
                        R_THROW(fs::ResultInvalidOffset());
                    }
                    auto &entry = s_save_files[m_file_idx];
                    size_t to_copy = static_cast<size_t>(size);
                    if (static_cast<size_t>(offset) < sizeof(entry.data)) {
                        size_t n = std::min(to_copy, sizeof(entry.data) - static_cast<size_t>(offset));
                        std::memcpy(entry.data + offset, buffer.GetPointer(), n);
                    }
                    if (static_cast<size_t>(offset) + to_copy > entry.size) {
                        entry.size = static_cast<size_t>(offset) + to_copy;
                    }
                    /* Muted to prevent flooding screen console */
                    /* char msg[128];
                    util::SNPrintf(msg, sizeof(msg), "[FS] Write '%s' off=%ld sz=%ld -> size=%zu\n",
                        entry.path, static_cast<long>(offset), static_cast<long>(size), entry.size);
                    (void)svc::OutputDebugString(msg, std::strlen(msg)); */
                    R_SUCCEED();
                }

                Result Flush() {
                    R_SUCCEED();
                }

                Result SetSize(s64 size) {
                    if (size < 0) R_THROW(fs::ResultInvalidSize());
                    EnsureSaveFilesInitialized();
                    if (m_file_idx >= 0 && m_file_idx < static_cast<int>(MaxSaveFiles) && s_save_files[m_file_idx].in_use) {
                        s_save_files[m_file_idx].size = static_cast<size_t>(size);
                    }
                    R_SUCCEED();
                }

                Result GetSize(ams::sf::Out<s64> out) {
                    EnsureSaveFilesInitialized();
                    if (m_file_idx >= 0 && m_file_idx < static_cast<int>(MaxSaveFiles) && s_save_files[m_file_idx].in_use) {
                        *out = s_save_files[m_file_idx].size;
                    } else {
                        *out = 0;
                    }
                    R_SUCCEED();
                }

                Result OperateRange(ams::sf::Out<ams::fs::FileQueryRangeInfo> out, s32 op_id, s64 offset, s64 size) {
                    AMS_UNUSED(op_id, offset, size);
                    std::memset(out.GetPointer(), 0, sizeof(ams::fs::FileQueryRangeInfo));
                    R_SUCCEED();
                }

                Result OperateRangeWithBuffer(const ams::sf::OutNonSecureBuffer &out_buf, const ams::sf::InNonSecureBuffer &in_buf, s32 op_id, s64 offset, s64 size) {
                    AMS_UNUSED(out_buf, in_buf, op_id, offset, size);
                    R_SUCCEED();
                }
        };
        static_assert(ams::fssrv::sf::IsIFile<DummySaveDataFile>);

        class DummySaveDataDirectory {
            public:
                Result Read(ams::sf::Out<s64> out, const ams::sf::OutBuffer &out_entries) {
                    AMS_UNUSED(out_entries);
                    *out = 0;
                    R_SUCCEED();
                }

                Result GetEntryCount(ams::sf::Out<s64> out) {
                    *out = 0;
                    R_SUCCEED();
                }
        };
        static_assert(ams::fssrv::sf::IsIDirectory<DummySaveDataDirectory>);

        class DummySaveDataFileSystem {
            private:
                u64 m_save_id = 0;
            public:
                DummySaveDataFileSystem(u64 save_id = 0) : m_save_id(save_id) {}

                Result CreateFile(const ams::fssrv::sf::Path &path, s64 size, s32 option) {
                    AMS_UNUSED(option);
                    EnsureSaveFilesInitialized();
                    char msg[128];
                    util::SNPrintf(msg, sizeof(msg), "[FS] SaveFS(0x%016llx) CreateFile '%s' sz=%ld\n",
                        static_cast<unsigned long long>(m_save_id), path.str, static_cast<long>(size));
                    (void)svc::OutputDebugString(msg, std::strlen(msg));

                    /* Look for existing entry */
                    for (size_t i = 0; i < MaxSaveFiles; i++) {
                        if (s_save_files[i].in_use && s_save_files[i].save_id == m_save_id && std::strcmp(s_save_files[i].path, path.str) == 0) {
                            s_save_files[i].size = static_cast<size_t>(size);
                            std::memset(s_save_files[i].data, 0, sizeof(s_save_files[i].data));
                            R_SUCCEED();
                        }
                    }
                    /* Allocate new entry */
                    for (size_t i = 0; i < MaxSaveFiles; i++) {
                        if (!s_save_files[i].in_use) {
                            s_save_files[i].in_use = true;
                            s_save_files[i].save_id = m_save_id;
                            util::Strlcpy(s_save_files[i].path, path.str, sizeof(s_save_files[i].path));
                            s_save_files[i].size = static_cast<size_t>(size);
                            std::memset(s_save_files[i].data, 0, sizeof(s_save_files[i].data));
                            R_SUCCEED();
                        }
                    }
                    R_SUCCEED();
                }

                Result DeleteFile(const ams::fssrv::sf::Path &path) {
                    EnsureSaveFilesInitialized();
                    for (size_t i = 0; i < MaxSaveFiles; i++) {
                        if (s_save_files[i].in_use && s_save_files[i].save_id == m_save_id && std::strcmp(s_save_files[i].path, path.str) == 0) {
                            s_save_files[i].in_use = false;
                            break;
                        }
                    }
                    R_SUCCEED();
                }

                Result CreateDirectory(const ams::fssrv::sf::Path &path) {
                    AMS_UNUSED(path);
                    R_SUCCEED();
                }

                Result DeleteDirectory(const ams::fssrv::sf::Path &path) {
                    AMS_UNUSED(path);
                    R_SUCCEED();
                }

                Result DeleteDirectoryRecursively(const ams::fssrv::sf::Path &path) {
                    AMS_UNUSED(path);
                    R_SUCCEED();
                }

                Result RenameFile(const ams::fssrv::sf::Path &old_path, const ams::fssrv::sf::Path &new_path) {
                    EnsureSaveFilesInitialized();
                    for (size_t i = 0; i < MaxSaveFiles; i++) {
                        if (s_save_files[i].in_use && s_save_files[i].save_id == m_save_id && std::strcmp(s_save_files[i].path, old_path.str) == 0) {
                            util::Strlcpy(s_save_files[i].path, new_path.str, sizeof(s_save_files[i].path));
                            break;
                        }
                    }
                    R_SUCCEED();
                }

                Result RenameDirectory(const ams::fssrv::sf::Path &old_path, const ams::fssrv::sf::Path &new_path) {
                    AMS_UNUSED(old_path, new_path);
                    R_SUCCEED();
                }

                Result GetEntryType(ams::sf::Out<u32> out, const ams::fssrv::sf::Path &path) {
                    EnsureSaveFilesInitialized();
                    if (std::strcmp(path.str, "/") == 0 || path.str[0] == '\0') {
                        *out = static_cast<u32>(fs::DirectoryEntryType_Directory);
                        R_SUCCEED();
                    }
                    char msg[128];
                    util::SNPrintf(msg, sizeof(msg), "[FS] SaveFS(0x%016llx) GetEntryType '%s'\n",
                        static_cast<unsigned long long>(m_save_id), path.str);
                    (void)svc::OutputDebugString(msg, std::strlen(msg));

                    for (size_t i = 0; i < MaxSaveFiles; i++) {
                        if (s_save_files[i].in_use && s_save_files[i].save_id == m_save_id && std::strcmp(s_save_files[i].path, path.str) == 0) {
                            *out = static_cast<u32>(fs::DirectoryEntryType_File);
                            R_SUCCEED();
                        }
                    }
                    /* Not found: return PathNotFound */
                    R_THROW(fs::ResultPathNotFound());
                }

                Result OpenFile(ams::sf::Out<ams::sf::SharedPointer<ams::fssrv::sf::IFile>> out, const ams::fssrv::sf::Path &path, u32 mode) {
                    EnsureSaveFilesInitialized();
                    char msg[128];
                    util::SNPrintf(msg, sizeof(msg), "[FS] SaveFS(0x%016llx) OpenFile '%s' mode=0x%x\n",
                        static_cast<unsigned long long>(m_save_id), path.str, mode);
                    (void)svc::OutputDebugString(msg, std::strlen(msg));

                    for (size_t i = 0; i < MaxSaveFiles; i++) {
                        if (s_save_files[i].in_use && s_save_files[i].save_id == m_save_id && std::strcmp(s_save_files[i].path, path.str) == 0) {
                            auto file = impl::FileSystemObjectFactory::CreateSharedEmplaced<ams::fssrv::sf::IFile, DummySaveDataFile>(static_cast<int>(i));
                            R_UNLESS(file != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());
                            *out = std::move(file);
                            R_SUCCEED();
                        }
                    }

                    /* If mode allows writing, auto-create the file */
                    if ((mode & fs::OpenMode_Write) != 0) {
                        for (size_t i = 0; i < MaxSaveFiles; i++) {
                            if (!s_save_files[i].in_use) {
                                s_save_files[i].in_use = true;
                                s_save_files[i].save_id = m_save_id;
                                util::Strlcpy(s_save_files[i].path, path.str, sizeof(s_save_files[i].path));
                                s_save_files[i].size = 0;
                                std::memset(s_save_files[i].data, 0, sizeof(s_save_files[i].data));
                                auto file = impl::FileSystemObjectFactory::CreateSharedEmplaced<ams::fssrv::sf::IFile, DummySaveDataFile>(static_cast<int>(i));
                                R_UNLESS(file != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());
                                *out = std::move(file);
                                R_SUCCEED();
                            }
                        }
                    }

                    /* File does not exist: return PathNotFound */
                    char not_found[128];
                    util::SNPrintf(not_found, sizeof(not_found), "[FS] SaveFS(0x%016llx) OpenFile '%s' -> PathNotFound!\n",
                        static_cast<unsigned long long>(m_save_id), path.str);
                    (void)svc::OutputDebugString(not_found, std::strlen(not_found));
                    R_THROW(fs::ResultPathNotFound());
                }

                Result OpenDirectory(ams::sf::Out<ams::sf::SharedPointer<ams::fssrv::sf::IDirectory>> out, const ams::fssrv::sf::Path &path, u32 mode) {
                    AMS_UNUSED(path, mode);
                    auto dir = impl::FileSystemObjectFactory::CreateSharedEmplaced<ams::fssrv::sf::IDirectory, DummySaveDataDirectory>();
                    R_UNLESS(dir != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());
                    *out = std::move(dir);
                    R_SUCCEED();
                }

                Result Commit() {
                    (void)svc::OutputDebugString("[FS] SaveFS Commit()\n", 20);
                    R_SUCCEED();
                }

                Result GetFreeSpaceSize(ams::sf::Out<s64> out, const ams::fssrv::sf::Path &path) {
                    AMS_UNUSED(path);
                    *out = 100 * 1024 * 1024;
                    R_SUCCEED();
                }

                Result GetTotalSpaceSize(ams::sf::Out<s64> out, const ams::fssrv::sf::Path &path) {
                    AMS_UNUSED(path);
                    *out = 100 * 1024 * 1024;
                    R_SUCCEED();
                }

                Result CleanDirectoryRecursively(const ams::fssrv::sf::Path &path) {
                    AMS_UNUSED(path);
                    R_SUCCEED();
                }

                Result GetFileTimeStampRaw(ams::sf::Out<ams::fs::FileTimeStampRaw> out, const ams::fssrv::sf::Path &path) {
                    AMS_UNUSED(path);
                    std::memset(out.GetPointer(), 0, sizeof(ams::fs::FileTimeStampRaw));
                    R_SUCCEED();
                }

                Result QueryEntry(const ams::sf::OutNonSecureBuffer &out_buf, const ams::sf::InNonSecureBuffer &in_buf, s32 query_id, const ams::fssrv::sf::Path &path) {
                    AMS_UNUSED(out_buf, in_buf, query_id, path);
                    R_SUCCEED();
                }
        };
        static_assert(ams::fssrv::sf::IsIFileSystem<DummySaveDataFileSystem>);

        class DummySaveDataInfoReader {
            public:
                Result ReadSaveDataInfo(ams::sf::Out<s64> out_count, const ams::sf::OutBuffer &out_buffer) {
                    AMS_UNUSED(out_buffer);
                    *out_count = 0;
                    R_SUCCEED();
                }
        };
        static_assert(ams::fssrv::sf::IsISaveDataInfoReader<DummySaveDataInfoReader>);

        class DummyEventNotifier {
            private:
                os::SystemEventType m_event;
                bool m_initialized = false;
            public:
                DummyEventNotifier() {
                    if (R_SUCCEEDED(os::CreateSystemEvent(std::addressof(m_event), os::EventClearMode_ManualClear, true))) {
                        m_initialized = true;
                    }
                }
                ~DummyEventNotifier() {
                    if (m_initialized) {
                        os::DestroySystemEvent(std::addressof(m_event));
                    }
                }
                Result GetEventHandle(ams::sf::OutCopyHandle out) {
                    if (m_initialized) {
                        out.SetValue(os::GetReadableHandleOfSystemEvent(std::addressof(m_event)), false);
                    }
                    R_SUCCEED();
                }
        };
        static_assert(ams::fssrv::sf::IsIEventNotifier<DummyEventNotifier>);

        class DummyDeviceOperator {
            public:
                Result IsSdCardInserted(ams::sf::Out<bool> out) {
                    *out = true;
                    R_SUCCEED();
                }
                Result GetSdCardSpeedMode(ams::sf::Out<s64> out) {
                    *out = 0;
                    R_SUCCEED();
                }
                Result GetSdCardCid(ams::sf::OutBuffer out, s64 size) {
                    std::memset(out.GetPointer(), 0, static_cast<size_t>(size));
                    R_SUCCEED();
                }
                Result GetSdCardUserAreaSize(ams::sf::Out<s64> out) {
                    *out = 64ULL * 1024 * 1024 * 1024;
                    R_SUCCEED();
                }
                Result GetSdCardProtectedAreaSize(ams::sf::Out<s64> out) {
                    *out = 0;
                    R_SUCCEED();
                }
                Result GetAndClearSdCardErrorInfo(ams::sf::Out<fs::StorageErrorInfo> out_sei, ams::sf::Out<s64> out_size, ams::sf::OutBuffer out_buf, s64 size) {
                    AMS_UNUSED(out_sei, out_size, out_buf, size);
                    R_SUCCEED();
                }
                Result GetMmcCid(ams::sf::OutBuffer out, s64 size) {
                    std::memset(out.GetPointer(), 0, static_cast<size_t>(size));
                    R_SUCCEED();
                }
                Result GetMmcSpeedMode(ams::sf::Out<s64> out) {
                    *out = 0;
                    R_SUCCEED();
                }
                Result GetMmcPatrolCount(ams::sf::Out<u32> out) {
                    *out = 0;
                    R_SUCCEED();
                }
                Result GetAndClearMmcErrorInfo(ams::sf::Out<fs::StorageErrorInfo> out_sei, ams::sf::Out<s64> out_size, ams::sf::OutBuffer out_buf, s64 size) {
                    AMS_UNUSED(out_sei, out_size, out_buf, size);
                    R_SUCCEED();
                }
                Result GetMmcExtendedCsd(ams::sf::OutBuffer out, s64 size) {
                    std::memset(out.GetPointer(), 0, static_cast<size_t>(size));
                    R_SUCCEED();
                }
                Result IsGameCardInserted(ams::sf::Out<bool> out) {
                    *out = false;
                    R_SUCCEED();
                }
                Result GetGameCardHandle(ams::sf::Out<u32> out) {
                    *out = 0;
                    R_THROW(fs::ResultTargetNotFound());
                }
                Result GetGameCardIdSet(ams::sf::OutBuffer out, s64 size) {
                    std::memset(out.GetPointer(), 0, static_cast<size_t>(size));
                    R_THROW(fs::ResultTargetNotFound());
                }
                Result GetGameCardErrorReportInfo(ams::sf::Out<fs::GameCardErrorReportInfo> out) {
                    AMS_UNUSED(out);
                    R_THROW(fs::ResultTargetNotFound());
                }
                Result GetGameCardDeviceId(ams::sf::OutBuffer out, s64 size) {
                    std::memset(out.GetPointer(), 0, static_cast<size_t>(size));
                    R_THROW(fs::ResultTargetNotFound());
                }
        };
        static_assert(ams::fssrv::sf::IsIDeviceOperator<DummyDeviceOperator>);

    }

    FileSystemProxyImpl::FileSystemProxyImpl() {
        /* TODO: Set core impl. */
        m_process_id = os::InvalidProcessId.value;
    }

    FileSystemProxyImpl::~FileSystemProxyImpl() {
        /* ... */
    }

    #pragma GCC diagnostic push
    #pragma GCC diagnostic ignored "-Wunused-parameter"

    Result FileSystemProxyImpl::OpenFileSystem(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IFileSystem>> out, const fssrv::sf::FspPath &path, u32 type) {
        AMS_UNUSED(type);
        R_RETURN(this->OpenHostFileSystemWithOption(out, path, fs::MountHostOption::None._value));
    }

    Result FileSystemProxyImpl::SetCurrentProcess(const ams::sf::ClientProcessId &client_pid) {
        /* Set current process. */
        m_process_id = client_pid.GetValue().value;
        char msg[64];
        util::SNPrintf(msg, sizeof(msg), "[FSP_SRV] SetCurrentProcess pid=%lu\n", static_cast<unsigned long>(m_process_id));
        (void)svc::OutputDebugString(msg, std::strlen(msg));

        /* TODO: Allocate NcaFileSystemService. */
        /* TODO: Allocate SaveDataFileSystemService. */
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::OpenDataFileSystemByCurrentProcess(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IFileSystem>> out) {
        char msg[96];
        util::SNPrintf(msg, sizeof(msg), "[FS] OpenDataFileSystemByCurrentProcess pid=%lu\n", static_cast<unsigned long>(m_process_id));
        (void)svc::OutputDebugString(msg, std::strlen(msg));
        AMS_UNUSED(out);
        R_THROW(fs::ResultNotImplemented());
    }

    Result FileSystemProxyImpl::OpenFileSystemWithPatch(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IFileSystem>> out, ncm::ProgramId program_id, u32 type) {
        AMS_UNUSED(out, program_id, type);
        R_THROW(fs::ResultPathNotFound());
    }

    Result FileSystemProxyImpl::OpenFileSystemWithIdObsolete(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IFileSystem>> out, const fssrv::sf::FspPath &path, u64 program_id, u32 type) {
        AMS_UNUSED(program_id, type);
        R_RETURN(this->OpenHostFileSystemWithOption(out, path, fs::MountHostOption::None._value));
    }

    Result FileSystemProxyImpl::OpenFileSystemWithId(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IFileSystem>> out, const fssrv::sf::FspPath &path, fs::ContentAttributes attr, u64 program_id, u32 type) {
        AMS_UNUSED(attr);
        char msg[160];
        util::SNPrintf(msg, sizeof(msg), "[FS] OpenFileSystemWithId('%s', prog=0x%016llx, type=%u)\n", path.str, static_cast<unsigned long long>(program_id), type);
        (void)svc::OutputDebugString(msg, std::strlen(msg));

        /* If this is a Package filesystem request, open the .nsp as a PFS0. */
        if (type == static_cast<u32>(fs::impl::FileSystemProxyType_Package)) {
            /* First, convert sdmc:/ paths to /sdcard/ */
            char resolved_path[sizeof(path.str) + 16] = {};
            const char *src = path.str;
            if (std::strncmp(src, "sdmc:/", 6) == 0) {
                std::snprintf(resolved_path, sizeof(resolved_path), "/sdcard/%s", src + 6);
                src = resolved_path;
            } else if (std::strncmp(src, "sdmc:", 5) == 0) {
                std::snprintf(resolved_path, sizeof(resolved_path), "/sdcard%s", src + 5);
                src = resolved_path;
            } else if (resolved_path[0] == 0) {
                std::strncpy(resolved_path, src, sizeof(resolved_path) - 1);
                src = resolved_path;
            }

            /* Open the .nsp file directly from the local filesystem. */
            std::unique_ptr<fs::fsa::IFile> nsp_file;
            {
                /* Create a local filesystem rooted at "/" */
                fssrv::fscreator::LocalFileSystemCreator local_fs_creator(true);
                std::shared_ptr<fs::fsa::IFileSystem> root_fs;

                fs::Path root_path;
                R_TRY(root_path.Initialize("/"));
                R_TRY(root_path.Normalize(fs::PathFlags{}));
                R_TRY(static_cast<fscreator::ILocalFileSystemCreator &>(local_fs_creator).Create(std::addressof(root_fs), root_path, false));

                /* Open the nsp file */
                fs::Path nsp_path;
                R_TRY(nsp_path.Initialize(src));
                fs::PathFlags pf;
                pf.AllowWindowsPath();
                pf.AllowRelativePath();
                pf.AllowEmptyPath();
                R_TRY(nsp_path.Normalize(pf));

                R_TRY(root_fs->OpenFile(std::addressof(nsp_file), nsp_path, fs::OpenMode_Read));
            }

            /* Create a FileStorage wrapping the file. */
            auto nsp_storage = fs::AllocateShared<fs::FileStorage>(std::move(nsp_file));
            R_UNLESS(nsp_storage != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());

            /* Create a PartitionFileSystem (PFS0) from the storage. */
            auto pfs = fssystem::AllocateShared<fssystem::PartitionFileSystem>();
            R_UNLESS(pfs != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());

            R_TRY(pfs->Initialize(nsp_storage));

            /* Wrap as IFileSystem adapter. */
            fs::PathFlags pfs_flags;
            pfs_flags.AllowEmptyPath();
            auto sf_fs = impl::FileSystemObjectFactory::CreateSharedEmplaced<fssrv::sf::IFileSystem, impl::FileSystemInterfaceAdapter>(std::move(pfs), pfs_flags, false);
            R_UNLESS(sf_fs != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());

            *out = std::move(sf_fs);
            R_SUCCEED();
        }

        /* Default: treat as a host filesystem path. */
        R_RETURN(this->OpenHostFileSystemWithOption(out, path, fs::MountHostOption::None._value));
    }

    Result FileSystemProxyImpl::OpenDataFileSystemByProgramId(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IFileSystem>> out, ncm::ProgramId program_id) {
        AMS_UNUSED(out, program_id);
        R_THROW(fs::ResultPathNotFound());
    }

    Result FileSystemProxyImpl::OpenBisFileSystem(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IFileSystem>> out, const fssrv::sf::FspPath &path, u32 id) {
        AMS_UNUSED(out, path, id);
        R_THROW(fs::ResultPathNotFound());
    }

    namespace {

        u16 CalculateCalibrationCrc16(const void *data, size_t size) {
            constexpr u16 CrcTable[16] = {
                0x0000, 0xCC01, 0xD801, 0x1400, 0xF001, 0x3C00, 0x2800, 0xE401,
                0xA001, 0x6C00, 0x7800, 0xB401, 0x5000, 0x9C01, 0x8801, 0x4400
            };
            u16 crc = 0x55AA;
            const u8 *p = static_cast<const u8 *>(data);
            for (size_t i = 0; i < size; ++i) {
                crc = (crc >> 4) ^ (CrcTable[crc & 0xF]) ^ (CrcTable[(p[i] >> 0) & 0xF]);
                crc = (crc >> 4) ^ (CrcTable[crc & 0xF]) ^ (CrcTable[(p[i] >> 4) & 0xF]);
            }
            return crc;
        }

        alignas(4096) u8 g_calibration_binary_data[0x8000] = {};
        bool g_calibration_binary_initialized = false;

        void InitializeCalibrationBinaryData() {
            if (g_calibration_binary_initialized) {
                return;
            }

            std::memset(g_calibration_binary_data, 0, sizeof(g_calibration_binary_data));

            // Magic 'CAL0'
            g_calibration_binary_data[0] = 'C';
            g_calibration_binary_data[1] = 'A';
            g_calibration_binary_data[2] = 'L';
            g_calibration_binary_data[3] = '0';

            // Version 0x00020000
            *reinterpret_cast<u32 *>(g_calibration_binary_data + 4) = 0x00020000;

            // Body size: 0x8000 - 0x40 = 0x7FC0
            *reinterpret_cast<u32 *>(g_calibration_binary_data + 8) = 0x7FC0;

            // Specific calibration block payloads
            // 0x0040: ConfigurationId1 -> "FP_ICOSA_00_00_00"
            const char config_id[] = "FP_ICOSA_00_00_00";
            std::memcpy(g_calibration_binary_data + 0x0040, config_id, sizeof(config_id));

            // 0x0080: WlanCountryCodes (count = 1 at 0x80, last_index = 0 at 0x84, code "US" at 0x88)
            *reinterpret_cast<u32 *>(g_calibration_binary_data + 0x0080) = 1;
            *reinterpret_cast<u32 *>(g_calibration_binary_data + 0x0084) = 0;
            g_calibration_binary_data[0x0088] = 'U';
            g_calibration_binary_data[0x0089] = 'S';

            // 0x0210: WlanMacAddress
            const u8 wlan_mac[6] = { 0x00, 0x09, 0xBF, 0x12, 0x34, 0x56 };
            std::memcpy(g_calibration_binary_data + 0x0210, wlan_mac, sizeof(wlan_mac));

            // 0x0220: BdAddress
            const u8 bd_mac[6] = { 0x00, 0x09, 0xBF, 0x65, 0x43, 0x21 };
            std::memcpy(g_calibration_binary_data + 0x0220, bd_mac, sizeof(bd_mac));

            // 0x0250: SerialNumber -> "XAW00000000000"
            const char serial[] = "XAW00000000000";
            std::memcpy(g_calibration_binary_data + 0x0250, serial, sizeof(serial));

            // 0x0480: EccB233DeviceCertificate -> DeviceId hex string at 0x0546
            const char device_id[] = "0011223344556677";
            std::memcpy(g_calibration_binary_data + 0x0546, device_id, 16);

            // 0x2ce0: BatteryLot -> "SAMSUNG_EB-BG781B"
            const char batt_lot[] = "SAMSUNG_EB-BG781B";
            std::memcpy(g_calibration_binary_data + 0x2ce0, batt_lot, sizeof(batt_lot));

            // 0x4310: BatteryVersion -> 1
            g_calibration_binary_data[0x4310] = 0x01;

            // All 52 CAL0 CRC-protected blocks
            struct CalBlockDef {
                size_t offset;
                size_t size;
                size_t crc_offset;
            };

            static constexpr CalBlockDef CalBlocks[] = {
                { 0x0040, 0x01e, 0x005e },
                { 0x0080, 0x18e, 0x020e },
                { 0x0210, 0x006, 0x0216 },
                { 0x0220, 0x006, 0x0226 },
                { 0x0230, 0x006, 0x0236 },
                { 0x0238, 0x006, 0x023e },
                { 0x0240, 0x006, 0x0246 },
                { 0x0248, 0x006, 0x024e },
                { 0x0250, 0x01e, 0x026e },
                { 0x0440, 0x03e, 0x047e },
                { 0x0480, 0x18e, 0x060e },
                { 0x09b0, 0x11e, 0x0ace },
                { 0x0ad0, 0x00e, 0x0ade },
                { 0x2320, 0x11e, 0x243e },
                { 0x2860, 0x22e, 0x2a8e },
                { 0x2a90, 0x24e, 0x2cde },
                { 0x2ce0, 0x01e, 0x2cfe },
                { 0x2d00, 0x80e, 0x350e },
                { 0x3510, 0x00e, 0x351e },
                { 0x3520, 0x05e, 0x357e },
                { 0x3580, 0x01e, 0x359e },
                { 0x35a0, 0x07e, 0x361e },
                { 0x3620, 0x04e, 0x366e },
                { 0x3670, 0x02e, 0x369e },
                { 0x36a0, 0x09e, 0x373e },
                { 0x3740, 0x00e, 0x374e },
                { 0x3750, 0x00e, 0x375e },
                { 0x3760, 0x00e, 0x376e },
                { 0x3770, 0x05e, 0x37ce },
                { 0x3890, 0x24e, 0x3ade },
                { 0x3ae0, 0x13e, 0x3c1e },
                { 0x3c20, 0x13e, 0x3d5e },
                { 0x3d60, 0x00e, 0x3d6e },
                { 0x3d70, 0x24e, 0x3fbe },
                { 0x3fc0, 0x24e, 0x420e },
                { 0x4210, 0x00e, 0x421e },
                { 0x4220, 0x00e, 0x422e },
                { 0x4230, 0x00e, 0x423e },
                { 0x4240, 0x00e, 0x424e },
                { 0x4250, 0x00e, 0x425e },
                { 0x4260, 0x00e, 0x426e },
                { 0x4270, 0x00e, 0x427e },
                { 0x4280, 0x01e, 0x429e },
                { 0x42a0, 0x00e, 0x42ae },
                { 0x42b0, 0x00e, 0x42be },
                { 0x42c0, 0x01e, 0x42de },
                { 0x42e0, 0x00e, 0x42ee },
                { 0x42f0, 0x00e, 0x42fe },
                { 0x4300, 0x00e, 0x430e },
                { 0x4310, 0x00e, 0x431e },
                { 0x4330, 0x00e, 0x433e },
                { 0x4340, 0x00e, 0x434e },
            };

            for (const auto &b : CalBlocks) {
                u16 crc = CalculateCalibrationCrc16(g_calibration_binary_data + b.offset, b.size);
                *reinterpret_cast<u16 *>(g_calibration_binary_data + b.crc_offset) = crc;
            }

            // SslCertificateBlock SHA-256 (0x0AE0, size 0x820, body 0x800)
            ::ams::crypto::GenerateSha256(g_calibration_binary_data + 0x0AE0 + 0x800, 32, g_calibration_binary_data + 0x0AE0, 0x800);

            // Header body hash (SHA256 of 0x40..0x7FFF, size 0x7FC0)
            ::ams::crypto::GenerateSha256(g_calibration_binary_data + 0x20, 32, g_calibration_binary_data + 0x40, 0x7FC0);

            // Header CRC (first 0x1E bytes)
            u16 header_crc = CalculateCalibrationCrc16(g_calibration_binary_data, 0x1E);
            *reinterpret_cast<u16 *>(g_calibration_binary_data + 0x1E) = header_crc;

            g_calibration_binary_initialized = true;
        }

    }

    Result FileSystemProxyImpl::OpenBisStorage(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IStorage>> out, u32 id) {
        char msg[120];
        util::SNPrintf(msg, sizeof(msg), "[FS] OpenBisStorage(id=%u)\n", id);
        (void)svc::OutputDebugString(msg, std::strlen(msg));

        InitializeCalibrationBinaryData();

        auto mem_storage = fs::AllocateShared<fs::MemoryStorage>(g_calibration_binary_data, static_cast<s64>(sizeof(g_calibration_binary_data)));
        R_UNLESS(mem_storage != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());

        auto sf_storage = impl::FileSystemObjectFactory::CreateSharedEmplaced<fssrv::sf::IStorage, impl::StorageInterfaceAdapter>(std::move(mem_storage));
        R_UNLESS(sf_storage != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());

        *out = std::move(sf_storage);
        const char ok_bis_msg[] = "[FS] OpenBisStorage -> PROVIDED OK!\n";
        (void)svc::OutputDebugString(ok_bis_msg, sizeof(ok_bis_msg) - 1);
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::InvalidateBisCache() {
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::OpenHostFileSystem(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IFileSystem>> out, const fssrv::sf::FspPath &path) {
        /* Invoke the modern API from the legacy API. */
        R_RETURN(this->OpenHostFileSystemWithOption(out, path, fs::MountHostOption::None._value));
    }

    Result FileSystemProxyImpl::OpenSdCardFileSystem(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IFileSystem>> out) {
        fssrv::sf::FspPath path = {};
        std::strncpy(path.str, "/sdcard", sizeof(path.str) - 1);
        R_RETURN(this->OpenHostFileSystemWithOption(out, path, fs::MountHostOption::None._value));
    }

    Result FileSystemProxyImpl::FormatSdCardFileSystem() {
        R_THROW(fs::ResultNotImplemented());
    }

    Result FileSystemProxyImpl::DeleteSaveDataFileSystem(u64 save_data_id) {
        AMS_UNUSED(save_data_id);
        R_THROW(fs::ResultTargetNotFound());
    }

    Result FileSystemProxyImpl::CreateSaveDataFileSystem(const fs::SaveDataAttribute &attribute, const fs::SaveDataCreationInfo &creation_info, const fs::SaveDataMetaInfo &meta_info) {
        AMS_UNUSED(attribute, creation_info, meta_info);
        (void)svc::OutputDebugString("[FS] CreateSaveDataFileSystem -> SUCCESS\n", 40);
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::CreateSaveDataFileSystemBySystemSaveDataId(const fs::SaveDataAttribute &attribute, const fs::SaveDataCreationInfo &creation_info) {
        AMS_UNUSED(creation_info);
        char msg[128];
        util::SNPrintf(msg, sizeof(msg), "[FS] CreateSaveBySysId(0x%016llx) -> OK\n",
            static_cast<unsigned long long>(attribute.system_save_data_id));
        (void)svc::OutputDebugString(msg, std::strlen(msg));
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::RegisterSaveDataFileSystemAtomicDeletion(const ams::sf::InBuffer &save_data_ids) {
        AMS_UNUSED(save_data_ids);
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::DeleteSaveDataFileSystemBySaveDataSpaceId(u8 indexer_space_id, u64 save_data_id) {
        AMS_UNUSED(indexer_space_id, save_data_id);
        R_THROW(fs::ResultTargetNotFound());
    }

    Result FileSystemProxyImpl::FormatSdCardDryRun() {
        R_THROW(fs::ResultNotImplemented());
    }

    Result FileSystemProxyImpl::IsExFatSupported(ams::sf::Out<bool> out) {
        *out = true;
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::DeleteSaveDataFileSystemBySaveDataAttribute(u8 space_id, const fs::SaveDataAttribute &attribute) {
        AMS_UNUSED(space_id, attribute);
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::OpenGameCardStorage(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IStorage>> out, u32 handle, u32 partition) {
        AMS_UNUSED(out, handle, partition);
        R_THROW(fs::ResultTargetNotFound());
    }

    Result FileSystemProxyImpl::OpenGameCardFileSystem(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IFileSystem>> out, u32 handle, u32 partition) {
        AMS_UNUSED(out, handle, partition);
        R_THROW(fs::ResultTargetNotFound());
    }

    Result FileSystemProxyImpl::ExtendSaveDataFileSystem(u8 space_id, u64 save_data_id, s64 available_size, s64 journal_size) {
        AMS_UNUSED(space_id, save_data_id, available_size, journal_size);
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::DeleteCacheStorage(u16 index) {
        AMS_UNUSED(index);
        R_THROW(fs::ResultTargetNotFound());
    }

    Result FileSystemProxyImpl::GetCacheStorageSize(ams::sf::Out<s64> out_size, ams::sf::Out<s64> out_journal_size, u16 index) {
        AMS_UNUSED(index);
        *out_size = 0;
        *out_journal_size = 0;
        R_THROW(fs::ResultTargetNotFound());
    }

    Result FileSystemProxyImpl::CreateSaveDataFileSystemWithHashSalt(const fs::SaveDataAttribute &attribute, const fs::SaveDataCreationInfo &creation_info, const fs::SaveDataMetaInfo &meta_info, const fs::HashSalt &salt) {
        AMS_UNUSED(attribute, creation_info, meta_info, salt);
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::OpenHostFileSystemWithOption(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IFileSystem>> out, const fssrv::sf::FspPath &path, u32 _option) {
        /* Convert the path. */
        char path_buffer[sizeof(path.str) + 16] = {};
        const char *src_path = path.str;
        if (std::strncmp(src_path, "sdmc:/", 6) == 0) {
            std::snprintf(path_buffer, sizeof(path_buffer), "/sdcard/%s", src_path + 6);
            src_path = path_buffer;
        } else if (std::strncmp(src_path, "sdmc:", 5) == 0) {
            std::snprintf(path_buffer, sizeof(path_buffer), "/sdcard%s", src_path + 5);
            src_path = path_buffer;
        }

        fs::Path normalized_path;
        #if defined(ATMOSPHERE_OS_WINDOWS)
        R_TRY(normalized_path.Initialize(src_path));
        #else
        if (src_path[0] == '/' && src_path[1] == '/') {
            R_TRY(normalized_path.Initialize(src_path));
        } else {
            R_TRY(normalized_path.InitializeWithReplaceUnc(src_path));
        }
        #endif

        /* Normalize the path. */
        fs::PathFlags path_flags;
        path_flags.AllowWindowsPath();
        path_flags.AllowRelativePath();
        path_flags.AllowEmptyPath();
        R_TRY(normalized_path.Normalize(path_flags));

        /* Parse option. */
        const fs::MountHostOption option{ _option };

        /* TODO: FileSystemProxyCoreImpl::OpenHostFileSystem */
        /* TODO: use creator interfaces */
        std::shared_ptr<fs::fsa::IFileSystem> fs;
        {
            fssrv::fscreator::LocalFileSystemCreator local_fs_creator(true);

            R_TRY(static_cast<fscreator::ILocalFileSystemCreator &>(local_fs_creator).Create(std::addressof(fs), normalized_path, option.HasPseudoCaseSensitiveFlag()));
        }

        /* Determine path flags for the result fs. */
        fs::PathFlags host_path_flags;
        if (path.str[0] == 0) {
            host_path_flags.AllowWindowsPath();
        }

        /* Create an interface adapter. */
        auto sf_fs = impl::FileSystemObjectFactory::CreateSharedEmplaced<fssrv::sf::IFileSystem, impl::FileSystemInterfaceAdapter>(std::move(fs), host_path_flags, false);
        R_UNLESS(sf_fs != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());

        /* Set the output. */
        *out = std::move(sf_fs);
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::OpenSaveDataFileSystem(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IFileSystem>> out, u8 space_id, const fs::SaveDataAttribute &attribute) {
        u64 save_id = attribute.program_id.value;
        char msg[128];
        util::SNPrintf(msg, sizeof(msg), "[FS] OpenSaveData(space=%u, prog=0x%016llx) -> SUCCESS!\n",
            static_cast<unsigned>(space_id), static_cast<unsigned long long>(save_id));
        (void)svc::OutputDebugString(msg, std::strlen(msg));

        auto sf_fs = impl::FileSystemObjectFactory::CreateSharedEmplaced<fssrv::sf::IFileSystem, DummySaveDataFileSystem>(save_id);
        R_UNLESS(sf_fs != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());

        *out = std::move(sf_fs);
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::OpenSaveDataFileSystemBySystemSaveDataId(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IFileSystem>> out, u8 space_id, const fs::SaveDataAttribute &attribute) {
        u64 save_id = attribute.system_save_data_id;
        char msg[128];
        util::SNPrintf(msg, sizeof(msg), "[FS] OpenSaveBySysId(0x%016llx, sp=%u)\n",
            static_cast<unsigned long long>(save_id),
            static_cast<unsigned>(space_id));
        (void)svc::OutputDebugString(msg, std::strlen(msg));

        auto sf_fs = impl::FileSystemObjectFactory::CreateSharedEmplaced<fssrv::sf::IFileSystem, DummySaveDataFileSystem>(save_id);
        R_UNLESS(sf_fs != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());

        *out = std::move(sf_fs);
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::OpenReadOnlySaveDataFileSystem(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IFileSystem>> out, u8 space_id, const fs::SaveDataAttribute &attribute) {
        u64 save_id = attribute.system_save_data_id ? attribute.system_save_data_id : attribute.program_id.value;
        char msg[128];
        util::SNPrintf(msg, sizeof(msg), "[FS] OpenROSaveBySysId(0x%016llx, sp=%u)\n",
            static_cast<unsigned long long>(save_id),
            static_cast<unsigned>(space_id));
        (void)svc::OutputDebugString(msg, std::strlen(msg));

        auto sf_fs = impl::FileSystemObjectFactory::CreateSharedEmplaced<fssrv::sf::IFileSystem, DummySaveDataFileSystem>(save_id);
        R_UNLESS(sf_fs != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());

        *out = std::move(sf_fs);
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::ReadSaveDataFileSystemExtraDataBySaveDataSpaceId(const ams::sf::OutBuffer &buffer, u8 space_id, u64 save_data_id) {
        AMS_UNUSED(space_id, save_data_id);
        std::memset(buffer.GetPointer(), 0, buffer.GetSize());
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::ReadSaveDataFileSystemExtraData(const ams::sf::OutBuffer &buffer, u64 save_data_id) {
        AMS_UNUSED(save_data_id);
        std::memset(buffer.GetPointer(), 0, buffer.GetSize());
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::WriteSaveDataFileSystemExtraData(u64 save_data_id, u8 space_id, const ams::sf::InBuffer &buffer) {
        AMS_UNUSED(save_data_id, space_id, buffer);
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::OpenSaveDataInfoReader(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::ISaveDataInfoReader>> out) {
        auto reader = impl::FileSystemObjectFactory::CreateSharedEmplaced<fssrv::sf::ISaveDataInfoReader, DummySaveDataInfoReader>();
        R_UNLESS(reader != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());
        *out = std::move(reader);
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::OpenSaveDataInfoReaderBySaveDataSpaceId(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::ISaveDataInfoReader>> out, u8 space_id) {
        char msg[96];
        util::SNPrintf(msg, sizeof(msg), "[FS] OpenSaveDataInfoReaderBySpace(sp=%u) -> empty OK!\n", static_cast<unsigned>(space_id));
        (void)svc::OutputDebugString(msg, std::strlen(msg));
        auto reader = impl::FileSystemObjectFactory::CreateSharedEmplaced<fssrv::sf::ISaveDataInfoReader, DummySaveDataInfoReader>();
        R_UNLESS(reader != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());
        *out = std::move(reader);
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::OpenSaveDataInfoReaderOnlyCacheStorage(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::ISaveDataInfoReader>> out) {
        auto reader = impl::FileSystemObjectFactory::CreateSharedEmplaced<fssrv::sf::ISaveDataInfoReader, DummySaveDataInfoReader>();
        R_UNLESS(reader != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());
        *out = std::move(reader);
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::OpenSaveDataInfoReaderWithFilter(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::ISaveDataInfoReader>> out, u8 space_id, const fssrv::sf::SaveDataFilterRaw &filter) {
        AMS_UNUSED(space_id, filter);
        auto reader = impl::FileSystemObjectFactory::CreateSharedEmplaced<fssrv::sf::ISaveDataInfoReader, DummySaveDataInfoReader>();
        R_UNLESS(reader != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());
        *out = std::move(reader);
        R_SUCCEED();
    }

    /* ... */

    Result FileSystemProxyImpl::OpenImageDirectoryFileSystem(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IFileSystem>> out, u32 id) {
        AMS_UNUSED(out, id);
        R_THROW(fs::ResultTargetNotFound());
    }

    /* ... */

    Result FileSystemProxyImpl::OpenContentStorageFileSystem(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IFileSystem>> out, u32 id) {
        AMS_UNUSED(out, id);
        R_THROW(fs::ResultTargetNotFound());
    }

    /* ... */

    namespace {

        Result OpenEmbeddedQlaunchStorage(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IStorage>> &out) {
            auto mem_storage = fs::AllocateShared<fs::MemoryStorage>(const_cast<u8 *>(g_embedded_qlaunch_romfs_data), static_cast<s64>(g_embedded_qlaunch_romfs_size));
            R_UNLESS(mem_storage != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());

            auto sf_storage = impl::FileSystemObjectFactory::CreateSharedEmplaced<fssrv::sf::IStorage, impl::StorageInterfaceAdapter>(std::move(mem_storage));
            R_UNLESS(sf_storage != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());

            *out = std::move(sf_storage);
            R_SUCCEED();
        }

    }

    Result FileSystemProxyImpl::OpenDataStorageByCurrentProcess(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IStorage>> out) {
        R_TRY(OpenEmbeddedQlaunchStorage(out));
        char msg[120];
        util::SNPrintf(msg, sizeof(msg), "[FS] OpenDataStorageByCurrentProcess pid=%lu -> qlaunch RomFS (%lu B) OK!\n",
            static_cast<unsigned long>(m_process_id), static_cast<unsigned long>(g_embedded_qlaunch_romfs_size));
        (void)svc::OutputDebugString(msg, std::strlen(msg));
        R_SUCCEED();
    }

    namespace {

        constexpr bool IsPlatformConfigDataId(u64 id) {
            return id == 0x010000000000081FULL ||
                   id == 0x0100000000000820ULL ||
                   id == 0x0100000000000821ULL ||
                   id == 0x0100000000000824ULL ||
                   id == 0x0100000000000829ULL ||
                   id == 0x0100000000000831ULL;
        }

        Result OpenEmbeddedStorageSlice(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IStorage>> &out, const u8 *data, u64 size, const char *log_msg) {
            auto mem_storage = fs::AllocateShared<fs::MemoryStorage>(const_cast<u8 *>(data), static_cast<s64>(size));
            R_UNLESS(mem_storage != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());

            auto sf_storage = impl::FileSystemObjectFactory::CreateSharedEmplaced<fssrv::sf::IStorage, impl::StorageInterfaceAdapter>(std::move(mem_storage));
            R_UNLESS(sf_storage != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());

            *out = std::move(sf_storage);
            (void)svc::OutputDebugString(log_msg, std::strlen(log_msg));
            R_SUCCEED();
        }

        Result TryOpenEmbeddedSystemDataStorage(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IStorage>> &out, u64 id, bool *out_matched) {
            *out_matched = true;
            if (IsPlatformConfigDataId(id)) {
                R_RETURN(OpenEmbeddedStorageSlice(out, g_embedded_pfcfg_sm8250_romfs_data, g_embedded_pfcfg_sm8250_romfs_size, "[FS] Provided SM8250 PlatformConfig (081F) RomFS OK!\n"));
            }
            if (id == 0x010000000000080AULL) {
                R_RETURN(OpenEmbeddedStorageSlice(out, g_embedded_sysdata_080a_romfs_data, g_embedded_sysdata_080a_romfs_size, "[FS] Provided 080A (AvatarImage) RomFS OK!\n"));
            }
            if (id == 0x010000000000080BULL) {
                R_RETURN(OpenEmbeddedStorageSlice(out, g_embedded_sysdata_080b_romfs_data, g_embedded_sysdata_080b_romfs_size, "[FS] Provided 080B (LocalNews) RomFS OK!\n"));
            }
            if (id == 0x010000000000080CULL) {
                R_RETURN(OpenEmbeddedStorageSlice(out, g_embedded_sysdata_080c_romfs_data, g_embedded_sysdata_080c_romfs_size, "[FS] Provided 080C (Eula) RomFS OK!\n"));
            }
            if (id == 0x010000000000080EULL) {
                R_RETURN(OpenEmbeddedStorageSlice(out, g_embedded_timezone_080e_romfs_data, g_embedded_timezone_080e_romfs_size, "[FS] Provided 080E (TimeZone) RomFS OK!\n"));
            }
            if (id == 0x010000000000081EULL) {
                R_RETURN(OpenEmbeddedStorageSlice(out, g_embedded_sysdata_081e_romfs_data, g_embedded_sysdata_081e_romfs_size, "[FS] Provided 081E (OceanShared) RomFS OK!\n"));
            }
            if (id >= 0x0100000000000800ULL && id <= 0x0100000000000831ULL) {
                R_RETURN(OpenEmbeddedStorageSlice(out, g_embedded_settings_0818_romfs_data, g_embedded_settings_0818_romfs_size, "[FS] Provided Settings/0818 fallback RomFS OK!\n"));
            }
            *out_matched = false;
            R_SUCCEED();
        }

    }

    Result FileSystemProxyImpl::OpenDataStorageByProgramId(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IStorage>> out, ncm::ProgramId program_id) {
        char msg[120];
        util::SNPrintf(msg, sizeof(msg), "[FS] OpenDataStorageByProgramId(0x%016lx)\n", program_id.value);
        (void)svc::OutputDebugString(msg, std::strlen(msg));

        bool matched = false;
        R_TRY(TryOpenEmbeddedSystemDataStorage(out, program_id.value, std::addressof(matched)));
        if (matched) {
            R_SUCCEED();
        } else if (program_id.value == 0x0100000000001000ULL) {
            R_TRY(OpenEmbeddedQlaunchStorage(out));
            (void)svc::OutputDebugString("[FS] Provided qlaunch (1000) RomFS by ProgramId OK!\n", 51);
            R_SUCCEED();
        }

        AMS_UNUSED(out, program_id);
        R_THROW(fs::ResultNotImplemented());
    }

    Result FileSystemProxyImpl::OpenDataStorageByDataId(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IStorage>> out, ncm::DataId data_id, u8 storage_id) {
        char msg[120];
        util::SNPrintf(msg, sizeof(msg), "[FS] OpenDataStorageByDataId(0x%016lx, storage=%u)\n", data_id.value, static_cast<unsigned>(storage_id));
        (void)svc::OutputDebugString(msg, std::strlen(msg));

        bool matched = false;
        R_TRY(TryOpenEmbeddedSystemDataStorage(out, data_id.value, std::addressof(matched)));
        if (matched) {
            R_SUCCEED();
        }

        (void)svc::OutputDebugString("[FS] OpenDataStorageByDataId -> TargetNotFound\n", 47);
        AMS_UNUSED(out);
        R_THROW(fs::ResultTargetNotFound());
    }

    Result FileSystemProxyImpl::OpenPatchDataStorageByCurrentProcess(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IStorage>> out) {
        AMS_UNUSED(out);
        R_THROW(fs::ResultTargetNotFound());
    }

    Result FileSystemProxyImpl::OpenDataFileSystemWithProgramIndex(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IFileSystem>> out, u8 index) {
        AMS_UNUSED(out, index);
        R_THROW(fs::ResultNotImplemented());
    }

    Result FileSystemProxyImpl::OpenDataStorageWithProgramIndex(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IStorage>> out, u8 index) {
        if (index == 0) {
            R_TRY(OpenEmbeddedQlaunchStorage(out));
            (void)svc::OutputDebugString("[FS] OpenDataStorageWithProgramIndex(0) -> qlaunch RomFS OK!\n", 59);
            R_SUCCEED();
        }
        R_THROW(fs::ResultNotImplemented());
    }

    Result FileSystemProxyImpl::OpenDataStorageByPathObsolete(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IStorage>> out, const fssrv::sf::FspPath &path, u32 type) {
        AMS_UNUSED(out, path, type);
        R_THROW(fs::ResultPathNotFound());
    }

    Result FileSystemProxyImpl::OpenDataStorageByPath(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IStorage>> out, const fssrv::sf::FspPath &path, fs::ContentAttributes attr, u32 type) {
        AMS_UNUSED(out, path, attr, type);
        R_THROW(fs::ResultPathNotFound());
    }

    Result FileSystemProxyImpl::OpenDeviceOperator(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IDeviceOperator>> out) {
        (void)svc::OutputDebugString("[FS] OpenDeviceOperator()\n", 26);
        auto sf_op = impl::FileSystemObjectFactory::CreateSharedEmplaced<fssrv::sf::IDeviceOperator, DummyDeviceOperator>();
        R_UNLESS(sf_op != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());
        *out = std::move(sf_op);
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::OpenSdCardDetectionEventNotifier(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IEventNotifier>> out) {
        (void)svc::OutputDebugString("[FS] OpenSdCardDetectionEventNotifier()\n", 39);
        auto sf_notifier = impl::FileSystemObjectFactory::CreateSharedEmplaced<fssrv::sf::IEventNotifier, DummyEventNotifier>();
        R_UNLESS(sf_notifier != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());
        *out = std::move(sf_notifier);
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::OpenGameCardDetectionEventNotifier(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IEventNotifier>> out) {
        (void)svc::OutputDebugString("[FS] OpenGameCardDetectionEventNotifier()\n", 41);
        auto sf_notifier = impl::FileSystemObjectFactory::CreateSharedEmplaced<fssrv::sf::IEventNotifier, DummyEventNotifier>();
        R_UNLESS(sf_notifier != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());
        *out = std::move(sf_notifier);
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::OpenSystemDataUpdateEventNotifier(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IEventNotifier>> out) {
        (void)svc::OutputDebugString("[FS] OpenSystemDataUpdateEventNotifier()\n", 40);
        auto sf_notifier = impl::FileSystemObjectFactory::CreateSharedEmplaced<fssrv::sf::IEventNotifier, DummyEventNotifier>();
        R_UNLESS(sf_notifier != nullptr, fs::ResultAllocationMemoryFailedInFileSystemProxyImplA());
        *out = std::move(sf_notifier);
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::NotifySystemDataUpdateEvent() {
        R_SUCCEED();
    }

    /* ... */

    Result FileSystemProxyImpl::SetCurrentPosixTime(s64 posix_time) {
        AMS_UNUSED(posix_time);
        R_SUCCEED();
    }

    /* ... */

    Result FileSystemProxyImpl::GetRightsId(ams::sf::Out<fs::RightsId> out, ncm::ProgramId program_id, ncm::StorageId storage_id) {
        AMS_UNUSED(out, program_id, storage_id);
        R_THROW(fs::ResultTargetNotFound());
    }

    Result FileSystemProxyImpl::RegisterExternalKey(const fs::RightsId &rights_id, const spl::AccessKey &access_key) {
        AMS_UNUSED(rights_id, access_key);
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::UnregisterAllExternalKey() {
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::GetProgramId(ams::sf::Out<ncm::ProgramId> out_program_id, const fssrv::sf::FspPath &path, fs::ContentAttributes attr) {
        AMS_UNUSED(out_program_id, path, attr);
        R_THROW(fs::ResultTargetNotFound());
    }

    Result FileSystemProxyImpl::GetRightsIdByPath(ams::sf::Out<fs::RightsId> out, const fssrv::sf::FspPath &path) {
        AMS_UNUSED(out, path);
        R_THROW(fs::ResultTargetNotFound());
    }

    Result FileSystemProxyImpl::GetRightsIdAndKeyGenerationByPathObsolete(ams::sf::Out<fs::RightsId> out, ams::sf::Out<u8> out_key_generation, const fssrv::sf::FspPath &path) {
        AMS_UNUSED(out, out_key_generation, path);
        R_THROW(fs::ResultTargetNotFound());
    }

    Result FileSystemProxyImpl::GetRightsIdAndKeyGenerationByPath(ams::sf::Out<fs::RightsId> out, ams::sf::Out<u8> out_key_generation, const fssrv::sf::FspPath &path, fs::ContentAttributes attr) {
        AMS_UNUSED(out, out_key_generation, path, attr);
        R_THROW(fs::ResultTargetNotFound());
    }

    Result FileSystemProxyImpl::SetCurrentPosixTimeWithTimeDifference(s64 posix_time, s32 time_difference) {
        AMS_UNUSED(posix_time, time_difference);
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::GetFreeSpaceSizeForSaveData(ams::sf::Out<s64> out, u8 space_id) {
        AMS_UNUSED(space_id);
        *out = 1024ULL * 1024 * 1024;
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::VerifySaveDataFileSystemBySaveDataSpaceId() {
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::CorruptSaveDataFileSystemBySaveDataSpaceId() {
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::QuerySaveDataInternalStorageTotalSize() {
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::GetSaveDataCommitId() {
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::UnregisterExternalKey(const fs::RightsId &rights_id) {
        AMS_UNUSED(rights_id);
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::SetSdCardEncryptionSeed(const fs::EncryptionSeed &seed) {
        AMS_UNUSED(seed);
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::SetSdCardAccessibility(bool accessible) {
        AMS_UNUSED(accessible);
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::IsSdCardAccessible(ams::sf::Out<bool> out) {
        *out = true;
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::IsSignedSystemPartitionOnSdCardValid(ams::sf::Out<bool> out) {
        *out = true;
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::OpenAccessFailureDetectionEventNotifier() {
        (void)svc::OutputDebugString("[FS] OpenAccessFailureDetectionEventNotifier()\n", 48);
        R_SUCCEED();
    }

    /* ... */

    Result FileSystemProxyImpl::GetAndClearErrorInfo(ams::sf::Out<fs::FileSystemProxyErrorInfo> out) {
        AMS_UNUSED(out);
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::RegisterProgramIndexMapInfo(const ams::sf::InBuffer &buffer, s32 count) {
        AMS_UNUSED(buffer, count);
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::SetBisRootForHost(u32 id, const fssrv::sf::FspPath &path) {
        AMS_UNUSED(id, path);
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::SetSaveDataSize(s64 size, s64 journal_size) {
        AMS_UNUSED(size, journal_size);
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::SetSaveDataRootPath(const fssrv::sf::FspPath &path) {
        AMS_UNUSED(path);
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::DisableAutoSaveDataCreation() {
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::SetGlobalAccessLogMode(u32 mode) {
        AMS_UNUSED(mode);
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::GetGlobalAccessLogMode(ams::sf::Out<u32> out) {
        *out = 0;
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::OutputAccessLogToSdCard(const ams::sf::InBuffer &buf) {
        AMS_UNUSED(buf);
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::RegisterUpdatePartition() {
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::OpenRegisteredUpdatePartition(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IFileSystem>> out) {
        AMS_UNUSED(out);
        R_THROW(fs::ResultTargetNotFound());
    }

    Result FileSystemProxyImpl::GetAndClearMemoryReportInfo(ams::sf::Out<fs::MemoryReportInfo> out) {
        AMS_UNUSED(out);
        R_SUCCEED();
    }

    /* ... */

    Result FileSystemProxyImpl::GetProgramIndexForAccessLog(ams::sf::Out<u32> out_idx, ams::sf::Out<u32> out_count) {
        *out_idx = 0;
        *out_count = 0;
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::GetFsStackUsage(ams::sf::Out<u32> out, u32 type) {
        AMS_UNUSED(type);
        *out = 0;
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::UnsetSaveDataRootPath() {
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::OutputMultiProgramTagAccessLog() {
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::FlushAccessLogOnSdCard() {
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::OutputApplicationInfoAccessLog() {
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::RegisterDebugConfiguration(u32 key, s64 value) {
        AMS_UNUSED(key, value);
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::UnregisterDebugConfiguration(u32 key) {
        AMS_UNUSED(key);
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::OverrideSaveDataTransferTokenSignVerificationKey(const ams::sf::InBuffer &buf) {
        AMS_UNUSED(buf);
        R_SUCCEED();
    }

    Result FileSystemProxyImpl::CorruptSaveDataFileSystemByOffset(u8 space_id, u64 save_data_id, s64 offset) {
        AMS_UNUSED(space_id, save_data_id, offset);
        R_SUCCEED();
    }

    /* ... */

    #pragma GCC diagnostic pop

    Result FileSystemProxyImpl::OpenCodeFileSystemDeprecated(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IFileSystem>> out_fs, const fssrv::sf::Path &path, ncm::ProgramId program_id) {
        AMS_UNUSED(path);
        ams::sf::OutBuffer dummy_verif(static_cast<void *>(nullptr), 0);
        return this->OpenCodeFileSystem(out_fs, dummy_verif, fs::ContentAttributes_None, program_id, ncm::StorageId::None);
    }

    Result FileSystemProxyImpl::OpenCodeFileSystemDeprecated2(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IFileSystem>> out_fs, ams::sf::Out<fs::CodeVerificationData> out_verif, const fssrv::sf::Path &path, ncm::ProgramId program_id) {
        AMS_UNUSED(path);
        ams::sf::OutBuffer verif_buf(out_verif.GetPointer(), sizeof(fs::CodeVerificationData));
        return this->OpenCodeFileSystem(out_fs, verif_buf, fs::ContentAttributes_None, program_id, ncm::StorageId::None);
    }

    Result FileSystemProxyImpl::OpenCodeFileSystemDeprecated3(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IFileSystem>> out_fs, ams::sf::Out<fs::CodeVerificationData> out_verif, const fssrv::sf::Path &path, fs::ContentAttributes attr, ncm::ProgramId program_id) {
        AMS_UNUSED(path);
        ams::sf::OutBuffer verif_buf(out_verif.GetPointer(), sizeof(fs::CodeVerificationData));
        return this->OpenCodeFileSystem(out_fs, verif_buf, attr, program_id, ncm::StorageId::None);
    }

    Result FileSystemProxyImpl::OpenCodeFileSystemDeprecated4(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IFileSystem>> out_fs, const ams::sf::OutBuffer &out_verif, const fssrv::sf::Path &path, fs::ContentAttributes attr, ncm::ProgramId program_id) {
        AMS_UNUSED(path);
        return this->OpenCodeFileSystem(out_fs, out_verif, attr, program_id, ncm::StorageId::None);
    }

    Result FileSystemProxyImpl::OpenCodeFileSystem(ams::sf::Out<ams::sf::SharedPointer<fssrv::sf::IFileSystem>> out_fs, const ams::sf::OutBuffer &out_verif, fs::ContentAttributes attr, ncm::ProgramId program_id, ncm::StorageId storage_id) {
        AMS_UNUSED(out_fs, out_verif, attr, storage_id);
        char dbg_m[128];
        util::SNPrintf(dbg_m, sizeof(dbg_m), "[FS] OpenCodeFileSystem(0x%016lx)\n", program_id.value);
        (void)svc::OutputDebugString(dbg_m, std::strlen(dbg_m));
        R_THROW(fs::ResultTargetNotFound());
    }

    Result FileSystemProxyImpl::IsArchivedProgram(ams::sf::Out<bool> out, u64 process_id) {
        AMS_UNUSED(process_id);
        *out = false;
        R_SUCCEED();
    }

}
