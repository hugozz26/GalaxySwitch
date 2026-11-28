/*
 * nvservices_ipc.hpp
 * INvDrvServices CMIF IPC Interface Definition
 * Horizon OS Port for Samsung Galaxy S20 FE 5G
 */

#pragma once
#include <stratosphere.hpp>

#define AMS_NVDRV_I_NVDRV_SERVICES_INTERFACE_INFO(C, H) \
    AMS_SF_METHOD_INFO(C, H,  0, Result, Open,                                   (sf::Out<u32> fd, sf::Out<u32> err, const sf::InNonSecureBuffer &device_path),                                             (fd, err, device_path)) \
    AMS_SF_METHOD_INFO(C, H,  1, Result, Ioctl,                                  (sf::Out<u32> err, u32 fd, u32 request, const sf::InNonSecureAutoSelectBuffer &in_buf, const sf::OutNonSecureAutoSelectBuffer &out_buf),       (err, fd, request, in_buf, out_buf)) \
    AMS_SF_METHOD_INFO(C, H,  2, Result, Close,                                  (sf::Out<u32> err, u32 fd),                                                                                                 (err, fd)) \
    AMS_SF_METHOD_INFO(C, H,  3, Result, Initialize,                             (sf::Out<u32> err, u32 transfermem_size, sf::CopyHandle &&process_h, sf::CopyHandle &&tmem_h),                                (err, transfermem_size, std::move(process_h), std::move(tmem_h))) \
    AMS_SF_METHOD_INFO(C, H,  4, Result, QueryEvent,                             (sf::Out<u32> err, sf::OutCopyHandle out_event, u32 fd, u32 event_id),                                                       (err, out_event, fd, event_id)) \
    AMS_SF_METHOD_INFO(C, H,  5, Result, MapSharedMem,                            (sf::Out<u32> err, u32 fd, u32 nvmap_handle, sf::CopyHandle &&tmem_h),                                                       (err, fd, nvmap_handle, std::move(tmem_h))) \
    AMS_SF_METHOD_INFO(C, H,  6, Result, GetStatus,                              (sf::Out<u32> status, sf::Out<u32> err),                                                                                    (status, err)) \
    AMS_SF_METHOD_INFO(C, H,  7, Result, SetAruidWithoutCheck,                    (sf::Out<u32> err, u64 aruid),                                                                                              (err, aruid)) \
    AMS_SF_METHOD_INFO(C, H,  8, Result, SetClientPID,                            (sf::Out<u32> err, const sf::ClientProcessId &client_pid, u64 aruid),                                                       (err, client_pid, aruid)) \
    AMS_SF_METHOD_INFO(C, H,  9, Result, DumpStatus,                              (),                                                                                                                         ()) \
    AMS_SF_METHOD_INFO(C, H, 10, Result, InitializeDevtools,                      (sf::Out<u32> err, u32 transfermem_size, sf::CopyHandle &&tmem_h),                                                         (err, transfermem_size, std::move(tmem_h))) \
    AMS_SF_METHOD_INFO(C, H, 11, Result, Ioctl2,                                 (sf::Out<u32> err, u32 fd, u32 request, const sf::InNonSecureAutoSelectBuffer &in_buf1, const sf::InNonSecureAutoSelectBuffer &in_buf2, const sf::OutNonSecureAutoSelectBuffer &out_buf), (err, fd, request, in_buf1, in_buf2, out_buf)) \
    AMS_SF_METHOD_INFO(C, H, 12, Result, Ioctl3,                                 (sf::Out<u32> err, u32 fd, u32 request, const sf::InNonSecureAutoSelectBuffer &in_buf, const sf::OutNonSecureAutoSelectBuffer &out_buf1, const sf::OutNonSecureAutoSelectBuffer &out_buf2), (err, fd, request, in_buf, out_buf1, out_buf2)) \
    AMS_SF_METHOD_INFO(C, H, 13, Result, SetGraphicsFirmwareMemoryMarginEnabled, (u64 margin),                                                                                                               (margin)) \
    AMS_SF_METHOD_INFO(C, H, 14, Result, SetGraphicsFirmwareMemoryMarginEnabled2,(u64 margin),                                                                                                               (margin))

AMS_SF_DEFINE_INTERFACE(ams::nvservices::impl, INvDrvServices, AMS_NVDRV_I_NVDRV_SERVICES_INTERFACE_INFO, 0x00000000)

namespace ams::nvservices {

    class Service {
        private:
            u32 m_session_id = 0;
        public:
            constexpr explicit Service(u32 session_id = 0) : m_session_id(session_id) { /* ... */ }

            void SetSessionId(u32 session_id) { m_session_id = session_id; }
            u32  GetSessionId() const { return m_session_id; }

            Result Open(sf::Out<u32> fd, sf::Out<u32> err, const sf::InNonSecureBuffer &device_path);
            Result Ioctl(sf::Out<u32> err, u32 fd, u32 request, const sf::InNonSecureAutoSelectBuffer &in_buf, const sf::OutNonSecureAutoSelectBuffer &out_buf);
            Result Close(sf::Out<u32> err, u32 fd);
            Result Initialize(sf::Out<u32> err, u32 transfermem_size, sf::CopyHandle &&process_h, sf::CopyHandle &&tmem_h);
            Result QueryEvent(sf::Out<u32> err, sf::OutCopyHandle out_event, u32 fd, u32 event_id);
            Result MapSharedMem(sf::Out<u32> err, u32 fd, u32 nvmap_handle, sf::CopyHandle &&tmem_h);
            Result GetStatus(sf::Out<u32> status, sf::Out<u32> err);
            Result SetAruidWithoutCheck(sf::Out<u32> err, u64 aruid);
            Result SetClientPID(sf::Out<u32> err, const sf::ClientProcessId &client_pid, u64 aruid);
            Result DumpStatus();
            Result InitializeDevtools(sf::Out<u32> err, u32 transfermem_size, sf::CopyHandle &&tmem_h);
            Result Ioctl2(sf::Out<u32> err, u32 fd, u32 request, const sf::InNonSecureAutoSelectBuffer &in_buf1, const sf::InNonSecureAutoSelectBuffer &in_buf2, const sf::OutNonSecureAutoSelectBuffer &out_buf);
            Result Ioctl3(sf::Out<u32> err, u32 fd, u32 request, const sf::InNonSecureAutoSelectBuffer &in_buf, const sf::OutNonSecureAutoSelectBuffer &out_buf1, const sf::OutNonSecureAutoSelectBuffer &out_buf2);
            Result SetGraphicsFirmwareMemoryMarginEnabled(u64 margin);
            Result SetGraphicsFirmwareMemoryMarginEnabled2(u64 margin);
    };
    static_assert(impl::IsINvDrvServices<Service>);

    void SignalVBlankEvent();

}
