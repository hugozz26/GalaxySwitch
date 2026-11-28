#include <stratosphere.hpp>
#include "../spl/impl/spl_ctr_drbg.hpp"

namespace ams::crypto {

    #if defined(ATMOSPHERE_BOARD_NINTENDO_NX)
    namespace {

        constinit bool g_initialized = false;
        constinit os::SdkMutex g_lock;

        void InitializeCsrng() {
            AMS_ASSERT(!g_initialized);
            R_ABORT_UNLESS(sm::Initialize());
            R_ABORT_UNLESS(::csrngInitialize());
        }

    }

    void GenerateCryptographicallyRandomBytes(void *dst, size_t dst_size) {
        if (AMS_UNLIKELY(!g_initialized)) {
            std::scoped_lock lk(g_lock);

            if (AMS_LIKELY(!g_initialized)) {
                InitializeCsrng();
                g_initialized = true;
            }
        }

        R_ABORT_UNLESS(::csrngGetRandomBytes(dst, dst_size));
    }
    #else
    namespace {

        using Drbg = ::ams::spl::impl::CtrDrbg<crypto::AesEncryptor128, crypto::AesEncryptor128::KeySize, false>;

        constinit util::TypedStorage<Drbg> g_drbg = {};
        constinit os::SdkMutex g_lock;
        constinit bool g_initialized = false;

        void GetRandomEntropy(void *dst, size_t size) {
            u8 *cur = static_cast<u8 *>(dst);
            size_t remaining = size;
            u64 index = 0;
            while (remaining > 0) {
                u64 entropy = 0;
                R_ABORT_UNLESS(svc::GetInfo(std::addressof(entropy), svc::InfoType_RandomEntropy, svc::InvalidHandle, index++));
                const size_t copy_size = std::min(remaining, sizeof(entropy));
                std::memcpy(cur, std::addressof(entropy), copy_size);
                cur += copy_size;
                remaining -= copy_size;
            }
        }

        void InitializeCsrng() {
            u8 seed[Drbg::SeedSize];
            GetRandomEntropy(seed, sizeof(seed));

            util::ConstructAt(g_drbg);
            util::GetReference(g_drbg).Initialize(seed, sizeof(seed), nullptr, 0, nullptr, 0);
        }

    }

    void GenerateCryptographicallyRandomBytes(void *dst, size_t dst_size) {
        if (AMS_UNLIKELY(!g_initialized)) {
            std::scoped_lock lk(g_lock);

            if (AMS_LIKELY(!g_initialized)) {
                InitializeCsrng();
                g_initialized = true;
            }
        }

        AMS_ASSERT(dst_size <= Drbg::RequestSizeMax);

        if (!util::GetReference(g_drbg).Generate(dst, dst_size, nullptr, 0)) {
            /* Reseed, if needed. */
            {
                u8 seed[Drbg::SeedSize];
                GetRandomEntropy(seed, sizeof(seed));

                util::GetReference(g_drbg).Reseed(seed, sizeof(seed), nullptr, 0);
            }

            util::GetReference(g_drbg).Generate(dst, dst_size, nullptr, 0);
        }
    }
    #endif

}
