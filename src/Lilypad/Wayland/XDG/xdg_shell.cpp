#include <Lilypad/Wayland/XDG/xdg_shell.h>

#include <algorithm>
#include <cstring>
#include <string_view>

namespace lilypad
{

    namespace
    {

        template <typename Observer, typename Fn>
        void NotifyObservers( std::vector<Observer *> &observers, Fn &&fn )
        {
            auto snapshot = observers;
            for ( Observer *observer : snapshot )
            {
                if ( std::ranges::contains( observers, observer ) )
                    fn( *observer );
            }
        }

        XdgBox IntersectBoxes( const XdgBox &a, const XdgBox &b )
        {
            i32 x1 = std::max( a.x, b.x );
            i32 y1 = std::max( a.y, b.y );
            i32 x2 = std::min( a.x + a.width, b.x + b.width );
            i32 y2 = std::min( a.y + a.height, b.y + b.height );
            if ( x2 <= x1 || y2 <= y1 )
                return {};
            return { x1, y1, x2 - x1, y2 - y1 };
        }

    }

    XdgBox XdgPositionerRules::GetGeometry() const
    {
        XdgBox box{ offsetX, offsetY, width, height };

        switch ( anchor )
        {
        case XDG_POSITIONER_ANCHOR_TOP:
        case XDG_POSITIONER_ANCHOR_TOP_LEFT:
        case XDG_POSITIONER_ANCHOR_TOP_RIGHT:
            box.y += anchorRect.y;
            break;
        case XDG_POSITIONER_ANCHOR_BOTTOM:
        case XDG_POSITIONER_ANCHOR_BOTTOM_LEFT:
        case XDG_POSITIONER_ANCHOR_BOTTOM_RIGHT:
            box.y += anchorRect.y + anchorRect.height;
            break;
        default:
            box.y += anchorRect.y + anchorRect.height / 2;
            break;
        }

        switch ( anchor )
        {
        case XDG_POSITIONER_ANCHOR_LEFT:
        case XDG_POSITIONER_ANCHOR_TOP_LEFT:
        case XDG_POSITIONER_ANCHOR_BOTTOM_LEFT:
            box.x += anchorRect.x;
            break;
        case XDG_POSITIONER_ANCHOR_RIGHT:
        case XDG_POSITIONER_ANCHOR_TOP_RIGHT:
        case XDG_POSITIONER_ANCHOR_BOTTOM_RIGHT:
            box.x += anchorRect.x + anchorRect.width;
            break;
        default:
            box.x += anchorRect.x + anchorRect.width / 2;
            break;
        }

        switch ( gravity )
        {
        case XDG_POSITIONER_GRAVITY_TOP:
        case XDG_POSITIONER_GRAVITY_TOP_LEFT:
        case XDG_POSITIONER_GRAVITY_TOP_RIGHT:
            box.y -= box.height;
            break;
        case XDG_POSITIONER_GRAVITY_BOTTOM:
        case XDG_POSITIONER_GRAVITY_BOTTOM_LEFT:
        case XDG_POSITIONER_GRAVITY_BOTTOM_RIGHT:
            break;
        default:
            box.y -= box.height / 2;
            break;
        }

        switch ( gravity )
        {
        case XDG_POSITIONER_GRAVITY_LEFT:
        case XDG_POSITIONER_GRAVITY_TOP_LEFT:
        case XDG_POSITIONER_GRAVITY_BOTTOM_LEFT:
            box.x -= box.width;
            break;
        case XDG_POSITIONER_GRAVITY_RIGHT:
        case XDG_POSITIONER_GRAVITY_TOP_RIGHT:
        case XDG_POSITIONER_GRAVITY_BOTTOM_RIGHT:
            break;
        default:
            box.x -= box.width / 2;
            break;
        }

        return box;
    }

    XdgPositioner *XdgPositioner::TryFromResource( wl_resource *resource )
    {
        if ( !resource || !wl_resource_instance_of( resource, &xdg_positioner_interface, &Implementation ) )
            return nullptr;
        return WaylandResource::FromWlResource<XdgPositioner>( resource );
    }

    void XdgPositioner::wire_set_size( i32 width, i32 height )
    {
        if ( width < 1 || height < 1 )
        {
            wl_resource_post_error( m_resource, XDG_POSITIONER_ERROR_INVALID_INPUT,
                "positioner size must be positive and non-zero" );
            return;
        }

        m_rules.width = width;
        m_rules.height = height;
        m_rules.hasSize = true;
    }

    void XdgPositioner::wire_set_anchor_rect( i32 x, i32 y, i32 width, i32 height )
    {
        if ( width < 0 || height < 0 )
        {
            wl_resource_post_error( m_resource, XDG_POSITIONER_ERROR_INVALID_INPUT,
                "anchor_rect width and height must be non-negative" );
            return;
        }

        m_rules.anchorRect = { x, y, width, height };
        m_rules.hasAnchorRect = true;
    }

    void XdgPositioner::wire_set_anchor( u32 anchor )
    {
        if ( !xdg_positioner_anchor_is_valid( anchor, m_version ) )
        {
            wl_resource_post_error( m_resource, XDG_POSITIONER_ERROR_INVALID_INPUT,
                "invalid anchor value %u", anchor );
            return;
        }

        m_rules.anchor = anchor;
    }

    void XdgPositioner::wire_set_gravity( u32 gravity )
    {
        if ( !xdg_positioner_gravity_is_valid( gravity, m_version ) )
        {
            wl_resource_post_error( m_resource, XDG_POSITIONER_ERROR_INVALID_INPUT,
                "invalid gravity value %u", gravity );
            return;
        }

        m_rules.gravity = gravity;
    }

    void XdgPositioner::wire_set_constraint_adjustment( u32 adjustment )
    {
        if ( !xdg_positioner_constraint_adjustment_is_valid( adjustment, m_version ) )
        {
            wl_resource_post_error( m_resource, XDG_POSITIONER_ERROR_INVALID_INPUT,
                "invalid constraint_adjustment value %u", adjustment );
            return;
        }

        m_rules.constraintAdjustment = adjustment;
    }

    void XdgPositioner::wire_set_offset( i32 x, i32 y )
    {
        m_rules.offsetX = x;
        m_rules.offsetY = y;
    }

    void XdgPositioner::wire_set_reactive()
    {
        m_rules.reactive = true;
    }

    void XdgPositioner::wire_set_parent_size( i32 width, i32 height )
    {
        m_rules.parentWidth = width;
        m_rules.parentHeight = height;
    }

    void XdgPositioner::wire_set_parent_configure( u32 serial )
    {
        m_rules.hasParentConfigureSerial = true;
        m_rules.parentConfigureSerial = serial;
    }


    XdgToplevel::XdgToplevel( WaylandResourceDesc desc, XdgSurface *base )
        : WaylandResource{ desc }
        , m_base{ base }
    {
        if ( m_version >= XDG_TOPLEVEL_WM_CAPABILITIES_SINCE_VERSION )
        {
            m_scheduled.hasWmCapabilities = true;
            m_scheduled.wmCapabilities = XdgWmCapabilityAll;
        }
    }

    XdgToplevel::~XdgToplevel()
    {
        StoreFullscreenRequested( false, nullptr );
        SetParentInternal( nullptr );
        ClearChildren();
        UnlinkFromBase();
    }

    XdgToplevel *XdgToplevel::TryFromResource( wl_resource *resource )
    {
        if ( !resource || !wl_resource_instance_of( resource, &xdg_toplevel_interface, &Implementation ) )
            return nullptr;
        return WaylandResource::FromWlResource<XdgToplevel>( resource );
    }

    XdgToplevel *XdgToplevel::TryFromSurface( WlSurface *surface )
    {
        XdgSurface *xdgSurface = XdgSurface::TryFromSurface( surface );
        if ( !xdgSurface || xdgSurface->GetRoleType() != XdgSurface::Role::Toplevel )
            return nullptr;
        return xdgSurface->GetToplevel();
    }

    void XdgToplevel::OnResourceDestroyed()
    {
        if ( m_base )
            m_base->Unmap();

        StoreFullscreenRequested( false, nullptr );
        SetParentInternal( nullptr );
        ClearChildren();

        NotifyObservers( m_observers, [&]( IXdgToplevelObserver &observer )
        {
            observer.OnDestroy( *this );
        } );

        UnlinkFromBase();
    }

    void XdgToplevel::OnOutputDestroyed( WaylandOutput &output )
    {
        if ( m_requested.fullscreenOutput == &output )
        {
            output.RemoveObserver( this );
            m_requested.fullscreenOutput = nullptr;
        }
    }

    void XdgToplevel::AddObserver( IXdgToplevelObserver *observer )
    {
        if ( observer && !std::ranges::contains( m_observers, observer ) )
            m_observers.push_back( observer );
    }

    void XdgToplevel::RemoveObserver( IXdgToplevelObserver *observer )
    {
        std::erase( m_observers, observer );
    }

    void XdgToplevel::wire_destroy()
    {
        DestroyResource();
    }

    void XdgToplevel::wire_set_parent( wl_resource *parentResource )
    {
        XdgToplevel *parent = parentResource ? TryFromResource( parentResource ) : nullptr;
        if ( parentResource && !parent )
        {
            wl_resource_post_error( m_resource, XDG_TOPLEVEL_ERROR_INVALID_PARENT,
                "invalid parent toplevel" );
            return;
        }

        for ( XdgToplevel *ancestor = parent; ancestor; ancestor = ancestor->m_parent )
        {
            if ( ancestor == this )
            {
                wl_resource_post_error( m_resource, XDG_TOPLEVEL_ERROR_INVALID_PARENT,
                    "toplevel cannot be an ancestor of itself" );
                return;
            }
        }

        SetParentInternal( parent );

        NotifyObservers( m_observers, [&]( IXdgToplevelObserver &observer )
        {
            observer.OnSetParent( *this );
        } );
    }

    void XdgToplevel::wire_set_title( const char *title )
    {
        m_title = title ? title : "";
        NotifyObservers( m_observers, [&]( IXdgToplevelObserver &observer )
        {
            observer.OnSetTitle( *this );
        } );
    }

    void XdgToplevel::wire_set_app_id( const char *appId )
    {
        m_appId = appId ? appId : "";
        NotifyObservers( m_observers, [&]( IXdgToplevelObserver &observer )
        {
            observer.OnSetAppId( *this );
        } );
    }

    void XdgToplevel::wire_show_window_menu( wl_resource *seatResource, u32 serial, i32 x, i32 y )
    {
        if ( !m_base || !m_base->IsConfigured() )
        {
            wl_resource_post_error( m_base ? m_base->GetResource() : m_resource,
                XDG_SURFACE_ERROR_NOT_CONSTRUCTED, "surface has not been configured yet" );
            return;
        }

        NotifyObservers( m_observers, [&]( IXdgToplevelObserver &observer )
        {
            observer.OnRequestShowWindowMenu( *this, seatResource, serial, x, y );
        } );
    }

    void XdgToplevel::wire_move( wl_resource *seatResource, u32 serial )
    {
        if ( !m_base || !m_base->IsConfigured() )
        {
            wl_resource_post_error( m_base ? m_base->GetResource() : m_resource,
                XDG_SURFACE_ERROR_NOT_CONSTRUCTED, "surface has not been configured yet" );
            return;
        }

        NotifyObservers( m_observers, [&]( IXdgToplevelObserver &observer )
        {
            observer.OnRequestMove( *this, seatResource, serial );
        } );
    }

    void XdgToplevel::wire_resize( wl_resource *seatResource, u32 serial, u32 edges )
    {
        u32 baseVersion = m_base ? m_base->GetVersion() : m_version;
        if ( !xdg_toplevel_resize_edge_is_valid( edges, baseVersion ) )
        {
            wl_resource_post_error( m_base ? m_base->GetResource() : m_resource,
                XDG_TOPLEVEL_ERROR_INVALID_RESIZE_EDGE, "invalid resize_edge value %u", edges );
            return;
        }

        if ( !m_base || !m_base->IsConfigured() )
        {
            wl_resource_post_error( m_base ? m_base->GetResource() : m_resource,
                XDG_SURFACE_ERROR_NOT_CONSTRUCTED, "surface has not been configured yet" );
            return;
        }

        NotifyObservers( m_observers, [&]( IXdgToplevelObserver &observer )
        {
            observer.OnRequestResize( *this, seatResource, serial, edges );
        } );
    }

    void XdgToplevel::wire_set_max_size( i32 width, i32 height )
    {
        m_pendingLimits.maxWidth = width;
        m_pendingLimits.maxHeight = height;
    }

    void XdgToplevel::wire_set_min_size( i32 width, i32 height )
    {
        m_pendingLimits.minWidth = width;
        m_pendingLimits.minHeight = height;
    }

    void XdgToplevel::wire_set_maximized()
    {
        m_requested.maximized = true;
        NotifyObservers( m_observers, [&]( IXdgToplevelObserver &observer )
        {
            observer.OnRequestMaximize( *this );
        } );
    }

    void XdgToplevel::wire_unset_maximized()
    {
        m_requested.maximized = false;
        NotifyObservers( m_observers, [&]( IXdgToplevelObserver &observer )
        {
            observer.OnRequestMaximize( *this );
        } );
    }

    void XdgToplevel::wire_set_fullscreen( wl_resource *outputResource )
    {
        WaylandOutput *output = nullptr;
        if ( outputResource )
        {
            if ( WlOutput *wlOutput = WlOutput::TryFromResource( outputResource ) )
                output = wlOutput->GetOutput();
        }

        StoreFullscreenRequested( true, output );
        NotifyObservers( m_observers, [&]( IXdgToplevelObserver &observer )
        {
            observer.OnRequestFullscreen( *this );
        } );
    }

    void XdgToplevel::wire_unset_fullscreen()
    {
        StoreFullscreenRequested( false, nullptr );
        NotifyObservers( m_observers, [&]( IXdgToplevelObserver &observer )
        {
            observer.OnRequestFullscreen( *this );
        } );
    }

    void XdgToplevel::wire_set_minimized()
    {
        m_requested.minimized = true;
        NotifyObservers( m_observers, [&]( IXdgToplevelObserver &observer )
        {
            observer.OnRequestMinimize( *this );
        } );
    }

    u32 XdgToplevel::SetSize( i32 width, i32 height )
    {
        m_scheduled.width = width;
        m_scheduled.height = height;
        return ( m_base && m_base->IsInitialized() ) ? m_base->ScheduleConfigure() : 0;
    }

    u32 XdgToplevel::SetMaximized( bool maximized )
    {
        m_scheduled.maximized = maximized;
        return ( m_base && m_base->IsInitialized() ) ? m_base->ScheduleConfigure() : 0;
    }

    u32 XdgToplevel::SetFullscreen( bool fullscreen )
    {
        m_scheduled.fullscreen = fullscreen;
        return ( m_base && m_base->IsInitialized() ) ? m_base->ScheduleConfigure() : 0;
    }

    u32 XdgToplevel::SetResizing( bool resizing )
    {
        m_scheduled.resizing = resizing;
        return ( m_base && m_base->IsInitialized() ) ? m_base->ScheduleConfigure() : 0;
    }

    u32 XdgToplevel::SetActivated( bool activated )
    {
        m_scheduled.activated = activated;
        return ( m_base && m_base->IsInitialized() ) ? m_base->ScheduleConfigure() : 0;
    }

    u32 XdgToplevel::SetTiled( u32 tiled )
    {
        m_scheduled.tiled = tiled;
        return ( m_base && m_base->IsInitialized() ) ? m_base->ScheduleConfigure() : 0;
    }

    u32 XdgToplevel::SetSuspended( bool suspended )
    {
        m_scheduled.suspended = suspended;
        return ( m_base && m_base->IsInitialized() ) ? m_base->ScheduleConfigure() : 0;
    }

    u32 XdgToplevel::SetBounds( i32 width, i32 height )
    {
        m_scheduled.boundsWidth = width;
        m_scheduled.boundsHeight = height;
        m_scheduled.hasBounds = true;
        return ( m_base && m_base->IsInitialized() ) ? m_base->ScheduleConfigure() : 0;
    }

    u32 XdgToplevel::SetWmCapabilities( u32 capabilities )
    {
        m_scheduled.wmCapabilities = capabilities;
        m_scheduled.hasWmCapabilities = true;
        return ( m_base && m_base->IsInitialized() ) ? m_base->ScheduleConfigure() : 0;
    }

    void XdgToplevel::SendClose()
    {
        if ( IsAlive() )
            xdg_toplevel_send_close( m_resource );
    }

    bool XdgToplevel::ValidateCommit()
    {
        if ( m_pendingLimits.minWidth < 0 || m_pendingLimits.minHeight < 0 ||
             m_pendingLimits.maxWidth < 0 || m_pendingLimits.maxHeight < 0 ||
             ( m_pendingLimits.maxWidth > 0 && m_pendingLimits.minWidth > m_pendingLimits.maxWidth ) ||
             ( m_pendingLimits.maxHeight > 0 && m_pendingLimits.minHeight > m_pendingLimits.maxHeight ) )
        {
            wl_resource_post_error( m_resource, XDG_TOPLEVEL_ERROR_INVALID_SIZE,
                "invalid toplevel min/max size bounds" );
            return false;
        }
        return true;
    }

    void XdgToplevel::CommitPendingState()
    {
        m_currentLimits = m_pendingLimits;
    }

    void XdgToplevel::ApplyAckedConfigure( const XdgToplevelConfigureState &state )
    {
        m_currentConfigure = state;
    }

    XdgToplevelConfigureState XdgToplevel::SendConfigureEvents()
    {
        XdgToplevelConfigureState sent = m_scheduled;

        if ( m_scheduled.hasWmCapabilities && m_version >= XDG_TOPLEVEL_WM_CAPABILITIES_SINCE_VERSION )
        {
            u32 caps[4];
            size_t count = 0;
            if ( m_scheduled.wmCapabilities & XdgWmCapabilityWindowMenu )
                caps[count++] = XDG_TOPLEVEL_WM_CAPABILITIES_WINDOW_MENU;
            if ( m_scheduled.wmCapabilities & XdgWmCapabilityMaximize )
                caps[count++] = XDG_TOPLEVEL_WM_CAPABILITIES_MAXIMIZE;
            if ( m_scheduled.wmCapabilities & XdgWmCapabilityFullscreen )
                caps[count++] = XDG_TOPLEVEL_WM_CAPABILITIES_FULLSCREEN;
            if ( m_scheduled.wmCapabilities & XdgWmCapabilityMinimize )
                caps[count++] = XDG_TOPLEVEL_WM_CAPABILITIES_MINIMIZE;

            wl_array capArray =
            {
                .size = count * sizeof( u32 ),
                .alloc = 0,
                .data = caps,
            };
            xdg_toplevel_send_wm_capabilities( m_resource, &capArray );
            m_scheduled.hasWmCapabilities = false;
        }

        if ( m_scheduled.hasBounds && m_version >= XDG_TOPLEVEL_CONFIGURE_BOUNDS_SINCE_VERSION )
        {
            xdg_toplevel_send_configure_bounds( m_resource, m_scheduled.boundsWidth, m_scheduled.boundsHeight );
            m_scheduled.hasBounds = false;
        }

        u32 states[10];
        size_t stateCount = 0;
        if ( m_scheduled.maximized )
            states[stateCount++] = XDG_TOPLEVEL_STATE_MAXIMIZED;
        if ( m_scheduled.fullscreen )
            states[stateCount++] = XDG_TOPLEVEL_STATE_FULLSCREEN;
        if ( m_scheduled.resizing )
            states[stateCount++] = XDG_TOPLEVEL_STATE_RESIZING;
        if ( m_scheduled.activated )
            states[stateCount++] = XDG_TOPLEVEL_STATE_ACTIVATED;
        if ( m_version >= XDG_TOPLEVEL_STATE_TILED_LEFT_SINCE_VERSION )
        {
            if ( m_scheduled.tiled & XdgTiledLeft )
                states[stateCount++] = XDG_TOPLEVEL_STATE_TILED_LEFT;
            if ( m_scheduled.tiled & XdgTiledRight )
                states[stateCount++] = XDG_TOPLEVEL_STATE_TILED_RIGHT;
            if ( m_scheduled.tiled & XdgTiledTop )
                states[stateCount++] = XDG_TOPLEVEL_STATE_TILED_TOP;
            if ( m_scheduled.tiled & XdgTiledBottom )
                states[stateCount++] = XDG_TOPLEVEL_STATE_TILED_BOTTOM;
        }
        if ( m_scheduled.suspended && m_version >= XDG_TOPLEVEL_STATE_SUSPENDED_SINCE_VERSION )
            states[stateCount++] = XDG_TOPLEVEL_STATE_SUSPENDED;

        wl_array stateArray =
        {
            .size = stateCount * sizeof( u32 ),
            .alloc = 0,
            .data = states,
        };
        xdg_toplevel_send_configure( m_resource, m_scheduled.width, m_scheduled.height, &stateArray );

        return sent;
    }

    void XdgToplevel::StoreFullscreenRequested( bool fullscreen, WaylandOutput *output )
    {
        if ( m_requested.fullscreenOutput )
            m_requested.fullscreenOutput->RemoveObserver( this );

        m_requested.fullscreen = fullscreen;
        m_requested.fullscreenOutput = output;
        if ( m_requested.fullscreenOutput )
            m_requested.fullscreenOutput->AddObserver( this );
    }

    void XdgToplevel::SetParentInternal( XdgToplevel *parent )
    {
        if ( m_parent == parent )
            return;

        if ( m_parent )
            std::erase( m_parent->m_children, this );

        m_parent = parent;
        if ( m_parent )
            m_parent->m_children.push_back( this );
    }

    void XdgToplevel::ClearChildren()
    {
        for ( XdgToplevel *child : m_children )
            child->m_parent = nullptr;
        m_children.clear();
    }

    void XdgToplevel::Reset()
    {
        SetParentInternal( nullptr );
        ClearChildren();
        StoreFullscreenRequested( false, nullptr );
        m_requested = {};
        m_pendingLimits = {};
        m_currentLimits = {};
        m_currentConfigure = {};
        m_title.clear();
        m_appId.clear();
        m_scheduled.hasWmCapabilities = m_version >= XDG_TOPLEVEL_WM_CAPABILITIES_SINCE_VERSION;
    }

    void XdgToplevel::UnlinkFromBase()
    {
        if ( m_base )
        {
            if ( m_base->m_toplevel == this )
                m_base->m_toplevel = nullptr;
            m_base = nullptr;
        }
    }


    XdgPopup::XdgPopup( WaylandResourceDesc desc, XdgSurface *base, IXdgPopupParent *parent, const XdgPositionerRules &rules )
        : WaylandResource{ desc }
        , m_base{ base }
        , m_rules{ rules }
        , m_scheduledGeometry{ rules.GetGeometry() }
        , m_currentGeometry{ m_scheduledGeometry }
    {
        if ( parent )
            SetParent( parent );
    }

    XdgPopup::~XdgPopup()
    {
        ClearParent();
        UnlinkFromBase();
    }

    XdgPopup *XdgPopup::TryFromResource( wl_resource *resource )
    {
        if ( !resource || !wl_resource_instance_of( resource, &xdg_popup_interface, &Implementation ) )
            return nullptr;
        return WaylandResource::FromWlResource<XdgPopup>( resource );
    }

    XdgPopup *XdgPopup::TryFromSurface( WlSurface *surface )
    {
        XdgSurface *xdgSurface = XdgSurface::TryFromSurface( surface );
        if ( !xdgSurface || xdgSurface->GetRoleType() != XdgSurface::Role::Popup )
            return nullptr;
        return xdgSurface->GetPopup();
    }

    void XdgPopup::OnResourceDestroyed()
    {
        DismissChildren();

        if ( m_base )
            m_base->Unmap();

        ClearParent();

        NotifyObservers( m_observers, [&]( IXdgPopupObserver &observer )
        {
            observer.OnDestroy( *this );
        } );

        UnlinkFromBase();
    }

    void XdgPopup::AddObserver( IXdgPopupObserver *observer )
    {
        if ( observer && !std::ranges::contains( m_observers, observer ) )
            m_observers.push_back( observer );
    }

    void XdgPopup::RemoveObserver( IXdgPopupObserver *observer )
    {
        std::erase( m_observers, observer );
    }

    bool XdgPopup::SetParent( IXdgPopupParent *parent )
    {
        if ( m_parent || !parent || !parent->GetPopupParentSurface() || !m_base || m_sentPopupDone )
            return false;

        m_parent = parent;
        m_parent->AddPopup( this );
        return true;
    }

    void XdgPopup::ClearParent()
    {
        if ( m_parent )
        {
            m_parent->RemovePopup( this );
            m_parent = nullptr;
        }
    }

    void XdgPopup::wire_destroy()
    {
        if ( m_base && !m_base->GetPopups().empty() )
        {
            wl_resource *errResource = m_base->GetWmBaseResource();
            wl_resource_post_error( errResource ? errResource : m_resource,
                XDG_WM_BASE_ERROR_NOT_THE_TOPMOST_POPUP,
                "xdg_popup was destroyed while it was not the topmost popup" );
            return;
        }

        DestroyResource();
    }

    void XdgPopup::wire_grab( wl_resource *seatResource, u32 serial )
    {
        if ( m_base && m_base->IsMapped() )
        {
            wl_resource_post_error( m_resource, XDG_POPUP_ERROR_INVALID_GRAB,
                "xdg_popup is already mapped" );
            return;
        }

        if ( !IsTopmostForGrab() )
        {
            wl_resource *errResource = m_base ? m_base->GetWmBaseResource() : nullptr;
            wl_resource_post_error( errResource ? errResource : m_resource,
                XDG_WM_BASE_ERROR_NOT_THE_TOPMOST_POPUP,
                "xdg_popup is not the topmost popup" );
            return;
        }

        m_grabRequested = true;
        NotifyObservers( m_observers, [&]( IXdgPopupObserver &observer )
        {
            observer.OnRequestGrab( *this, seatResource, serial );
        } );
    }

    void XdgPopup::wire_reposition( wl_resource *positionerResource, u32 token )
    {
        XdgPositioner *positioner = XdgPositioner::TryFromResource( positionerResource );
        if ( !positioner || !positioner->GetRules().IsComplete() )
        {
            wl_resource *errResource = m_base ? m_base->GetWmBaseResource() : nullptr;
            wl_resource_post_error( errResource ? errResource : m_resource,
                XDG_WM_BASE_ERROR_INVALID_POSITIONER, "positioner object is not complete" );
            return;
        }

        m_rules = positioner->GetRules();
        m_scheduledGeometry = m_rules.GetGeometry();
        m_hasRepositionToken = true;
        m_repositionToken = token;

        NotifyObservers( m_observers, [&]( IXdgPopupObserver &observer )
        {
            observer.OnReposition( *this );
        } );

        if ( m_base )
            m_base->ScheduleConfigure();
    }

    void XdgPopup::SendPopupDone()
    {
        DismissChildren();

        if ( IsAlive() && !m_sentPopupDone )
        {
            m_sentPopupDone = true;
            xdg_popup_send_popup_done( m_resource );
        }

        if ( m_base && m_base->IsMapped() )
            m_base->Unmap();

        ClearParent();
    }

    void XdgPopup::GetPosition( double *sx, double *sy ) const
    {
        if ( !m_parent || !m_base )
        {
            if ( sx )
                *sx = 0.0;
            if ( sy )
                *sy = 0.0;
            return;
        }

        XdgBox parentGeom = m_parent->GetPopupParentGeometry();
        XdgBox baseGeom = m_base->GetGeometry();
        if ( sx )
            *sx = parentGeom.x + m_currentGeometry.x - baseGeom.x;
        if ( sy )
            *sy = parentGeom.y + m_currentGeometry.y - baseGeom.y;
    }

    bool XdgPopup::ValidateCommit()
    {
        if ( !m_parent )
        {
            wl_resource_post_error( m_base ? m_base->GetResource() : m_resource,
                XDG_SURFACE_ERROR_NOT_CONSTRUCTED, "xdg_popup has no parent" );
            return false;
        }
        return true;
    }

    bool XdgPopup::IsTopmostForGrab() const
    {
        if ( m_base && !m_base->GetPopups().empty() )
            return false;

        if ( m_parent )
        {
            XdgPopup *topmost = m_parent->GetTopmostPopup();
            if ( topmost && topmost != this )
                return false;
        }

        return true;
    }

    void XdgPopup::ApplyAckedConfigure( const ConfigureState &state )
    {
        m_currentGeometry = state.geometry;
        m_currentReactive = state.reactive;
    }

    XdgPopup::ConfigureState XdgPopup::SendConfigureEvents()
    {
        if ( m_hasRepositionToken && m_version >= XDG_POPUP_REPOSITIONED_SINCE_VERSION )
        {
            xdg_popup_send_repositioned( m_resource, m_repositionToken );
            m_hasRepositionToken = false;
        }

        xdg_popup_send_configure(
            m_resource,
            m_scheduledGeometry.x,
            m_scheduledGeometry.y,
            m_scheduledGeometry.width,
            m_scheduledGeometry.height );

        return { m_scheduledGeometry, m_rules.reactive };
    }

    void XdgPopup::Reset()
    {
        m_grabRequested = false;
        m_hasRepositionToken = false;
        m_repositionToken = 0;
    }

    void XdgPopup::DismissChildren()
    {
        if ( m_base )
            m_base->DismissPopups();
    }

    void XdgPopup::UnlinkFromBase()
    {
        if ( m_base )
        {
            if ( m_base->m_popup == this )
                m_base->m_popup = nullptr;
            m_base = nullptr;
        }
    }


    XdgSurface::XdgSurface( WaylandResourceDesc desc, XdgWmBase *wmBase, WlSurface *surface )
        : WaylandResource{ desc }
        , IWaylandSurfaceRole{ surface, k_RoleName }
        , m_wmBase{ wmBase }
        , m_surface{ surface }
    {
        if ( m_wmBase )
            m_wmBase->m_surfaces.push_back( this );
    }

    XdgSurface::~XdgSurface()
    {
        DismissPopups();
        CleanupSurface();
    }

    XdgSurface *XdgSurface::TryFromResource( wl_resource *resource )
    {
        if ( !resource || !wl_resource_instance_of( resource, &xdg_surface_interface, &Implementation ) )
            return nullptr;
        return WaylandResource::FromWlResource<XdgSurface>( resource );
    }

    XdgSurface *XdgSurface::TryFromSurface( WlSurface *surface )
    {
        if ( !surface )
            return nullptr;

        IWaylandSurfaceRole *role = surface->GetRole();
        const char *roleName = surface->GetRoleName();
        if ( !role || !roleName || std::string_view{ roleName } != k_RoleName )
            return nullptr;

        return static_cast<XdgSurface *>( role );
    }

    void XdgSurface::OnResourceDestroyed()
    {
        DismissPopups();
        CleanupSurface();
    }

    void XdgSurface::OnSurfaceDestroyed()
    {
        CleanupSurface();
    }

    bool XdgSurface::OnClientCommit()
    {
        if ( m_cleanedUp || !m_surface || ( m_popup && m_popup->IsDismissed() ) )
            return false;

        if ( m_roleType == Role::None || ( !m_toplevel && !m_popup ) )
        {
            wl_resource_post_error( m_resource, XDG_SURFACE_ERROR_NOT_CONSTRUCTED,
                "xdg_surface must have a role object" );
            return true;
        }

        if ( !m_configured && m_surface->WillHaveBufferOnCommit() )
        {
            wl_resource_post_error( m_resource, XDG_SURFACE_ERROR_UNCONFIGURED_BUFFER,
                "xdg_surface has never been configured" );
            return true;
        }

        if ( m_toplevel && !m_toplevel->ValidateCommit() )
            return true;

        if ( m_popup && !m_popup->ValidateCommit() )
            return true;

        return false;
    }

    void XdgSurface::OnCommit()
    {
        if ( m_cleanedUp || m_roleType == Role::None || ( !m_toplevel && !m_popup ) || !m_surface || ( m_popup && m_popup->IsDismissed() ) )
            return;

        if ( m_hasPendingConfigure )
        {
            m_currentConfigure = m_pendingConfigure;
            m_hasPendingConfigure = false;
            if ( m_toplevel )
                m_toplevel->ApplyAckedConfigure( m_currentConfigure.toplevel );
            else if ( m_popup )
                m_popup->ApplyAckedConfigure( m_currentConfigure.popup );
        }

        if ( m_hasPendingGeometry )
        {
            m_currentGeometry = m_pendingGeometry;
            m_hasCurrentGeometry = true;
            m_hasPendingGeometry = false;
        }

        if ( m_toplevel )
            m_toplevel->CommitPendingState();

        bool hasBuffer = m_surface->HasBuffer();
        if ( m_mapped && !hasBuffer )
        {
            Unmap();
        }
        else
        {
            m_initialCommit = !m_initialized;
            m_initialized = true;
            UpdateGeometry();
        }

        if ( !m_mapped && hasBuffer && m_configured )
        {
            m_mapped = true;
            UpdateGeometry();
            NotifyObservers( m_observers, [&]( IXdgSurfaceObserver &observer )
            {
                observer.OnMap( *this );
            } );
        }

        NotifyObservers( m_observers, [&]( IXdgSurfaceObserver &observer )
        {
            observer.OnCommit( *this );
        } );
    }

    void XdgSurface::AddPopup( XdgPopup *popup )
    {
        if ( popup && !std::ranges::contains( m_popups, popup ) )
            m_popups.push_back( popup );
    }

    void XdgSurface::RemovePopup( XdgPopup *popup )
    {
        std::erase( m_popups, popup );
    }

    XdgPopup *XdgSurface::GetTopmostPopup() const
    {
        return m_popups.empty() ? nullptr : m_popups.back();
    }

    void XdgSurface::AddObserver( IXdgSurfaceObserver *observer )
    {
        if ( observer && !std::ranges::contains( m_observers, observer ) )
            m_observers.push_back( observer );
    }

    void XdgSurface::RemoveObserver( IXdgSurfaceObserver *observer )
    {
        std::erase( m_observers, observer );
    }

    void XdgSurface::wire_destroy()
    {
        if ( m_toplevel || m_popup )
        {
            wl_resource_post_error( m_resource, XDG_SURFACE_ERROR_DEFUNCT_ROLE_OBJECT,
                "xdg_surface was destroyed before its role object" );
            return;
        }

        DestroyResource();
    }

    void XdgSurface::wire_get_toplevel( u32 id )
    {
        if ( m_cleanedUp )
            return;

        if ( m_roleType != Role::None )
        {
            wl_resource *errResource = GetWmBaseResource();
            wl_resource_post_error( errResource ? errResource : m_resource, XDG_WM_BASE_ERROR_ROLE,
                "xdg_surface already has a role assigned" );
            return;
        }

        XdgToplevel *toplevel = WaylandResource::Create<XdgToplevel>( GetClient(), m_version, id, this );
        if ( !toplevel )
            return;

        m_roleType = Role::Toplevel;
        m_toplevel = toplevel;

        if ( m_wmBase && m_wmBase->GetShell() )
            m_wmBase->GetShell()->NotifyNewToplevel( *toplevel );
    }

    void XdgSurface::wire_get_popup( u32 id, wl_resource *parentResource, wl_resource *positionerResource )
    {
        if ( m_cleanedUp )
            return;

        wl_resource *errResource = GetWmBaseResource();
        if ( !errResource )
            errResource = m_resource;

        if ( m_roleType != Role::None )
        {
            wl_resource_post_error( errResource, XDG_WM_BASE_ERROR_ROLE,
                "xdg_surface already has a role assigned" );
            return;
        }

        XdgPositioner *positioner = XdgPositioner::TryFromResource( positionerResource );
        if ( !positioner || !positioner->GetRules().IsComplete() )
        {
            wl_resource_post_error( errResource, XDG_WM_BASE_ERROR_INVALID_POSITIONER,
                "positioner object is not complete" );
            return;
        }

        XdgSurface *parent = nullptr;
        if ( parentResource )
        {
            parent = TryFromResource( parentResource );
            if ( !parent || parent->m_cleanedUp || parent == this || parent->m_roleType == Role::None || ( !parent->m_toplevel && !parent->m_popup ) )
            {
                wl_resource_post_error( errResource, XDG_WM_BASE_ERROR_INVALID_POPUP_PARENT,
                    "invalid xdg_popup parent surface" );
                return;
            }
        }

        XdgPopup *popup = WaylandResource::Create<XdgPopup>( GetClient(), m_version, id, this, parent, positioner->GetRules() );
        if ( !popup )
            return;

        m_roleType = Role::Popup;
        m_popup = popup;

        if ( m_wmBase && m_wmBase->GetShell() )
            m_wmBase->GetShell()->NotifyNewPopup( *popup );
    }

    void XdgSurface::wire_set_window_geometry( i32 x, i32 y, i32 width, i32 height )
    {
        if ( m_cleanedUp || ( m_popup && m_popup->IsDismissed() ) )
            return;

        if ( m_roleType == Role::None || ( !m_toplevel && !m_popup ) )
        {
            wl_resource_post_error( m_resource, XDG_SURFACE_ERROR_NOT_CONSTRUCTED,
                "xdg_surface must have a role" );
            return;
        }

        if ( width <= 0 || height <= 0 )
        {
            wl_resource_post_error( m_resource, XDG_SURFACE_ERROR_INVALID_SIZE,
                "window geometry width and height must be positive" );
            return;
        }

        m_pendingGeometry = { x, y, width, height };
        m_hasPendingGeometry = true;
    }

    void XdgSurface::wire_ack_configure( u32 serial )
    {
        if ( m_cleanedUp || ( m_popup && m_popup->IsDismissed() ) )
            return;

        if ( m_roleType == Role::None || ( !m_toplevel && !m_popup ) )
        {
            wl_resource_post_error( m_resource, XDG_SURFACE_ERROR_NOT_CONSTRUCTED,
                "xdg_surface must have a role" );
            return;
        }

        auto iter = std::ranges::find( m_configureList, serial, &Configure::serial );
        if ( iter == m_configureList.end() )
        {
            wl_resource *errResource = GetWmBaseResource();
            wl_resource_post_error( errResource ? errResource : m_resource,
                XDG_WM_BASE_ERROR_INVALID_SURFACE_STATE,
                "wrong configure serial: %u", serial );
            return;
        }

        m_pendingConfigure = *iter;
        m_hasPendingConfigure = true;
        m_configureList.erase( m_configureList.begin(), iter + 1 );
        m_configured = true;
    }

    u32 XdgSurface::ScheduleConfigure()
    {
        if ( m_cleanedUp || !IsAlive() || !m_surface || ( !m_toplevel && !m_popup ) )
            return 0;

        if ( !m_idleSource )
        {
            WaylandDisplay *display = GetDisplay();
            if ( !display || !display->GetEventLoop() )
                return 0;

            m_scheduledSerial = display->NextSerial();
            m_idleSource = wl_event_loop_add_idle( display->GetEventLoop(), OnIdleConfigure, this );
            if ( !m_idleSource )
            {
                m_scheduledSerial = 0;
                wl_client_post_no_memory( GetClient() );
                return 0;
            }
        }

        return m_scheduledSerial;
    }

    u32 XdgSurface::SendConfigure()
    {
        if ( m_cleanedUp || !IsAlive() || !m_surface || ( !m_toplevel && !m_popup ) )
            return 0;

        CancelIdleConfigure();

        WaylandDisplay *display = GetDisplay();
        if ( !display )
            return 0;

        u32 serial = m_scheduledSerial ? std::exchange( m_scheduledSerial, 0u ) : display->NextSerial();

        Configure configure;
        configure.serial = serial;
        if ( m_toplevel )
            configure.toplevel = m_toplevel->SendConfigureEvents();
        else if ( m_popup )
            configure.popup = m_popup->SendConfigureEvents();

        m_configureList.push_back( configure );
        xdg_surface_send_configure( m_resource, serial );
        return serial;
    }

    XdgBox XdgSurface::GetGeometry() const
    {
        return m_geometry;
    }

    void XdgSurface::ForEachPopupSurface( const std::function<void( WlSurface *, i32, i32 )> &fn ) const
    {
        ForEachPopupSurfaceAt( 0, 0, fn );
    }

    void XdgSurface::ForEachPopupSurfaceAt( i32 ox, i32 oy, const std::function<void( WlSurface *, i32, i32 )> &fn ) const
    {
        for ( XdgPopup *popup : m_popups )
        {
            if ( !popup->m_base || !popup->m_base->IsMapped() || !popup->m_base->GetSurface() )
                continue;

            double popupX = 0.0;
            double popupY = 0.0;
            popup->GetPosition( &popupX, &popupY );

            i32 baseX = ox + static_cast<i32>( popupX );
            i32 baseY = oy + static_cast<i32>( popupY );
            popup->m_base->GetSurface()->ForEachSurface( [&]( WlSurface *sub, i32 x, i32 y )
            {
                fn( sub, baseX + x, baseY + y );
            } );
            popup->m_base->ForEachPopupSurfaceAt( baseX, baseY, fn );
        }
    }

    WlSurface *XdgSurface::PopupSurfaceAt( double sx, double sy, double *subX, double *subY ) const
    {
        for ( auto it = m_popups.rbegin(); it != m_popups.rend(); ++it )
        {
            XdgPopup *popup = *it;
            if ( !popup->m_base || !popup->m_base->IsMapped() )
                continue;

            double popupX = 0.0;
            double popupY = 0.0;
            popup->GetPosition( &popupX, &popupY );

            if ( WlSurface *hit = popup->m_base->SurfaceAt( sx - popupX, sy - popupY, subX, subY ) )
                return hit;
        }

        return nullptr;
    }

    WlSurface *XdgSurface::SurfaceAt( double sx, double sy, double *subX, double *subY ) const
    {
        if ( WlSurface *popupHit = PopupSurfaceAt( sx, sy, subX, subY ) )
            return popupHit;

        return m_surface ? m_surface->SurfaceAt( sx, sy, subX, subY ) : nullptr;
    }

    void XdgSurface::OnIdleConfigure( void *data )
    {
        XdgSurface *self = static_cast<XdgSurface *>( data );
        self->m_idleSource = nullptr;
        if ( self->IsAlive() )
            self->SendConfigure();
    }

    void XdgSurface::CancelIdleConfigure()
    {
        if ( m_idleSource )
        {
            wl_event_source_remove( m_idleSource );
            m_idleSource = nullptr;
        }
    }

    void XdgSurface::DismissPopups()
    {
        std::vector<PrivateRc<XdgPopup>> popups;
        popups.reserve( m_popups.size() );
        for ( XdgPopup *popup : m_popups )
            popups.emplace_back( popup );

        for ( const PrivateRc<XdgPopup> &popup : popups )
        {
            if ( std::ranges::contains( m_popups, popup.get() ) )
                popup->SendPopupDone();
        }
        m_popups.clear();
    }

    void XdgSurface::UpdateGeometry()
    {
        XdgBox extents = m_surface ? m_surface->GetExtents() : XdgBox{};
        if ( m_hasCurrentGeometry )
        {
            XdgBox intersected = IntersectBoxes( extents, m_currentGeometry );
            m_geometry = intersected.IsEmpty() ? m_currentGeometry : intersected;
        }
        else
        {
            m_geometry = extents;
        }
    }

    void XdgSurface::Unmap()
    {
        DismissPopups();

        bool wasMapped = std::exchange( m_mapped, false );
        m_initialized = false;
        m_initialCommit = false;
        m_configured = false;
        m_hasPendingConfigure = false;
        m_configureList.clear();
        CancelIdleConfigure();
        m_scheduledSerial = 0;

        m_hasPendingGeometry = false;
        m_hasCurrentGeometry = false;
        m_pendingGeometry = {};
        m_currentGeometry = {};
        m_geometry = {};

        if ( m_toplevel )
            m_toplevel->Reset();
        if ( m_popup )
            m_popup->Reset();

        if ( wasMapped )
        {
            NotifyObservers( m_observers, [&]( IXdgSurfaceObserver &observer )
            {
                observer.OnUnmap( *this );
            } );
        }
    }

    void XdgSurface::CleanupSurface()
    {
        if ( m_cleanedUp )
            return;
        m_cleanedUp = true;

        Unmap();

        if ( m_wmBase )
        {
            std::erase( m_wmBase->m_surfaces, this );
            m_wmBase = nullptr;
        }

        if ( m_toplevel )
        {
            m_toplevel->UnlinkFromBase();
            m_toplevel = nullptr;
        }

        if ( m_popup )
        {
            m_popup->ClearParent();
            m_popup->UnlinkFromBase();
            m_popup = nullptr;
        }

        NotifyObservers( m_observers, [&]( IXdgSurfaceObserver &observer )
        {
            observer.OnDestroy( *this );
        } );

        DetachRole();
        m_surface = nullptr;
    }

    wl_resource *XdgSurface::GetWmBaseResource() const
    {
        return ( m_wmBase && m_wmBase->IsAlive() ) ? m_wmBase->GetResource() : nullptr;
    }


    XdgWmBase::XdgWmBase( WaylandResourceDesc desc, XdgShell *shell )
        : WaylandResource{ desc }
        , m_shell{ shell }
    {
        if ( m_shell )
            m_shell->m_clients.push_back( this );
    }

    XdgWmBase::~XdgWmBase()
    {
        OnResourceDestroyed();
    }

    XdgWmBase *XdgWmBase::TryFromResource( wl_resource *resource )
    {
        if ( !resource || !wl_resource_instance_of( resource, &xdg_wm_base_interface, &Implementation ) )
            return nullptr;
        return WaylandResource::FromWlResource<XdgWmBase>( resource );
    }

    void XdgWmBase::OnResourceDestroyed()
    {
        for ( XdgSurface *surface : m_surfaces )
            surface->m_wmBase = nullptr;
        m_surfaces.clear();

        if ( m_shell )
        {
            std::erase( m_shell->m_clients, this );
            m_shell = nullptr;
        }
    }

    void XdgWmBase::wire_destroy()
    {
        if ( !m_surfaces.empty() )
        {
            wl_resource_post_error( m_resource, XDG_WM_BASE_ERROR_DEFUNCT_SURFACES,
                "xdg_wm_base was destroyed before its surfaces" );
            return;
        }

        DestroyResource();
    }

    void XdgWmBase::wire_create_positioner( u32 id )
    {
        WaylandResource::Create<XdgPositioner>( GetClient(), m_version, id );
    }

    void XdgWmBase::wire_get_xdg_surface( u32 id, wl_resource *surfaceResource )
    {
        WlSurface *surface = WaylandResource::FromWlResource<WlSurface>( surfaceResource );
        if ( !surface || !surface->CanSetRole( XdgSurface::k_RoleName ) )
        {
            wl_resource_post_error( m_resource, XDG_WM_BASE_ERROR_ROLE,
                "wl_surface@%u already has a role", wl_resource_get_id( surfaceResource ) );
            return;
        }

        if ( surface->HasPendingOrCommittedBuffer() )
        {
            wl_resource_post_error( m_resource, XDG_SURFACE_ERROR_UNCONFIGURED_BUFFER,
                "xdg_surface must not have a buffer at creation" );
            return;
        }

        WaylandResource::Create<XdgSurface>( GetClient(), m_version, id, this, surface );
    }

    void XdgWmBase::wire_pong( u32 serial )
    {
        if ( m_shell )
            m_shell->NotifyPong( *this, serial );
    }

    u32 XdgWmBase::SendPing()
    {
        if ( !IsAlive() )
            return 0;

        WaylandDisplay *display = GetDisplay();
        if ( !display )
            return 0;

        u32 serial = display->NextSerial();
        xdg_wm_base_send_ping( m_resource, serial );
        return serial;
    }


    XdgShell::XdgShell( WaylandDisplay *display )
        : m_global{ WaylandGlobal::Create<XdgWmBase>( display->GetWlDisplay(), this ) }
    {
    }

    XdgShell::~XdgShell()
    {
        for ( XdgWmBase *client : m_clients )
            client->m_shell = nullptr;
        m_clients.clear();
    }

    void XdgShell::AddObserver( IXdgShellObserver *observer )
    {
        if ( observer && !std::ranges::contains( m_observers, observer ) )
            m_observers.push_back( observer );
    }

    void XdgShell::RemoveObserver( IXdgShellObserver *observer )
    {
        std::erase( m_observers, observer );
    }

    void XdgShell::NotifyNewToplevel( XdgToplevel &toplevel )
    {
        NotifyObservers( m_observers, [&]( IXdgShellObserver &observer )
        {
            observer.OnNewToplevel( toplevel );
        } );
    }

    void XdgShell::NotifyNewPopup( XdgPopup &popup )
    {
        NotifyObservers( m_observers, [&]( IXdgShellObserver &observer )
        {
            observer.OnNewPopup( popup );
        } );
    }

    void XdgShell::NotifyPong( XdgWmBase &wmBase, u32 serial )
    {
        NotifyObservers( m_observers, [&]( IXdgShellObserver &observer )
        {
            observer.OnPong( wmBase, serial );
        } );
    }

}
