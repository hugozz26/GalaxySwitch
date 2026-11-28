/*
 * nvservices_ipc.cpp
 * INvDrvServices CMIF IPC Implementation
 * Horizon OS Port for Samsung Galaxy S20 FE 5G
 */

#include "nvservices_ipc.hpp"
#include "nvservices_hal.hpp"
#include <cstring>

namespace ams::nvservices {

    namespace {

        os::SystemEventType g_generic_event;
        os::SystemEventType g_vblank_event;
        os::SystemEventType g_disp_idle_event;
        bool g_event_initialized = false;

        void EnsureEventInitialized() {
            if (!g_event_initialized) {
                R_ABORT_UNLESS(os::CreateSystemEvent(std::addressof(g_generic_event), os::EventClearMode_AutoClear, true));
                R_ABORT_UNLESS(os::CreateSystemEvent(std::addressof(g_vblank_event), os::EventClearMode_AutoClear, true));
                R_ABORT_UNLESS(os::CreateSystemEvent(std::addressof(g_disp_idle_event), os::EventClearMode_AutoClear, true));
                g_event_initialized = true;
                os::SignalSystemEvent(std::addressof(g_vblank_event));
            }
        }

        bool ShouldLogIoctl(u32 session_id, u32 request) {
            const u32 low = request & 0xFFFFU;
            /* Throttle 60Hz hot-loop syncpoint / event / gpfifo / flip ioctls after initial occurrences */
            if (low == 0x0014 || low == 0x0015 || low == 0x0016 || low == 0x0019 || low == 0x001D || low == 0x001E || low == 0x001F || low == 0x471C) {
                static u32 s_sync_logs = 0;
                return (++s_sync_logs <= 4);
            }
            if (low == 0x4808 || low == 0x481B || low == 0x0203) {
                static u32 s_submit_logs = 0;
                const u32 c = ++s_submit_logs;
                return (c <= 6);
            }
            /* Each session gets its own independent count of up to 16 logged ioctls */
            static u32 s_session_logs[16] = {};
            const u32 s_idx = session_id % 16;
            const u32 count = ++s_session_logs[s_idx];
            return (count <= 16);
        }

    }

    void SignalVBlankEvent() {
        EnsureEventInitialized();
        os::SignalSystemEvent(std::addressof(g_vblank_event));
    }

    Result Service::Open(sf::Out<u32> fd, sf::Out<u32> err, const sf::InNonSecureBuffer &device_path) {
        char path_buf[64] = {};
        size_t copy_size = std::min(device_path.GetSize(), sizeof(path_buf) - 1);
        std::memcpy(path_buf, device_path.GetPointer(), copy_size);
        path_buf[copy_size] = '\0';

        u32 out_fd = 0;
        u32 error = hal::Open(m_session_id, path_buf, std::addressof(out_fd));

        char msg[112];
        util::SNPrintf(msg, sizeof(msg), "[NVIPC:s%u] Open '%s' -> fd=%u err=%u\n", m_session_id, path_buf, out_fd, error);
        (void)svc::OutputDebugString(msg, std::strlen(msg));

        fd.SetValue(out_fd);
        err.SetValue(error);
        R_SUCCEED();
    }

    Result Service::Ioctl(sf::Out<u32> err, u32 fd, u32 request, const sf::InNonSecureAutoSelectBuffer &in_buf, const sf::OutNonSecureAutoSelectBuffer &out_buf) {
        if (ShouldLogIoctl(m_session_id, request)) {
            char msg[112];
            util::SNPrintf(msg, sizeof(msg), "[NVIPC:s%u] Ioctl fd=%u req=0x%08x in=%lu out=%lu\n",
                m_session_id, fd, request, static_cast<unsigned long>(in_buf.GetSize()), static_cast<unsigned long>(out_buf.GetSize()));
            (void)svc::OutputDebugString(msg, std::strlen(msg));
        }

        u32 error = hal::Ioctl(m_session_id, fd, request, in_buf.GetPointer(), in_buf.GetSize(), out_buf.GetPointer(), out_buf.GetSize());
        err.SetValue(error);
        R_SUCCEED();
    }

    Result Service::Close(sf::Out<u32> err, u32 fd) {
        u32 error = hal::Close(m_session_id, fd);
        err.SetValue(error);
        R_SUCCEED();
    }

    Result Service::Initialize(sf::Out<u32> err, u32 transfermem_size, sf::CopyHandle &&process_h, sf::CopyHandle &&tmem_h) {
        os::NativeHandle proc_h = process_h.GetOsHandle();
        os::NativeHandle tmem_h_val = tmem_h.GetOsHandle();
        process_h.Detach();
        tmem_h.Detach();

        char msg[128];
        util::SNPrintf(msg, sizeof(msg), "[NVIPC:s%u] Initialize tmem_sz=0x%x proc_h=0x%x tmem_h=0x%x\n",
            m_session_id, transfermem_size, proc_h, tmem_h_val);
        (void)svc::OutputDebugString(msg, std::strlen(msg));

        hal::InitializeClient(m_session_id, transfermem_size, proc_h, tmem_h_val);

        err.SetValue(0);
        R_SUCCEED();
    }

    Result Service::QueryEvent(sf::Out<u32> err, sf::OutCopyHandle out_event, u32 fd, u32 event_id) {
        EnsureEventInitialized();
        const bool is_disp = hal::IsDispDevice(fd);
        const bool is_gpu  = hal::IsGpuDevice(fd);
        hal::RecordQueryEvent(is_disp, event_id);
        os::SystemEventType *ev = is_disp
            ? ((event_id == 1U) ? std::addressof(g_vblank_event) : std::addressof(g_disp_idle_event))
            : (is_gpu ? std::addressof(g_disp_idle_event) : std::addressof(g_generic_event));
        out_event.SetValue(os::GetReadableHandleOfSystemEvent(ev), false);
        err.SetValue(0);
        R_SUCCEED();
    }

    Result Service::MapSharedMem(sf::Out<u32> err, u32 fd, u32 nvmap_handle, sf::CopyHandle &&tmem_h) {
        os::NativeHandle tmem_h_val = tmem_h.GetOsHandle();
        tmem_h.Detach();

        hal::MapSharedMem(m_session_id, fd, nvmap_handle, tmem_h_val);

        err.SetValue(0);
        R_SUCCEED();
    }

    Result Service::GetStatus(sf::Out<u32> status, sf::Out<u32> err) {
        status.SetValue(0);
        err.SetValue(0);
        R_SUCCEED();
    }

    Result Service::SetAruidWithoutCheck(sf::Out<u32> err, u64 aruid) {
        hal::SetClientPid(m_session_id, 0, aruid);
        err.SetValue(0);
        R_SUCCEED();
    }

    Result Service::SetClientPID(sf::Out<u32> err, const sf::ClientProcessId &client_pid, u64 aruid) {
        char msg[96];
        util::SNPrintf(msg, sizeof(msg), "[NVIPC:s%u] SetClientPID pid=%lu aruid=0x%lx\n",
            m_session_id, static_cast<unsigned long>(client_pid.process_id.value), static_cast<unsigned long>(aruid));
        (void)svc::OutputDebugString(msg, std::strlen(msg));

        hal::SetClientPid(m_session_id, client_pid.process_id.value, aruid);
        err.SetValue(0);
        R_SUCCEED();
    }

    Result Service::DumpStatus() {
        R_SUCCEED();
    }

    Result Service::InitializeDevtools(sf::Out<u32> err, u32 transfermem_size, sf::CopyHandle &&tmem_h) {
        AMS_UNUSED(transfermem_size, tmem_h);
        err.SetValue(0);
        R_SUCCEED();
    }

    Result Service::Ioctl2(sf::Out<u32> err, u32 fd, u32 request, const sf::InNonSecureAutoSelectBuffer &in_buf1, const sf::InNonSecureAutoSelectBuffer &in_buf2, const sf::OutNonSecureAutoSelectBuffer &out_buf) {
        if (ShouldLogIoctl(m_session_id, request)) {
            char msg[112];
            util::SNPrintf(msg, sizeof(msg), "[NVIPC:s%u] Ioctl2 fd=%u req=0x%08x in1=%lu in2=%lu out=%lu\n",
                m_session_id, fd, request,
                static_cast<unsigned long>(in_buf1.GetSize()),
                static_cast<unsigned long>(in_buf2.GetSize()),
                static_cast<unsigned long>(out_buf.GetSize()));
            (void)svc::OutputDebugString(msg, std::strlen(msg));
        }

        u32 error = hal::Ioctl2(m_session_id, fd, request, in_buf1.GetPointer(), in_buf1.GetSize(), in_buf2.GetPointer(), in_buf2.GetSize(), out_buf.GetPointer(), out_buf.GetSize());
        err.SetValue(error);
        R_SUCCEED();
    }

    Result Service::Ioctl3(sf::Out<u32> err, u32 fd, u32 request, const sf::InNonSecureAutoSelectBuffer &in_buf, const sf::OutNonSecureAutoSelectBuffer &out_buf1, const sf::OutNonSecureAutoSelectBuffer &out_buf2) {
        if (ShouldLogIoctl(m_session_id, request)) {
            char msg[112];
            util::SNPrintf(msg, sizeof(msg), "[NVIPC:s%u] Ioctl3 fd=%u req=0x%08x in=%lu out1=%lu out2=%lu\n",
                m_session_id, fd, request,
                static_cast<unsigned long>(in_buf.GetSize()),
                static_cast<unsigned long>(out_buf1.GetSize()),
                static_cast<unsigned long>(out_buf2.GetSize()));
            (void)svc::OutputDebugString(msg, std::strlen(msg));
        }

        u32 error = hal::Ioctl3(m_session_id, fd, request, in_buf.GetPointer(), in_buf.GetSize(), out_buf1.GetPointer(), out_buf1.GetSize(), out_buf2.GetPointer(), out_buf2.GetSize());
        err.SetValue(error);
        R_SUCCEED();
    }

    Result Service::SetGraphicsFirmwareMemoryMarginEnabled(u64 margin) {
        AMS_UNUSED(margin);
        R_SUCCEED();
    }

    Result Service::SetGraphicsFirmwareMemoryMarginEnabled2(u64 margin) {
        return this->SetGraphicsFirmwareMemoryMarginEnabled(margin);
    }

}
