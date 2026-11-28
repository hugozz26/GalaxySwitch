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
#include "lm_logger_impl.hpp"
#include "lm_event_log_transmitter.hpp"
#include "lm_log_buffer.hpp"
#include "lm_log_packet_parser.hpp"
#include "lm_log_getter_impl.hpp"
#include "../impl/lm_log_packet_header.hpp"

namespace ams::lm::srv {

    bool IsFlushAvailable();

    bool g_is_logging_to_custom_sink = false;

    namespace {

        constinit u32 g_log_destination = lm::LogDestination_TargetManager;

        bool SetProcessId(const sf::InAutoSelectBuffer &message, u64 process_id) {
            /* Check the message. */
            AMS_ASSERT(util::IsAligned(reinterpret_cast<uintptr_t>(message.GetPointer()), alignof(impl::LogPacketHeader)));

            /* Get a modifiable copy of the header. */
            auto *header = const_cast<impl::LogPacketHeader *>(reinterpret_cast<const impl::LogPacketHeader *>(message.GetPointer()));

            /* Check that the message size is correct. */
            if (impl::LogPacketHeaderSize + header->GetPayloadSize() != message.GetSize()) {
                return false;
            }

            /* Set the header's process id. */
            header->SetProcessId(process_id);

            return true;
        }

        void PutLogToTargetManager(const sf::InAutoSelectBuffer &message) {
            /* Try to push the message. */
            bool success;
            if (IsFlushAvailable()) {
                success = LogBuffer::GetDefaultInstance().Push(message.GetPointer(), message.GetSize());
            } else {
                success = LogBuffer::GetDefaultInstance().TryPush(message.GetPointer(), message.GetSize());
            }

            /* If we fail, increment dropped packet count. */
            if (!success) {
                EventLogTransmitter::GetDefaultInstance().IncreaseLogPacketDropCount();
            }
        }

        void PutLogToUart(const sf::InAutoSelectBuffer &message) {
            #if defined(AMS_BUILD_FOR_DEBUGGING) || defined(AMS_BUILD_FOR_AUDITING)
            {
                /* Get header. */
                auto *data     = message.GetPointer();
                auto data_size = message.GetSize();
                const auto *header = reinterpret_cast<const impl::LogPacketHeader *>(data);

                /* Get the module name. */
                char module_name[0x10] = {};
                LogPacketParser::ParseModuleName(module_name, sizeof(module_name), data, data_size);

                /* Create log metadata. */
                const diag::LogMetaData log_meta = {
                    .module_name = module_name,
                    .severity    = static_cast<diag::LogSeverity>(header->GetSeverity()),
                    .verbosity   = header->GetVerbosity(),
                };

                LogPacketParser::ParseTextLogWithContext(message.GetPointer(), message.GetSize(), [](const char *txt, size_t size, void *arg) {
                    /* Get metadata. */
                    const auto &meta = *static_cast<const diag::LogMetaData *>(arg);

                    /* Put the message to uart. */
                    diag::impl::PutImpl(meta, txt, size);
                }, const_cast<diag::LogMetaData *>(std::addressof(log_meta)));
            }
            #else
            {
                AMS_UNUSED(message);
            }
            #endif
        }

        void PutLogToCustomSink(const sf::InAutoSelectBuffer &message) {
            LogPacketParser::ParseTextLogWithContext(message.GetPointer(), message.GetSize(), [](const char *txt, size_t size, void *) {
                /* Try to push the message. */
                if (!LogGetterImpl::GetBuffer().TryPush(txt, size)) {
                    LogGetterImpl::IncreaseLogPacketDropCount();
                }
            }, nullptr);
        }

    }

    LoggerImpl::LoggerImpl(LogServiceImpl *parent, os::ProcessId process_id) : m_parent(parent), m_process_id(process_id.value) {
        /* Log start of session for process. */
        EventLogTransmitter::GetDefaultInstance().PushLogSessionBegin(m_process_id);
    }

    LoggerImpl::~LoggerImpl() {
        /* Log end of session for process. */
        EventLogTransmitter::GetDefaultInstance().PushLogSessionEnd(m_process_id);
    }

    Result LoggerImpl::Log(const sf::InAutoSelectBuffer &message) {
        /* Try to set the log process id. */
        /* NOTE: Nintendo succeeds here, for whatever purpose, so we will as well. */
        R_UNLESS(SetProcessId(message, m_process_id), ResultSuccess());

        /* Forward client text logs to svc::OutputDebugString so they appear on screen! */
        LogPacketParser::ParseTextLogWithContext(message.GetPointer(), message.GetSize(), [](const char *txt, size_t size, void *) {
            if (txt != nullptr && size > 0) {
                static_cast<void>(svc::OutputDebugString(txt, size));
            }
        }, nullptr);

        /* If we should, log to target manager. */
        if (g_log_destination & lm::LogDestination_TargetManager) {
            PutLogToTargetManager(message);
        }

        /* If we should, log to uart. */
        if ((g_log_destination & lm::LogDestination_Uart) || (IsFlushAvailable() && (g_log_destination & lm::LogDestination_UartIfSleep))) {
            PutLogToUart(message);
        }

        /* If we should, log to custom sink. */
        if (g_is_logging_to_custom_sink) {
            PutLogToCustomSink(message);
        }

        R_SUCCEED();
    }

    Result LoggerImpl::SetDestination(u32 destination) {
        /* Set the log destination. */
        g_log_destination = destination;
        R_SUCCEED();
    }

    namespace {

        class SharedMemoryAccessorImpl {
            private:
                os::SharedMemory m_shmem;
                os::SystemEventType m_can_push;
                os::SystemEventType m_can_pop;
                bool m_has_events{false};
                bool m_has_shmem{false};
            public:
                SharedMemoryAccessorImpl() {
                    /* Create 256KB shared memory for hashed log buffer (am maps 0x40000) */
                    const Result res = os::CreateSharedMemory(m_shmem.GetBase(), 0x40000, os::MemoryPermission_ReadWrite, os::MemoryPermission_ReadWrite);
                    if (R_SUCCEEDED(res)) {
                        m_has_shmem = true;
                        char dbg[96];
                        util::SNPrintf(dbg, sizeof(dbg), "[LM] Shmem OK (h=0x%x)\n", static_cast<unsigned>(m_shmem.GetHandle()));
                        (void)svc::OutputDebugString(dbg, std::strlen(dbg));
                    } else {
                        char dbg[96];
                        util::SNPrintf(dbg, sizeof(dbg), "[LM] Shmem FAIL (0x%08x)\n", res.GetValue());
                        (void)svc::OutputDebugString(dbg, std::strlen(dbg));
                    }
                    if (R_SUCCEEDED(os::CreateSystemEvent(std::addressof(m_can_push), os::EventClearMode_ManualClear, true)) &&
                        R_SUCCEEDED(os::CreateSystemEvent(std::addressof(m_can_pop), os::EventClearMode_AutoClear, true))) {
                        m_has_events = true;
                        os::SignalSystemEvent(std::addressof(m_can_push));
                    }
                }

                ~SharedMemoryAccessorImpl() {
                    if (m_has_events) {
                        os::DestroySystemEvent(std::addressof(m_can_push));
                        os::DestroySystemEvent(std::addressof(m_can_pop));
                    }
                }

                Result GetBufferSize(sf::Out<u64> out_size) {
                    *out_size = 0x40000;
                    R_SUCCEED();
                }

                Result GetSharedMemoryHandle(sf::OutCopyHandle out_handle) {
                    if (m_has_shmem) {
                        out_handle.SetValue(m_shmem.GetHandle(), false);
                        char dbg[96];
                        util::SNPrintf(dbg, sizeof(dbg), "[LM] GetShmemHnd -> 0x%x\n", static_cast<unsigned>(m_shmem.GetHandle()));
                        (void)svc::OutputDebugString(dbg, std::strlen(dbg));
                    } else {
                        (void)svc::OutputDebugString("[LM] GetShmemHnd: NO SHMEM!\n", 28);
                    }
                    R_SUCCEED();
                }

                Result GetCanPushEventHandle(sf::OutCopyHandle out_handle) {
                    if (m_has_events) {
                        out_handle.SetValue(os::GetReadableHandleOfSystemEvent(std::addressof(m_can_push)), false);
                        char dbg[96];
                        util::SNPrintf(dbg, sizeof(dbg), "[LM] GetCanPushHnd (R) -> 0x%x\n", static_cast<unsigned>(os::GetReadableHandleOfSystemEvent(std::addressof(m_can_push))));
                        (void)svc::OutputDebugString(dbg, std::strlen(dbg));
                    }
                    R_SUCCEED();
                }

                Result GetCanPopEventHandle(sf::OutCopyHandle out_handle) {
                    if (m_has_events) {
                        out_handle.SetValue(os::GetReadableHandleOfSystemEvent(std::addressof(m_can_pop)), false);
                        char dbg[96];
                        util::SNPrintf(dbg, sizeof(dbg), "[LM] GetCanPopHnd (R) -> 0x%x\n", static_cast<unsigned>(os::GetReadableHandleOfSystemEvent(std::addressof(m_can_pop))));
                        (void)svc::OutputDebugString(dbg, std::strlen(dbg));
                    }
                    R_SUCCEED();
                }
        };
        static_assert(lm::IsISharedMemoryAccessor<SharedMemoryAccessorImpl>);

        struct SharedMemoryAccessorAllocatorTag;
        using SharedMemoryAccessorAllocator     = ams::sf::ExpHeapStaticAllocator<16_KB, SharedMemoryAccessorAllocatorTag>;
        using SharedMemoryAccessorObjectFactory = ams::sf::ObjectFactory<typename SharedMemoryAccessorAllocator::Policy>;

        class AccessorAllocatorInitializer {
            public:
                AccessorAllocatorInitializer() {
                    SharedMemoryAccessorAllocator::Initialize(lmem::CreateOption_None);
                }
        } g_accessor_allocator_initializer;

    }

    Result LoggerImpl::OpenSharedMemoryAccessorForHashedLog(sf::Out<sf::SharedPointer<::ams::lm::ISharedMemoryAccessor>> out) {
        char dbg[96];
        util::SNPrintf(dbg, sizeof(dbg), "[LM] OpenSharedMemoryAccessor (PID %lu)...\n", static_cast<unsigned long>(m_process_id));
        (void)svc::OutputDebugString(dbg, std::strlen(dbg));

        auto accessor = SharedMemoryAccessorObjectFactory::CreateSharedEmplaced<::ams::lm::ISharedMemoryAccessor, SharedMemoryAccessorImpl>();
        R_UNLESS(accessor != nullptr, sf::ResultNotSupported());

        out.SetValue(std::move(accessor));
        (void)svc::OutputDebugString("[LM] OpenSharedMemoryAccessor OK\n", 33);
        R_SUCCEED();
    }

}
