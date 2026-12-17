#pragma once

#include <Lilypad/Import/TextureImport.h>
#include <Lilypad/Utils/SmallVector.h>
#include <Lilypad/Wayland/Utils/WaylandDisplay.h>
#include <Lilypad/Wayland/Utils/WaylandProtocol.h>

#include <algorithm>
#include <vector>

namespace lilypad
{

    class WlBuffer;

    class IWlBufferObserver
    {
    public:
        virtual ~IWlBufferObserver() = default;
        virtual void OnBufferDestroyed( WlBuffer & ) {}
    };

    class WlBuffer final : public WaylandResource
    {
    public:
        WL_PROTO_DEFINE( wl_buffer, 1 );

        template <typename T>
        WlBuffer( WaylandResourceDesc desc, T attributes )
            : WaylandResource(desc)
            , m_texture{ this, std::move( attributes ) }
            , m_display{ GetDisplay() }
        {
        }

        ~WlBuffer() override
        {
            NotifyDestroyed();
        }

        void OnResourceDestroyed() override
        {
            PrivateRc<WlBuffer> keepAlive{ this };
            NotifyDestroyed();
        }

        void AddObserver( IWlBufferObserver *observer )
        {
            if ( observer && !std::ranges::contains( m_observers, observer ) )
                m_observers.push_back( observer );
        }

        void RemoveObserver( IWlBufferObserver *observer )
        {
            std::erase( m_observers, observer );
        }

        u32 Release() override
        {
            // Set before the count drops, as set after it could follow the release already sent for this use.
            m_releaseOwed = true;

            // Claim a private ref to forward to release
            // to avoid a race here.
            PrivateRc<WlBuffer> buffer = this;
            u32 refCount = WaylandResource::Release();
            if (!refCount)
            {
                EmitRelease( std::move( buffer ) );
            }
            return refCount;
        }

        Rc<TextureImport> Texture()
        {
            return &m_texture;
        }

        const TextureImport &TextureRef() const
        {
            return m_texture;
        }

        TextureImport &TextureRef()
        {
            return m_texture;
        }

    private:
        void EmitRelease( PrivateRc<WlBuffer> buffer )
        {
            // The resource is only read on the command thread, where its client can be going away.
            if ( m_display->IsCommandThread() )
            {
                SendRelease();
            }
            else
            {
                m_display->Emit([ cBuffer = std::move( buffer ) ]()
                {
                    cBuffer->SendRelease();
                });
            }
        }

        void SendRelease()
        {
            // A use that came back first sends the release when it ends.
            if ( !IsAlive() || m_notifiedDestroyed || GetRefCount() != 0 )
                return;

            if ( m_releaseOwed.exchange( false ) )
            {
                log_debug(wayland, "Released buffer!" );
                wl_buffer_send_release( m_resource );
            }
        }

        void NotifyDestroyed()
        {
            if ( m_notifiedDestroyed )
                return;
            m_notifiedDestroyed = true;

            auto snapshot = m_observers;
            for ( IWlBufferObserver *observer : snapshot )
            {
                if ( std::ranges::contains( m_observers, observer ) )
                    observer->OnBufferDestroyed( *this );
            }
            m_observers.clear();
        }

        TextureImport m_texture;
        WaylandDisplay *m_display = nullptr;
        std::atomic<bool> m_releaseOwed = false;
        std::vector<IWlBufferObserver *> m_observers;
        bool m_notifiedDestroyed = false;
    };

	inline const struct wl_buffer_interface WlBuffer::Implementation =
	{
        WL_PROTO_DESTROY(destroy),
	};

}
