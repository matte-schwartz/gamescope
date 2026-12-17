#pragma once

#include <Lilypad/Import/TextureImport.h>
#include <Lilypad/Utils/ObserverList.h>
#include <Lilypad/Wayland/Utils/WaylandDisplay.h>
#include <Lilypad/Wayland/Utils/WaylandProtocol.h>

#include <atomic>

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

        void OnResourceDestroyed() override
        {
            NotifyDestroyed();
        }

        void AddObserver( IWlBufferObserver *observer )
        {
            m_observers.Add( observer );
        }

        void RemoveObserver( IWlBufferObserver *observer )
        {
            m_observers.Remove( observer );
        }

        u32 Release() override
        {
            // Mark release owed before dropping the refcount so we can't race with an already-sent release.
            m_releaseOwed = true;

            // Hold a private ref across the last public release so the buffer stays
            // alive until EmitRelease posts wl_buffer.release on the command thread.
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

    private:
        void EmitRelease( PrivateRc<WlBuffer> buffer )
        {
            // Resource teardown happens on the command thread, so hop over before sending release.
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
            // Skip if another reference was taken in the meantime, it will send release when dropped.
            if ( !IsAlive() || GetRefCount() != 0 )
                return;

            if ( m_releaseOwed.exchange( false ) )
            {
                log_debug(wayland, "Released buffer!" );
                wl_buffer_send_release( m_resource );
            }
        }

        void NotifyDestroyed()
        {
            m_observers.Notify( [&]( IWlBufferObserver &observer )
            {
                observer.OnBufferDestroyed( *this );
            } );
            m_observers.Clear();
        }

        TextureImport m_texture;
        WaylandDisplay *m_display = nullptr;
        std::atomic<bool> m_releaseOwed = false;
        ObserverList<IWlBufferObserver> m_observers;
    };

	inline const struct wl_buffer_interface WlBuffer::Implementation =
	{
        WL_PROTO_DESTROY(destroy),
	};

}
