#pragma once

#include <fcntl.h>
#include <unistd.h>

#include <sys/mman.h>
#include <signal.h>

#include <Lilypad/Utils/Fd.h>

#include <atomic>
#include <memory>
#include <mutex>

namespace lilypad
{

    // One mapping of a pool's file, kept until its last reader is done.
    class ShmMapping : public NonCopyable
    {
    public:
        ShmMapping(void *data, size_t size)
            : m_data{ data }
            , m_size{ size }
        {
        }

        ~ShmMapping()
        {
            munmap(m_data, m_size);
        }

        static std::shared_ptr<ShmMapping> Create(i32 fd, i32 size)
        {
            void *data = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
            if (data == MAP_FAILED)
                return nullptr;

            return std::make_shared<ShmMapping>(data, size);
        }

        void *GetData() const { return m_data; }
        size_t GetSize() const { return m_size; }

    private:
        void *m_data = nullptr;
        size_t m_size = 0;
    };

    class ShmPool
    {
    public:
        ShmPool(Fd fd, std::shared_ptr<ShmMapping> mapping)
            : m_fd{ std::move(fd) }
            , m_mapping{ std::move(mapping) }
        {
        }

        i32 GetSize() const
        {
            return static_cast<i32>(GetMapping()->GetSize());
        }

        // Maps the file again, as readers keep the mapping they started with.
        bool Resize(i32 size)
        {
            std::shared_ptr<ShmMapping> mapping = ShmMapping::Create(*m_fd, size);
            if (!mapping)
                return false;

            std::scoped_lock lock{ m_mutex };
            m_mapping = std::move(mapping);
            return true;
        }

        std::shared_ptr<ShmMapping> GetMapping() const
        {
            std::scoped_lock lock{ m_mutex };
            return m_mapping;
        }

    private:
        Fd m_fd;

        mutable std::mutex m_mutex;
        std::shared_ptr<ShmMapping> m_mapping;
    };

    // Read through it on the thread that opened it, where a fault is matched to it.
    class ShmAccess : public NonCopyable
    {
    public:
        ShmAccess( std::shared_ptr<ShmPool> pool, u32 offset )
            : m_mapping{ pool->GetMapping() }
            , m_ptr { static_cast<u8*>( m_mapping->GetData() ) + offset }
        {
            std::call_once( s_sigbusOnce, []()
            {
                // Read first, as a fault on another thread can come before sigaction writes it back.
                sigaction( SIGBUS, nullptr, &s_prevSigbus );

                struct sigaction action = {};
                action.sa_sigaction = HandleSigbus;
                action.sa_flags = SA_SIGINFO | SA_NODEFER;
                sigaction( SIGBUS, &action, nullptr );
            });

            m_next = t_active;
            t_active = this;
            std::atomic_signal_fence( std::memory_order_seq_cst );
        }

        ~ShmAccess()
        {
            // Keeps the unlink behind the reads made through Ptr().
            std::atomic_signal_fence( std::memory_order_seq_cst );

            ShmAccess **access = &t_active;
            while ( *access && *access != this )
                access = &(*access)->m_next;

            assert( *access == this );
            *access = m_next;
        }

        void *Ptr() const
        {
            return m_ptr;
        }
    private:
        // A client that shrinks its file makes reads of the mapping fault.
        static void HandleSigbus( int sig, siginfo_t *info, void *context )
        {
            const int savedErrno = errno;
            const uintptr_t addr = reinterpret_cast<uintptr_t>( info->si_addr );

            for ( ShmAccess *access = t_active; access; access = access->m_next )
            {
                void *data = access->m_mapping->GetData();
                const size_t size = access->m_mapping->GetSize();

                const uintptr_t start = reinterpret_cast<uintptr_t>( data );
                if ( addr < start || addr >= start + size )
                    continue;

                // Zeroes stand in for the file until the pool maps it again.
                if ( mmap( data, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_FIXED | MAP_ANONYMOUS, -1, 0 ) != MAP_FAILED )
                {
                    errno = savedErrno;
                    return;
                }

                break;
            }

            if ( s_prevSigbus.sa_flags & SA_SIGINFO )
            {
                s_prevSigbus.sa_sigaction( sig, info, context );
            }
            else if ( s_prevSigbus.sa_handler == SIG_DFL || s_prevSigbus.sa_handler == SIG_IGN )
            {
                // Raised again, as a signal that was sent would not recur on return.
                sigaction( SIGBUS, &s_prevSigbus, nullptr );
                raise( sig );
            }
            else
            {
                s_prevSigbus.sa_handler( sig );
            }
        }

        static inline std::once_flag s_sigbusOnce;
        static inline struct sigaction s_prevSigbus = {};
        static inline thread_local ShmAccess *t_active = nullptr;

        std::shared_ptr<ShmMapping> m_mapping;
        void *m_ptr = nullptr;
        ShmAccess *m_next = nullptr;
    };

}
