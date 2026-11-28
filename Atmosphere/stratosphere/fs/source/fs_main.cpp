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
#include "ufs_driver.hpp"
#include <stratosphere/lr/lr_location_resolver_manager_impl.hpp>
#include <stratosphere/ncm/ncm_i_content_manager.hpp>
#include <stratosphere/ncm/ncm_i_content_storage.hpp>
#include <stratosphere/ncm/ncm_i_content_meta_database.hpp>

namespace ams {

    namespace {

        struct LocationResolverServerOptions {
            static constexpr size_t PointerBufferSize   = 0x400;
            static constexpr size_t MaxDomains          = 0;
            static constexpr size_t MaxDomainObjects    = 0;
            static constexpr bool CanDeferInvokeRequest = false;
            static constexpr bool CanManageMitmServers  = false;
        };

        constexpr inline size_t LocationResolverNumServers      = 1;
        constexpr inline size_t LocationResolverManagerSessions = 16;
        constexpr inline size_t LocationResolverExtraSessions   = 16;
        constexpr inline size_t LocationResolverMaxSessions     = LocationResolverManagerSessions + LocationResolverExtraSessions;

        constexpr inline sm::ServiceName LocationResolverServiceName = sm::ServiceName::Encode("lr");

        class LocationResolverServerManager : public sf::hipc::ServerManager<LocationResolverNumServers, LocationResolverServerOptions, LocationResolverMaxSessions> {
            private:
                using ServiceImpl = lr::LocationResolverManagerImpl;
            private:
                os::ThreadType m_thread;
                sf::SharedPointer<lr::ILocationResolverManager> m_manager;
            private:
                static void ThreadFunction(void *_this) {
                    reinterpret_cast<LocationResolverServerManager *>(_this)->LoopProcess();
                }
            public:
                LocationResolverServerManager(sf::SharedPointer<lr::ILocationResolverManager> manager) : m_manager(manager) { /* ... */ }

                ams::Result Initialize() {
                    R_RETURN(this->RegisterObjectForServer(m_manager, LocationResolverServiceName, LocationResolverManagerSessions));
                }

                ams::Result StartThreads() {
                    alignas(os::ThreadStackAlignment) static u8 s_lr_thread_stack[0x4000];
                    R_TRY(os::CreateThread(std::addressof(m_thread), ThreadFunction, this, s_lr_thread_stack, sizeof(s_lr_thread_stack), AMS_GET_SYSTEM_THREAD_PRIORITY(fs, Main)));
                    os::SetThreadNamePointer(std::addressof(m_thread), "fs.LocationResolver");
                    os::StartThread(std::addressof(m_thread));
                    R_SUCCEED();
                }
        };

        sf::UnmanagedServiceObject<lr::ILocationResolverManager, lr::LocationResolverManagerImpl> g_lr_manager_service_object;
        LocationResolverServerManager g_lr_server_manager(g_lr_manager_service_object.GetShared());

        /* Mock NCM Services for SM8250 */
        class MockContentStorageImpl {
            public:
                Result GeneratePlaceHolderId(sf::Out<ncm::PlaceHolderId> out) {
                    *out = {};
                    R_SUCCEED();
                }
                Result CreatePlaceHolder_AtmosphereAlignmentFix(ncm::ContentId content_id, ncm::PlaceHolderId placeholder_id, s64 size) {
                    AMS_UNUSED(content_id, placeholder_id, size);
                    R_SUCCEED();
                }
                Result CreatePlaceHolder(ncm::PlaceHolderId placeholder_id, ncm::ContentId content_id, s64 size) {
                    AMS_UNUSED(placeholder_id, content_id, size);
                    R_SUCCEED();
                }
                Result DeletePlaceHolder(ncm::PlaceHolderId placeholder_id) {
                    AMS_UNUSED(placeholder_id);
                    R_SUCCEED();
                }
                Result HasPlaceHolder(sf::Out<bool> out, ncm::PlaceHolderId placeholder_id) {
                    AMS_UNUSED(placeholder_id);
                    *out = false;
                    R_SUCCEED();
                }
                Result WritePlaceHolder(ncm::PlaceHolderId placeholder_id, s64 offset, const sf::InBuffer &data) {
                    AMS_UNUSED(placeholder_id, offset, data);
                    R_SUCCEED();
                }
                Result Register_AtmosphereAlignmentFix(ncm::ContentId content_id, ncm::PlaceHolderId placeholder_id) {
                    AMS_UNUSED(content_id, placeholder_id);
                    R_SUCCEED();
                }
                Result Register(ncm::PlaceHolderId placeholder_id, ncm::ContentId content_id) {
                    AMS_UNUSED(placeholder_id, content_id);
                    R_SUCCEED();
                }
                Result Delete(ncm::ContentId content_id) {
                    AMS_UNUSED(content_id);
                    R_SUCCEED();
                }
                Result Has(sf::Out<bool> out, ncm::ContentId content_id) {
                    AMS_UNUSED(content_id);
                    *out = false;
                    R_SUCCEED();
                }
                Result GetPath(sf::Out<ncm::Path> out, ncm::ContentId content_id) {
                    AMS_UNUSED(content_id);
                    std::memset(out.GetPointer(), 0, sizeof(ncm::Path));
                    R_SUCCEED();
                }
                Result GetPlaceHolderPath(sf::Out<ncm::Path> out, ncm::PlaceHolderId placeholder_id) {
                    AMS_UNUSED(placeholder_id);
                    std::memset(out.GetPointer(), 0, sizeof(ncm::Path));
                    R_SUCCEED();
                }
                Result CleanupAllPlaceHolder() {
                    R_SUCCEED();
                }
                Result ListPlaceHolder(sf::Out<s32> out_count, const sf::OutArray<ncm::PlaceHolderId> &out_buf) {
                    AMS_UNUSED(out_buf);
                    *out_count = 0;
                    R_SUCCEED();
                }
                Result GetContentCount(sf::Out<s32> out_count) {
                    *out_count = 0;
                    R_SUCCEED();
                }
                Result ListContentId(sf::Out<s32> out_count, const sf::OutArray<ncm::ContentId> &out_buf, s32 start_offset) {
                    AMS_UNUSED(out_buf, start_offset);
                    *out_count = 0;
                    R_SUCCEED();
                }
                Result GetSizeFromContentId(sf::Out<s64> out_size, ncm::ContentId content_id) {
                    AMS_UNUSED(content_id);
                    *out_size = 0;
                    R_SUCCEED();
                }
                Result DisableForcibly() {
                    R_SUCCEED();
                }
                Result RevertToPlaceHolder_AtmosphereAlignmentFix(ncm::ContentId old_content_id, ncm::ContentId new_content_id, ncm::PlaceHolderId placeholder_id) {
                    AMS_UNUSED(old_content_id, new_content_id, placeholder_id);
                    R_SUCCEED();
                }
                Result RevertToPlaceHolder(ncm::PlaceHolderId placeholder_id, ncm::ContentId old_content_id, ncm::ContentId new_content_id) {
                    AMS_UNUSED(placeholder_id, old_content_id, new_content_id);
                    R_SUCCEED();
                }
                Result SetPlaceHolderSize(ncm::PlaceHolderId placeholder_id, s64 size) {
                    AMS_UNUSED(placeholder_id, size);
                    R_SUCCEED();
                }
                Result ReadContentIdFile(const sf::OutBuffer &buf, ncm::ContentId content_id, s64 offset) {
                    AMS_UNUSED(buf, content_id, offset);
                    R_THROW(ncm::ResultContentNotFound());
                }
                Result GetRightsIdFromPlaceHolderIdDeprecated(sf::Out<ams::fs::RightsId> out_rights_id, ncm::PlaceHolderId placeholder_id) {
                    AMS_UNUSED(out_rights_id, placeholder_id);
                    R_THROW(ncm::ResultPlaceHolderNotFound());
                }
                Result GetRightsIdFromPlaceHolderIdDeprecated2(sf::Out<ncm::RightsId> out_rights_id, ncm::PlaceHolderId placeholder_id) {
                    AMS_UNUSED(out_rights_id, placeholder_id);
                    R_THROW(ncm::ResultPlaceHolderNotFound());
                }
                Result GetRightsIdFromPlaceHolderId(sf::Out<ncm::RightsId> out_rights_id, ncm::PlaceHolderId placeholder_id, fs::ContentAttributes attr) {
                    AMS_UNUSED(out_rights_id, placeholder_id, attr);
                    R_THROW(ncm::ResultPlaceHolderNotFound());
                }
                Result GetRightsIdFromContentIdDeprecated(sf::Out<ams::fs::RightsId> out_rights_id, ncm::ContentId content_id) {
                    AMS_UNUSED(out_rights_id, content_id);
                    R_THROW(ncm::ResultContentNotFound());
                }
                Result GetRightsIdFromContentIdDeprecated2(sf::Out<ncm::RightsId> out_rights_id, ncm::ContentId content_id) {
                    AMS_UNUSED(out_rights_id, content_id);
                    R_THROW(ncm::ResultContentNotFound());
                }
                Result GetRightsIdFromContentId(sf::Out<ncm::RightsId> out_rights_id, ncm::ContentId content_id, fs::ContentAttributes attr) {
                    AMS_UNUSED(out_rights_id, content_id, attr);
                    R_THROW(ncm::ResultContentNotFound());
                }
                Result WriteContentForDebug(ncm::ContentId content_id, s64 offset, const sf::InBuffer &data) {
                    AMS_UNUSED(content_id, offset, data);
                    R_SUCCEED();
                }
                Result GetFreeSpaceSize(sf::Out<s64> out_size) {
                    *out_size = 10LL * 1024 * 1024 * 1024;
                    R_SUCCEED();
                }
                Result GetTotalSpaceSize(sf::Out<s64> out_size) {
                    *out_size = 10LL * 1024 * 1024 * 1024;
                    R_SUCCEED();
                }
                Result FlushPlaceHolder() {
                    R_SUCCEED();
                }
                Result GetSizeFromPlaceHolderId(sf::Out<s64> out, ncm::PlaceHolderId placeholder_id) {
                    AMS_UNUSED(placeholder_id);
                    *out = 0;
                    R_SUCCEED();
                }
                Result RepairInvalidFileAttribute() {
                    R_SUCCEED();
                }
                Result GetRightsIdFromPlaceHolderIdWithCacheDeprecated(sf::Out<ncm::RightsId> out_rights_id, ncm::ContentId cache_content_id, ncm::PlaceHolderId placeholder_id) {
                    AMS_UNUSED(out_rights_id, cache_content_id, placeholder_id);
                    R_THROW(ncm::ResultPlaceHolderNotFound());
                }
                Result GetRightsIdFromPlaceHolderIdWithCache(sf::Out<ncm::RightsId> out_rights_id, ncm::PlaceHolderId placeholder_id, ncm::ContentId cache_content_id, fs::ContentAttributes attr) {
                    AMS_UNUSED(out_rights_id, placeholder_id, cache_content_id, attr);
                    R_THROW(ncm::ResultPlaceHolderNotFound());
                }
                Result RegisterPath(const ncm::ContentId &content_id, const ncm::Path &path) {
                    AMS_UNUSED(content_id, path);
                    R_SUCCEED();
                }
                Result ClearRegisteredPath() {
                    R_SUCCEED();
                }
                Result GetProgramId(sf::Out<ncm::ProgramId> out, ncm::ContentId content_id, fs::ContentAttributes attr) {
                    AMS_UNUSED(content_id, attr);
                    *out = {};
                    R_THROW(ncm::ResultContentNotFound());
                }
        };
        static_assert(ncm::IsIContentStorage<MockContentStorageImpl>);

        class MockContentMetaDatabaseImpl {
            public:
                Result Set(const ncm::ContentMetaKey &key, const sf::InBuffer &value) {
                    AMS_UNUSED(key, value);
                    R_SUCCEED();
                }
                Result Get(sf::Out<u64> out_size, const ncm::ContentMetaKey &key, const sf::OutBuffer &out_value) {
                    AMS_UNUSED(key, out_value);
                    *out_size = 0;
                    R_THROW(ncm::ResultContentMetaNotFound());
                }
                Result Remove(const ncm::ContentMetaKey &key) {
                    AMS_UNUSED(key);
                    R_SUCCEED();
                }
                Result GetContentIdByType(sf::Out<ncm::ContentId> out_content_id, const ncm::ContentMetaKey &key, ncm::ContentType type) {
                    AMS_UNUSED(out_content_id, key, type);
                    R_THROW(ncm::ResultContentNotFound());
                }
                Result ListContentInfo(sf::Out<s32> out_entries_written, const sf::OutArray<ncm::ContentInfo> &out_info, const ncm::ContentMetaKey &key, s32 offset) {
                    AMS_UNUSED(out_info, key, offset);
                    *out_entries_written = 0;
                    R_SUCCEED();
                }
                Result List(sf::Out<s32> out_entries_total, sf::Out<s32> out_entries_written, const sf::OutArray<ncm::ContentMetaKey> &out_info, ncm::ContentMetaType meta_type, ncm::ApplicationId application_id, u64 min, u64 max, ncm::ContentInstallType install_type) {
                    AMS_UNUSED(out_info, meta_type, application_id, min, max, install_type);
                    *out_entries_total = 0;
                    *out_entries_written = 0;
                    R_SUCCEED();
                }
                Result GetLatestContentMetaKey(sf::Out<ncm::ContentMetaKey> out_key, u64 id) {
                    AMS_UNUSED(out_key, id);
                    R_THROW(ncm::ResultContentMetaNotFound());
                }
                Result ListApplication(sf::Out<s32> out_entries_total, sf::Out<s32> out_entries_written, const sf::OutArray<ncm::ApplicationContentMetaKey> &out_keys, ncm::ContentMetaType meta_type) {
                    AMS_UNUSED(out_keys, meta_type);
                    *out_entries_total = 0;
                    *out_entries_written = 0;
                    R_SUCCEED();
                }
                Result Has(sf::Out<bool> out, const ncm::ContentMetaKey &key) {
                    AMS_UNUSED(key);
                    *out = false;
                    R_SUCCEED();
                }
                Result HasAll(sf::Out<bool> out, const sf::InArray<ncm::ContentMetaKey> &keys) {
                    AMS_UNUSED(keys);
                    *out = false;
                    R_SUCCEED();
                }
                Result GetSize(sf::Out<u64> out_size, const ncm::ContentMetaKey &key) {
                    AMS_UNUSED(key);
                    *out_size = 0;
                    R_SUCCEED();
                }
                Result GetRequiredSystemVersion(sf::Out<u32> out_version, const ncm::ContentMetaKey &key) {
                    AMS_UNUSED(key);
                    *out_version = 0;
                    R_SUCCEED();
                }
                Result GetPatchContentMetaId(sf::Out<u64> out_patch_id, const ncm::ContentMetaKey &key) {
                    AMS_UNUSED(key);
                    *out_patch_id = 0;
                    R_THROW(ncm::ResultContentMetaNotFound());
                }
                Result DisableForcibly() {
                    R_SUCCEED();
                }
                Result LookupOrphanContent(const sf::OutArray<bool> &out_orphaned, const sf::InArray<ncm::ContentId> &content_ids) {
                    AMS_UNUSED(out_orphaned, content_ids);
                    R_SUCCEED();
                }
                Result Commit() {
                    R_SUCCEED();
                }
                Result HasContent(sf::Out<bool> out, const ncm::ContentMetaKey &key, const ncm::ContentId &content_id) {
                    AMS_UNUSED(key, content_id);
                    *out = false;
                    R_SUCCEED();
                }
                Result ListContentMetaInfo(sf::Out<s32> out_entries_written, const sf::OutArray<ncm::ContentMetaInfo> &out_meta_info, const ncm::ContentMetaKey &key, s32 offset) {
                    AMS_UNUSED(out_meta_info, key, offset);
                    *out_entries_written = 0;
                    R_SUCCEED();
                }
                Result GetAttributes(sf::Out<u8> out_attributes, const ncm::ContentMetaKey &key) {
                    AMS_UNUSED(key);
                    *out_attributes = 0;
                    R_SUCCEED();
                }
                Result GetRequiredApplicationVersion(sf::Out<u32> out_version, const ncm::ContentMetaKey &key) {
                    AMS_UNUSED(key);
                    *out_version = 0;
                    R_SUCCEED();
                }
                Result GetContentIdByTypeAndIdOffset(sf::Out<ncm::ContentId> out_content_id, const ncm::ContentMetaKey &key, ncm::ContentType type, u8 id_offset) {
                    AMS_UNUSED(out_content_id, key, type, id_offset);
                    R_THROW(ncm::ResultContentNotFound());
                }
                Result GetCount(sf::Out<u32> out_count) {
                    *out_count = 0;
                    R_SUCCEED();
                }
                Result GetOwnerApplicationId(sf::Out<ncm::ApplicationId> out_id, const ncm::ContentMetaKey &key) {
                    AMS_UNUSED(out_id, key);
                    R_THROW(ncm::ResultContentMetaNotFound());
                }
                Result GetContentAccessibilities(sf::Out<u8> out, const ncm::ContentMetaKey &key) {
                    AMS_UNUSED(key);
                    *out = 0;
                    R_SUCCEED();
                }
                Result GetContentInfoByType(sf::Out<ncm::ContentInfo> out_content_info, const ncm::ContentMetaKey &key, ncm::ContentType type) {
                    AMS_UNUSED(out_content_info, key, type);
                    R_THROW(ncm::ResultContentNotFound());
                }
                Result GetContentInfoByTypeAndIdOffset(sf::Out<ncm::ContentInfo> out_content_info, const ncm::ContentMetaKey &key, ncm::ContentType type, u8 id_offset) {
                    AMS_UNUSED(out_content_info, key, type, id_offset);
                    R_THROW(ncm::ResultContentNotFound());
                }
                Result GetPlatform(sf::Out<ncm::ContentMetaPlatform> out, const ncm::ContentMetaKey &key) {
                    AMS_UNUSED(key);
                    *out = ncm::ContentMetaPlatform::Nx;
                    R_SUCCEED();
                }
                Result HasAttributes(sf::Out<u8> out, u8 attr_mask) {
                    AMS_UNUSED(attr_mask);
                    *out = 0;
                    R_SUCCEED();
                }
        };
        static_assert(ncm::IsIContentMetaDatabase<MockContentMetaDatabaseImpl>);

        sf::UnmanagedServiceObject<ncm::IContentStorage, MockContentStorageImpl> g_ncm_content_storage_service_object;
        sf::UnmanagedServiceObject<ncm::IContentMetaDatabase, MockContentMetaDatabaseImpl> g_ncm_content_meta_database_service_object;

        class MockContentManagerImpl {
            public:
                Result CreateContentStorage(ncm::StorageId storage_id) {
                    AMS_UNUSED(storage_id);
                    R_SUCCEED();
                }

                Result CreateContentMetaDatabase(ncm::StorageId storage_id) {
                    AMS_UNUSED(storage_id);
                    R_SUCCEED();
                }

                Result VerifyContentStorage(ncm::StorageId storage_id) {
                    AMS_UNUSED(storage_id);
                    R_SUCCEED();
                }

                Result VerifyContentMetaDatabase(ncm::StorageId storage_id) {
                    AMS_UNUSED(storage_id);
                    R_SUCCEED();
                }

                Result OpenContentStorage(sf::Out<sf::SharedPointer<ncm::IContentStorage>> out, ncm::StorageId storage_id) {
                    AMS_UNUSED(storage_id);
                    out.SetValue(g_ncm_content_storage_service_object.GetShared());
                    R_SUCCEED();
                }

                Result OpenContentMetaDatabase(sf::Out<sf::SharedPointer<ncm::IContentMetaDatabase>> out, ncm::StorageId storage_id) {
                    AMS_UNUSED(storage_id);
                    out.SetValue(g_ncm_content_meta_database_service_object.GetShared());
                    R_SUCCEED();
                }

                Result CloseContentStorageForcibly(ncm::StorageId storage_id) {
                    AMS_UNUSED(storage_id);
                    R_SUCCEED();
                }

                Result CloseContentMetaDatabaseForcibly(ncm::StorageId storage_id) {
                    AMS_UNUSED(storage_id);
                    R_SUCCEED();
                }

                Result CleanupContentMetaDatabase(ncm::StorageId storage_id) {
                    AMS_UNUSED(storage_id);
                    R_SUCCEED();
                }

                Result ActivateContentStorage(ncm::StorageId storage_id) {
                    AMS_UNUSED(storage_id);
                    R_SUCCEED();
                }

                Result InactivateContentStorage(ncm::StorageId storage_id) {
                    AMS_UNUSED(storage_id);
                    R_SUCCEED();
                }

                Result ActivateContentMetaDatabase(ncm::StorageId storage_id) {
                    AMS_UNUSED(storage_id);
                    R_SUCCEED();
                }

                Result InactivateContentMetaDatabase(ncm::StorageId storage_id) {
                    AMS_UNUSED(storage_id);
                    R_SUCCEED();
                }

                Result InvalidateRightsIdCache() {
                    R_SUCCEED();
                }

                Result GetMemoryReport(sf::Out<ncm::MemoryReport> out) {
                    std::memset(out.GetPointer(), 0, sizeof(ncm::MemoryReport));
                    R_SUCCEED();
                }

                Result ActivateFsContentStorage(fs::ContentStorageId fs_content_storage_id) {
                    AMS_UNUSED(fs_content_storage_id);
                    R_SUCCEED();
                }
        };
        static_assert(ncm::IsIContentManager<MockContentManagerImpl>);

        struct ContentManagerServerOptions {
            static constexpr size_t PointerBufferSize   = 0x800;
            static constexpr size_t MaxDomains          = 0;
            static constexpr size_t MaxDomainObjects    = 0;
            static constexpr bool CanDeferInvokeRequest = false;
            static constexpr bool CanManageMitmServers  = false;
        };

        constexpr inline size_t ContentManagerNumServers      = 1;
        constexpr inline size_t ContentManagerManagerSessions = 32;
        constexpr inline size_t ContentManagerExtraSessions   = 16;
        constexpr inline size_t ContentManagerMaxSessions     = ContentManagerManagerSessions + ContentManagerExtraSessions;

        constexpr inline sm::ServiceName ContentManagerServiceName = sm::ServiceName::Encode("ncm");

        class ContentManagerServerManager : public sf::hipc::ServerManager<ContentManagerNumServers, ContentManagerServerOptions, ContentManagerMaxSessions> {
            private:
                using ServiceImpl = MockContentManagerImpl;
            private:
                os::ThreadType m_thread;
                sf::SharedPointer<ncm::IContentManager> m_manager;
            private:
                static void ThreadFunction(void *_this) {
                    reinterpret_cast<ContentManagerServerManager *>(_this)->LoopProcess();
                }
            public:
                ContentManagerServerManager(sf::SharedPointer<ncm::IContentManager> manager) : m_manager(manager) { /* ... */ }

                ams::Result Initialize() {
                    R_RETURN(this->RegisterObjectForServer(m_manager, ContentManagerServiceName, ContentManagerManagerSessions));
                }

                ams::Result StartThreads() {
                    alignas(os::ThreadStackAlignment) static u8 s_ncm_thread_stack[0x4000];
                    R_TRY(os::CreateThread(std::addressof(m_thread), ThreadFunction, this, s_ncm_thread_stack, sizeof(s_ncm_thread_stack), AMS_GET_SYSTEM_THREAD_PRIORITY(fs, Main)));
                    os::SetThreadNamePointer(std::addressof(m_thread), "fs.ContentManager");
                    os::StartThread(std::addressof(m_thread));
                    R_SUCCEED();
                }
        };

        sf::UnmanagedServiceObject<ncm::IContentManager, MockContentManagerImpl> g_ncm_manager_service_object;
        ContentManagerServerManager g_ncm_server_manager(g_ncm_manager_service_object.GetShared());

    }

    namespace init {

        void InitializeSystemModule() {
            /* Initialize our UFS driver */
            fs::ufs::Initialize();

            /* Initialize services we need. */
            ::ams::svc::OutputDebugString("[SVC:FS] Connecting to SM (sm::Initialize)...\n", 45);
            R_ABORT_UNLESS(sm::Initialize());
            ::ams::svc::OutputDebugString("[SVC:FS] Connected to SM OK!\n", 29);

            /* Verify that we can sanely execute. */
            ams::CheckApiVersion();
        }

        void FinalizeSystemModule() { /* ... */ }

        void Startup() { /* ... */ }

    }

    void NORETURN Exit(int rc) {
        AMS_UNUSED(rc);
        AMS_ABORT("Exit called by immortal process");
    }

    void Main() {
        ::ams::svc::OutputDebugString("[SVC:FS] Initializing FileSystemProxy services...\n", 50);
        /* Initialize fssystem library for FS. */
        fssystem::InitializeForFileSystemProxy();

        /* Initialize lr's server and start thread. */
        ::ams::svc::OutputDebugString("[SVC:FS] Starting Location Resolver ('lr') server...\n", 53);
        R_ABORT_UNLESS(g_lr_server_manager.Initialize());
        R_ABORT_UNLESS(g_lr_server_manager.StartThreads());
        ::ams::svc::OutputDebugString("[SVC:FS] Location Resolver ('lr') server RUNNING!\n", 50);

        /* Initialize ncm's server and start thread. */
        ::ams::svc::OutputDebugString("[SVC:FS] Starting Content Manager ('ncm') server...\n", 52);
        R_ABORT_UNLESS(g_ncm_server_manager.Initialize());
        R_ABORT_UNLESS(g_ncm_server_manager.StartThreads());
        ::ams::svc::OutputDebugString("[SVC:FS] Content Manager ('ncm') server RUNNING!\n", 49);

        ::ams::svc::OutputDebugString("[SVC:FS] FileSystemProxy LoopProcess - Listening for IPC requests!\n", 69);
        fssrv::LoopProcess();
    }

}
