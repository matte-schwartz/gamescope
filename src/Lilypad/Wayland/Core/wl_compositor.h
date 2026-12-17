#pragma once

#include <Lilypad/Utils/NonCopyable.h>
#include <Lilypad/Wayland/Utils/WaylandDisplay.h>
#include <Lilypad/Wayland/Utils/WaylandProtocol.h>
#include <Lilypad/Wayland/Core/wl_region.h>
#include <Lilypad/Wayland/Core/wl_surface.h>

#include <algorithm>
#include <vector>

namespace lilypad
{

    class ICompositorObserver
    {
    public:
        virtual ~ICompositorObserver() = default;
        virtual void OnNewSurface( WlSurface & ) {}
    };

    class Compositor;

    class WlCompositor final : public WaylandResource
    {
    public:
        WL_PROTO_DEFINE( wl_compositor, 6 );

        WlCompositor( WaylandResourceDesc desc, Compositor *compositor = nullptr );
        ~WlCompositor() override;

        void OnResourceDestroyed() override;

        void wire_create_surface( u32 id );

        void wire_create_region( u32 id )
        {
            WaylandResource::Create<WlRegion>( GetClient(), m_version, id );
        }

    private:
        friend class Compositor;

        Compositor *m_compositor = nullptr;
    };

    inline const struct wl_compositor_interface WlCompositor::Implementation =
    {
        WL_PROTO_WIRE( WlCompositor, create_surface ),
        WL_PROTO_WIRE( WlCompositor, create_region ),
    };

    class Compositor : public NonCopyable
    {
    public:
        explicit Compositor( WaylandDisplay *display )
            : m_global{ WaylandGlobal::Create<WlCompositor>( display->GetWlDisplay(), this ) }
        {
        }

        ~Compositor()
        {
            for ( WlCompositor *client : m_clients )
                client->m_compositor = nullptr;
            m_clients.clear();
        }

        void AddObserver( ICompositorObserver *observer )
        {
            if ( observer && !std::ranges::contains( m_observers, observer ) )
                m_observers.push_back( observer );
        }

        void RemoveObserver( ICompositorObserver *observer )
        {
            std::erase( m_observers, observer );
        }

        WaylandGlobal *GetGlobal() const { return m_global.get(); }

    private:
        friend class WlCompositor;

        void NotifyNewSurface( WlSurface &surface )
        {
            auto snapshot = m_observers;
            for ( ICompositorObserver *observer : snapshot )
            {
                if ( std::ranges::contains( m_observers, observer ) )
                    observer->OnNewSurface( surface );
            }
        }

        std::vector<WlCompositor *> m_clients;
        std::vector<ICompositorObserver *> m_observers;
        Rc<WaylandGlobal> m_global;
    };

    inline WlCompositor::WlCompositor( WaylandResourceDesc desc, Compositor *compositor )
        : WaylandResource{ desc }
        , m_compositor{ compositor }
    {
        if ( m_compositor )
            m_compositor->m_clients.push_back( this );
    }

    inline WlCompositor::~WlCompositor()
    {
        OnResourceDestroyed();
    }

    inline void WlCompositor::OnResourceDestroyed()
    {
        if ( m_compositor )
        {
            std::erase( m_compositor->m_clients, this );
            m_compositor = nullptr;
        }
    }

    inline void WlCompositor::wire_create_surface( u32 id )
    {
        WlSurface *surface = WaylandResource::Create<WlSurface>( GetClient(), m_version, id );
        if ( surface && m_compositor )
            m_compositor->NotifyNewSurface( *surface );
    }

}
