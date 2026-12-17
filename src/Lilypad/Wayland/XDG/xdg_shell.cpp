#include <Lilypad/Wayland/XDG/xdg_shell.h>
#include <Lilypad/Wayland/Core/wl_seat.h>

#include <algorithm>
#include <atomic>

namespace lilypad
{

    struct XdgPopupGrab final : public ISeatGrab, public ISeatObserver
    {
        XdgShell *shell = nullptr;
        Seat *seat = nullptr;
        wl_client *client = nullptr;
        std::vector<XdgPopup *> popups;

        XdgPopupGrab( XdgShell *shell_, Seat *seat_ )
            : shell{ shell_ }
            , seat{ seat_ }
        {
            if ( seat )
                seat->AddObserver( this );
        }

        ~XdgPopupGrab() override
        {
            if ( seat )
            {
                seat->RemoveObserver( this );
                seat->EndGrab( this );
            }
        }

        wl_client *GetGrabClient() const override
        {
            return client;
        }

        WlSurface *GetGrabKeyboardFocus() const override
        {
            for ( auto it = popups.rbegin(); it != popups.rend(); ++it )
            {
                XdgSurface *base = ( *it )->m_base;
                if ( base && base->IsMapped() && base->GetSurface() && base->GetSurface()->IsAlive() )
                    return base->GetSurface();
            }
            return nullptr;
        }

        void OnGrabCancelled() override
        {
            std::vector<PrivateRc<XdgPopup>> toDismiss;
            toDismiss.reserve( popups.size() );
            for ( auto it = popups.rbegin(); it != popups.rend(); ++it )
            {
                ( *it )->m_grab = nullptr;
                toDismiss.emplace_back( *it );
            }
            popups.clear();
            client = nullptr;

            for ( const PrivateRc<XdgPopup> &popup : toDismiss )
                popup->SendPopupDone();
        }

        void OnSeatDestroyed( Seat & ) override
        {
            XdgShell *owner = shell;
            seat = nullptr;
            OnGrabCancelled();
            if ( owner )
                owner->RemovePopupGrab( this );
        }
    };

    namespace
    {

        XdgBox IntersectBoxes( const XdgBox &a, const XdgBox &b )
        {
            i64 ax1 = a.x;
            i64 ay1 = a.y;
            i64 ax2 = i64( a.x ) + i64( a.width );
            i64 ay2 = i64( a.y ) + i64( a.height );
            i64 bx1 = b.x;
            i64 by1 = b.y;
            i64 bx2 = i64( b.x ) + i64( b.width );
            i64 by2 = i64( b.y ) + i64( b.height );
            i64 x1 = std::max( ax1, bx1 );
            i64 y1 = std::max( ay1, by1 );
            i64 x2 = std::min( ax2, bx2 );
            i64 y2 = std::min( ay2, by2 );
            if ( x2 <= x1 || y2 <= y1 )
                return {};
            return {
                ClampI32( x1 ),
                ClampI32( y1 ),
                ClampI32( x2 - x1 ),
                ClampI32( y2 - y1 ),
            };
        }

    }

    void IXdgPopupParent::AddPopup( XdgPopup *popup )
    {
        if ( popup && !std::ranges::contains( m_popups, popup ) )
            m_popups.push_back( popup );
    }

    void IXdgPopupParent::RemovePopup( XdgPopup *popup )
    {
        std::erase( m_popups, popup );
    }

    void IXdgPopupParent::DismissPopups()
    {
        std::vector<PrivateRc<XdgPopup>> popups;
        popups.reserve( m_popups.size() );
        for ( XdgPopup *popup : m_popups )
            popups.emplace_back( popup );

        // A newer popup can belong to an older sibling's branch. Include
        // unmapped popups too, since they can already hold a grab.
        for ( size_t i = 0; i < popups.size(); ++i )
        {
            if ( XdgSurface *base = popups[i]->GetBase() )
            {
                for ( XdgPopup *child : base->GetPopups() )
                    popups.emplace_back( child );
            }
        }
        std::ranges::sort( popups, std::greater{}, []( const PrivateRc<XdgPopup> &popup )
        {
            return popup->GetCreateOrder();
        } );

        for ( const PrivateRc<XdgPopup> &popup : popups )
        {
            if ( popup->GetParent() )
                popup->SendPopupDone();
        }
    }

    void IXdgPopupParent::CollectPopupSurfaces( i64 ox, i64 oy, std::vector<PopupSurfaceEntry> &entries ) const
    {
        for ( XdgPopup *popup : m_popups )
        {
            XdgSurface *base = popup->GetBase();
            if ( !base || !base->IsMapped() || !base->GetSurface() )
                continue;

            double popupX = 0.0;
            double popupY = 0.0;
            popup->GetPosition( &popupX, &popupY );

            i64 baseX = ox + static_cast<i64>( popupX );
            i64 baseY = oy + static_cast<i64>( popupY );
            entries.push_back( { popup, baseX, baseY } );
            static_cast<const IXdgPopupParent *>( base )->CollectPopupSurfaces( baseX, baseY, entries );
        }
    }

    void IXdgPopupParent::ForEachPopupSurface( const std::function<void( WlSurface *, i32, i32 )> &fn ) const
    {
        std::vector<PopupSurfaceEntry> entries;
        CollectPopupSurfaces( 0, 0, entries );
        if ( entries.size() > 1 )
        {
            std::ranges::sort( entries, {}, []( const PopupSurfaceEntry &entry )
            {
                return entry.popup->GetCreateOrder();
            } );
        }

        for ( const PopupSurfaceEntry &entry : entries )
        {
            XdgSurface *base = entry.popup->GetBase();
            base->GetSurface()->ForEachSurface( [&]( WlSurface *sub, i32 x, i32 y )
            {
                fn( sub, ClampI32( entry.ox + x ), ClampI32( entry.oy + y ) );
            } );
        }
    }

    XdgBox XdgPositionerRules::GetGeometry() const
    {
        i64 x = offsetX;
        i64 y = offsetY;

        switch ( anchor )
        {
        case XDG_POSITIONER_ANCHOR_TOP:
        case XDG_POSITIONER_ANCHOR_TOP_LEFT:
        case XDG_POSITIONER_ANCHOR_TOP_RIGHT:
            y += anchorRect.y;
            break;
        case XDG_POSITIONER_ANCHOR_BOTTOM:
        case XDG_POSITIONER_ANCHOR_BOTTOM_LEFT:
        case XDG_POSITIONER_ANCHOR_BOTTOM_RIGHT:
            y += i64( anchorRect.y ) + i64( anchorRect.height );
            break;
        default:
            y += i64( anchorRect.y ) + i64( anchorRect.height ) / 2;
            break;
        }

        switch ( anchor )
        {
        case XDG_POSITIONER_ANCHOR_LEFT:
        case XDG_POSITIONER_ANCHOR_TOP_LEFT:
        case XDG_POSITIONER_ANCHOR_BOTTOM_LEFT:
            x += anchorRect.x;
            break;
        case XDG_POSITIONER_ANCHOR_RIGHT:
        case XDG_POSITIONER_ANCHOR_TOP_RIGHT:
        case XDG_POSITIONER_ANCHOR_BOTTOM_RIGHT:
            x += i64( anchorRect.x ) + i64( anchorRect.width );
            break;
        default:
            x += i64( anchorRect.x ) + i64( anchorRect.width ) / 2;
            break;
        }

        switch ( gravity )
        {
        case XDG_POSITIONER_GRAVITY_TOP:
        case XDG_POSITIONER_GRAVITY_TOP_LEFT:
        case XDG_POSITIONER_GRAVITY_TOP_RIGHT:
            y -= height;
            break;
        case XDG_POSITIONER_GRAVITY_BOTTOM:
        case XDG_POSITIONER_GRAVITY_BOTTOM_LEFT:
        case XDG_POSITIONER_GRAVITY_BOTTOM_RIGHT:
            break;
        default:
            y -= i64( height ) / 2;
            break;
        }

        switch ( gravity )
        {
        case XDG_POSITIONER_GRAVITY_LEFT:
        case XDG_POSITIONER_GRAVITY_TOP_LEFT:
        case XDG_POSITIONER_GRAVITY_BOTTOM_LEFT:
            x -= width;
            break;
        case XDG_POSITIONER_GRAVITY_RIGHT:
        case XDG_POSITIONER_GRAVITY_TOP_RIGHT:
        case XDG_POSITIONER_GRAVITY_BOTTOM_RIGHT:
            break;
        default:
            x -= i64( width ) / 2;
            break;
        }

        return { ClampI32( x ), ClampI32( y ), width, height };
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
        }
    }

    void XdgPositioner::wire_set_offset( i32 x, i32 y )
    {
        m_rules.offsetX = x;
        m_rules.offsetY = y;
    }

    void XdgPositioner::wire_set_reactive() {}
    void XdgPositioner::wire_set_parent_size( i32, i32 ) {}
    void XdgPositioner::wire_set_parent_configure( u32 ) {}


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
        else
            Reset();

        m_observers.Notify( [&]( IXdgToplevelObserver &observer )
        {
            observer.OnDestroy( *this );
        } );

        UnlinkFromBase();
    }

    void XdgToplevel::AddObserver( IXdgToplevelObserver *observer )
    {
        m_observers.Add( observer );
    }

    void XdgToplevel::RemoveObserver( IXdgToplevelObserver *observer )
    {
        m_observers.Remove( observer );
    }

    void XdgToplevel::wire_set_parent( wl_resource *parentResource )
    {
        XdgToplevel *parent = WaylandResource::TryFromWlResource<XdgToplevel>( parentResource );

        for ( XdgToplevel *ancestor = parent; ancestor; ancestor = ancestor->m_parent )
        {
            if ( ancestor == this )
            {
                wl_resource_post_error( m_resource, XDG_TOPLEVEL_ERROR_INVALID_PARENT,
                    "toplevel cannot be an ancestor of itself" );
                return;
            }
        }

        if ( parent && ( !parent->m_base || !parent->m_base->IsMapped() ) )
            parent = nullptr;

        SetParentInternal( parent );
    }

    void XdgToplevel::wire_set_title( const char * )
    {
    }

    void XdgToplevel::wire_set_app_id( const char * )
    {
    }

    void XdgToplevel::wire_show_window_menu( wl_resource *, u32, i32, i32 )
    {
        if ( !m_base )
            return;

        if ( !m_base->IsConfigured() )
        {
            wl_resource_post_error( m_base->GetResource(),
                XDG_SURFACE_ERROR_NOT_CONSTRUCTED, "surface has not been configured yet" );
            return;
        }
    }

    void XdgToplevel::wire_move( wl_resource *, u32 )
    {
        if ( !m_base )
            return;

        if ( !m_base->IsConfigured() )
        {
            wl_resource_post_error( m_base->GetResource(),
                XDG_SURFACE_ERROR_NOT_CONSTRUCTED, "surface has not been configured yet" );
            return;
        }
    }

    void XdgToplevel::wire_resize( wl_resource *, u32, u32 edges )
    {
        if ( !xdg_toplevel_resize_edge_is_valid( edges, m_version ) )
        {
            wl_resource_post_error( m_resource,
                XDG_TOPLEVEL_ERROR_INVALID_RESIZE_EDGE, "invalid resize_edge value %u", edges );
            return;
        }

        if ( !m_base )
            return;

        if ( !m_base->IsConfigured() )
        {
            wl_resource_post_error( m_base->GetResource(),
                XDG_SURFACE_ERROR_NOT_CONSTRUCTED, "surface has not been configured yet" );
            return;
        }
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
        m_observers.Notify( [&]( IXdgToplevelObserver &observer )
        {
            observer.OnRequestMaximize( *this );
        } );
    }

    void XdgToplevel::wire_unset_maximized()
    {
        m_requested.maximized = false;
        m_observers.Notify( [&]( IXdgToplevelObserver &observer )
        {
            observer.OnRequestMaximize( *this );
        } );
    }

    void XdgToplevel::wire_set_fullscreen( wl_resource * )
    {
        m_requested.fullscreen = true;
        m_observers.Notify( [&]( IXdgToplevelObserver &observer )
        {
            observer.OnRequestFullscreen( *this );
        } );
    }

    void XdgToplevel::wire_unset_fullscreen()
    {
        m_requested.fullscreen = false;
        m_observers.Notify( [&]( IXdgToplevelObserver &observer )
        {
            observer.OnRequestFullscreen( *this );
        } );
    }

    void XdgToplevel::wire_set_minimized()
    {
    }

    u32 XdgToplevel::ScheduleConfigureIfInitialized()
    {
        return ( m_base && m_base->IsInitialized() ) ? m_base->ScheduleConfigure() : 0;
    }

    u32 XdgToplevel::SetSize( i32 width, i32 height )
    {
        m_scheduled.width = width;
        m_scheduled.height = height;
        return ScheduleConfigureIfInitialized();
    }

    u32 XdgToplevel::SetMaximized( bool maximized )
    {
        m_scheduled.maximized = maximized;
        return ScheduleConfigureIfInitialized();
    }

    u32 XdgToplevel::SetFullscreen( bool fullscreen )
    {
        m_scheduled.fullscreen = fullscreen;
        return ScheduleConfigureIfInitialized();
    }

    u32 XdgToplevel::SetActivated( bool activated )
    {
        m_scheduled.activated = activated;
        return ScheduleConfigureIfInitialized();
    }

    u32 XdgToplevel::SetWmCapabilities( u32 capabilities )
    {
        m_scheduled.wmCapabilities = capabilities;
        m_scheduled.hasWmCapabilities = true;
        return ScheduleConfigureIfInitialized();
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

    void XdgToplevel::SendConfigureEvents()
    {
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

        u32 states[3];
        size_t stateCount = 0;
        if ( m_scheduled.maximized )
            states[stateCount++] = XDG_TOPLEVEL_STATE_MAXIMIZED;
        if ( m_scheduled.fullscreen )
            states[stateCount++] = XDG_TOPLEVEL_STATE_FULLSCREEN;
        if ( m_scheduled.activated )
            states[stateCount++] = XDG_TOPLEVEL_STATE_ACTIVATED;

        wl_array stateArray =
        {
            .size = stateCount * sizeof( u32 ),
            .alloc = 0,
            .data = states,
        };
        xdg_toplevel_send_configure( m_resource, m_scheduled.width, m_scheduled.height, &stateArray );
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

    void XdgToplevel::ReparentChildren( XdgToplevel *newParent )
    {
        while ( !m_children.empty() )
            m_children.back()->SetParentInternal( newParent );
    }

    void XdgToplevel::Reset()
    {
        XdgToplevel *grandparent = m_parent;
        SetParentInternal( nullptr );
        ReparentChildren( grandparent );
        m_requested = {};
        m_pendingLimits = {};
        bool savedActivated = m_scheduled.activated;
        u32 savedCaps = m_scheduled.wmCapabilities;
        m_scheduled = {};
        m_scheduled.activated = savedActivated;
        if ( m_version >= XDG_TOPLEVEL_WM_CAPABILITIES_SINCE_VERSION )
        {
            m_scheduled.hasWmCapabilities = true;
            m_scheduled.wmCapabilities = savedCaps;
        }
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
        , m_scheduledGeometry{ rules.GetGeometry() }
        , m_currentGeometry{ m_scheduledGeometry }
    {
        static std::atomic<u64> s_nextCreateOrder{ 0 };
        m_createOrder = s_nextCreateOrder.fetch_add( 1, std::memory_order_relaxed ) + 1;
        if ( parent )
            SetParent( parent );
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
        ReleaseGrab();
        DismissChildren();

        if ( m_base )
        {
            const bool wasMapped = m_base->IsMapped();
            m_base->Unmap();
            if ( !wasMapped && m_base->GetSurface() )
            {
                if ( m_sentPopupDone )
                    m_base->GetSurface()->DropCurrentBuffer();
                m_base->GetSurface()->NotifyUnmapped();
            }
        }

        ClearParent();
        UnlinkFromBase();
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

    bool XdgPopup::IsTopmost() const
    {
        if ( m_base && !m_base->GetPopups().empty() )
            return false;
        if ( m_grab && !m_grab->popups.empty() && m_grab->popups.back() != this )
            return false;
        return true;
    }

    void XdgPopup::wire_destroy()
    {
        if ( m_base && !IsTopmost() )
        {
            wl_resource_post_error( m_base->GetErrorResource(),
                XDG_WM_BASE_ERROR_NOT_THE_TOPMOST_POPUP,
                "xdg_popup was destroyed while it was not the topmost popup" );
            return;
        }

        DestroyResource();
    }

    void XdgPopup::wire_grab( wl_resource *seatResource, u32 )
    {
        // Match wlroots and do not reject grabs on serial mismatch.
        PrivateRc<XdgPopup> self{ this };

        if ( m_sentPopupDone || !m_base )
            return;

        if ( m_base->IsMapped() )
        {
            wl_resource_post_error( m_resource, XDG_POPUP_ERROR_INVALID_GRAB,
                "xdg_popup is already mapped" );
            return;
        }

        if ( !IsTopmost() )
        {
            wl_resource_post_error( m_base->GetErrorResource(),
                XDG_WM_BASE_ERROR_NOT_THE_TOPMOST_POPUP,
                "xdg_popup is not the topmost popup" );
            return;
        }

        WlSeat *wlSeat = WlSeat::TryFromResource( seatResource );
        Seat *seat = wlSeat ? wlSeat->GetSeat() : nullptr;
        if ( !seat )
        {
            SendPopupDone();
            return;
        }

        XdgPopup *parentPopup = m_parent ? XdgPopup::TryFromSurface( m_parent->GetPopupParentSurface() ) : nullptr;
        if ( parentPopup )
        {
            if ( !parentPopup->m_grab )
            {
                if ( !parentPopup->m_hadGrab )
                {
                    wl_resource_post_error( m_resource, XDG_POPUP_ERROR_INVALID_GRAB,
                        "xdg_popup parent did not take an explicit grab" );
                    return;
                }
                SendPopupDone();
                return;
            }
            if ( parentPopup->m_grab->seat != seat )
            {
                SendPopupDone();
                return;
            }
        }

        XdgShell *shell = m_base->m_wmBase ? m_base->m_wmBase->GetShell() : nullptr;
        if ( !shell )
        {
            SendPopupDone();
            return;
        }

        if ( m_grab )
        {
            if ( m_grab->seat == seat )
                return;
            ReleaseGrab();
        }

        XdgPopupGrab *grab = shell->GetOrCreatePopupGrab( seat );
        if ( !grab->popups.empty() && grab->client != GetClient() )
        {
            seat->CancelGrab();
            if ( m_sentPopupDone || !m_base || !m_base->m_wmBase || !m_base->m_wmBase->GetShell() )
                return;
            grab = m_base->m_wmBase->GetShell()->GetOrCreatePopupGrab( seat );
        }

        grab->client = GetClient();
        m_grab = grab;
        m_hadGrab = true;
        if ( !std::ranges::contains( grab->popups, this ) )
            grab->popups.push_back( this );
        seat->StartGrab( grab );
    }

    void XdgPopup::wire_reposition( wl_resource *positionerResource, u32 token )
    {
        if ( m_sentPopupDone || !m_base )
            return;

        XdgPositioner *positioner = WaylandResource::TryFromWlResource<XdgPositioner>( positionerResource );
        if ( !positioner || !positioner->GetRules().IsComplete() )
        {
            wl_resource_post_error( m_base->GetErrorResource(),
                XDG_WM_BASE_ERROR_INVALID_POSITIONER, "positioner object is not complete" );
            return;
        }

        m_scheduledGeometry = positioner->GetRules().GetGeometry();
        m_hasRepositionToken = true;
        m_repositionToken = token;

        m_base->ScheduleConfigure();
    }

    void XdgPopup::SendPopupDone()
    {
        ReleaseGrab();
        DismissChildren();

        if ( IsAlive() && !m_sentPopupDone )
        {
            m_sentPopupDone = true;
            xdg_popup_send_popup_done( m_resource );
        }

        if ( m_base )
        {
            const bool wasMapped = m_base->IsMapped();
            m_base->Unmap();
            if ( !wasMapped && m_base->GetSurface() )
                m_base->GetSurface()->NotifyUnmapped();
        }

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
            *sx = static_cast<double>( i64( parentGeom.x ) + i64( m_currentGeometry.x ) - i64( baseGeom.x ) );
        if ( sy )
            *sy = static_cast<double>( i64( parentGeom.y ) + i64( m_currentGeometry.y ) - i64( baseGeom.y ) );
    }

    bool XdgPopup::ValidateCommit()
    {
        if ( !m_parent )
        {
            wl_resource_post_error( m_base->GetResource(),
                XDG_SURFACE_ERROR_NOT_CONSTRUCTED, "xdg_popup has no parent" );
            return false;
        }
        if ( !m_parent->IsMapped() && m_base->GetSurface()->WillHaveBufferOnCommit() )
        {
            wl_resource_post_error( m_base->GetErrorResource(), XDG_WM_BASE_ERROR_INVALID_POPUP_PARENT,
                "xdg_popup mapped before its parent" );
            return false;
        }
        return true;
    }

    void XdgPopup::ApplyAckedConfigure( const ConfigureState &state )
    {
        m_currentGeometry = state.geometry;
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

        return { m_scheduledGeometry };
    }

    void XdgPopup::Reset()
    {
        ReleaseGrab();
        m_hasRepositionToken = false;
        m_repositionToken = 0;
    }

    void XdgPopup::OnMapped()
    {
        if ( m_grab && m_grab->seat )
            m_grab->seat->UpdateGrabFocus( m_grab );
    }

    void XdgPopup::DismissChildren()
    {
        if ( m_base )
            m_base->DismissPopups();
    }

    void XdgPopup::ReleaseGrab()
    {
        if ( !m_grab )
            return;

        XdgPopupGrab *grab = std::exchange( m_grab, nullptr );
        std::erase( grab->popups, this );
        if ( grab->popups.empty() )
        {
            grab->client = nullptr;
            if ( grab->seat )
                grab->seat->EndGrab( grab );
        }
        else if ( grab->seat )
        {
            grab->seat->UpdateGrabFocus( grab );
        }
    }

    void XdgPopup::UnlinkFromBase()
    {
        ReleaseGrab();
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

    XdgSurface *XdgSurface::TryFromSurface( WlSurface *surface )
    {
        return surface ? surface->TryGetRole<XdgSurface>() : nullptr;
    }

    void XdgSurface::OnResourceDestroyed()
    {
        CleanupSurface();
        if ( m_wmBase )
        {
            std::erase( m_wmBase->m_surfaces, this );
            m_wmBase = nullptr;
        }
    }

    void XdgSurface::OnSurfaceDestroyed()
    {
        CleanupSurface();
    }

    bool XdgSurface::OnClientCommit()
    {
        if ( m_cleanedUp || !m_surface || IsPopupDismissed() )
            return false;

        if ( !HasActiveRole() )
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
        if ( m_cleanedUp || !HasActiveRole() || !m_surface || IsPopupDismissed() )
            return;

        PrivateRc<XdgSurface> self{ this };

        if ( m_hasPendingConfigure )
        {
            Configure configure = m_pendingConfigure;
            m_hasPendingConfigure = false;
            if ( m_popup )
                m_popup->ApplyAckedConfigure( configure.popup );
        }

        const bool committedGeometry = m_hasPendingGeometry;
        if ( m_hasPendingGeometry )
        {
            m_currentGeometry = m_pendingGeometry;
            m_hasCurrentGeometry = true;
            m_hasPendingGeometry = false;
        }

        bool hasBuffer = m_surface->HasBuffer();
        if ( m_mapped && !hasBuffer )
        {
            Unmap();
            if ( m_cleanedUp || !IsAlive() )
                return;
        }
        else
        {
            m_initialCommit = !m_initialized;
            m_initialized = true;
            UpdateGeometry( committedGeometry || ( !m_mapped && hasBuffer && m_configured ) );
        }

        if ( !m_mapped && hasBuffer && m_configured )
        {
            m_mapped = true;
            if ( m_popup )
                m_popup->OnMapped();
            m_observers.Notify( [&]( IXdgSurfaceObserver &observer )
            {
                observer.OnMap( *this );
            } );
            if ( m_cleanedUp || !IsAlive() )
                return;
        }

        m_observers.Notify( [&]( IXdgSurfaceObserver &observer )
        {
            observer.OnCommit( *this );
        } );
    }

    void XdgSurface::AddObserver( IXdgSurfaceObserver *observer )
    {
        m_observers.Add( observer );
    }

    void XdgSurface::RemoveObserver( IXdgSurfaceObserver *observer )
    {
        m_observers.Remove( observer );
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
        {
            wl_resource_post_error( m_resource, XDG_SURFACE_ERROR_NOT_CONSTRUCTED,
                "xdg_surface's wl_surface has been destroyed" );
            return;
        }

        wl_resource *errResource = GetErrorResource();

        if ( HasActiveRole() || ( m_surface && !m_surface->SetSubRole( "xdg_toplevel" ) ) )
        {
            wl_resource_post_error( errResource, XDG_WM_BASE_ERROR_ROLE,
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
        {
            wl_resource_post_error( m_resource, XDG_SURFACE_ERROR_NOT_CONSTRUCTED,
                "xdg_surface's wl_surface has been destroyed" );
            return;
        }

        wl_resource *errResource = GetErrorResource();

        if ( HasActiveRole() || ( m_surface && !m_surface->SetSubRole( XdgPopup::k_SubRoleName ) ) )
        {
            wl_resource_post_error( errResource, XDG_WM_BASE_ERROR_ROLE,
                "xdg_surface already has a role assigned" );
            return;
        }

        XdgPositioner *positioner = WaylandResource::TryFromWlResource<XdgPositioner>( positionerResource );
        if ( !positioner || !positioner->GetRules().IsComplete() )
        {
            wl_resource_post_error( errResource, XDG_WM_BASE_ERROR_INVALID_POSITIONER,
                "positioner object is not complete" );
            return;
        }

        XdgSurface *parent = nullptr;
        bool parentDismissed = false;
        if ( parentResource )
        {
            parent = WaylandResource::TryFromWlResource<XdgSurface>( parentResource );
            if ( !parent || parent->m_cleanedUp || parent == this || !parent->HasActiveRole() )
            {
                wl_resource_post_error( errResource, XDG_WM_BASE_ERROR_INVALID_POPUP_PARENT,
                    "invalid xdg_popup parent surface" );
                return;
            }
            if ( parent->IsPopupDismissed() )
            {
                parent = nullptr;
                parentDismissed = true;
            }
        }

        XdgPopup *popup = WaylandResource::Create<XdgPopup>( GetClient(), m_version, id, this, parent, positioner->GetRules() );
        if ( !popup )
            return;

        m_roleType = Role::Popup;
        m_popup = popup;

        if ( parentDismissed )
        {
            popup->SendPopupDone();
            return;
        }

        if ( m_wmBase && m_wmBase->GetShell() )
            m_wmBase->GetShell()->NotifyNewPopup( *popup );
    }

    void XdgSurface::wire_set_window_geometry( i32 x, i32 y, i32 width, i32 height )
    {
        if ( m_cleanedUp || IsPopupDismissed() )
            return;

        if ( !HasActiveRole() )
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
        if ( m_cleanedUp || IsPopupDismissed() )
            return;

        if ( !HasActiveRole() )
        {
            wl_resource_post_error( m_resource, XDG_SURFACE_ERROR_NOT_CONSTRUCTED,
                "xdg_surface must have a role" );
            return;
        }

        auto iter = std::ranges::find( m_configureList, serial, &Configure::serial );
        if ( iter == m_configureList.end() )
        {
            wl_resource_post_error( m_resource,
                XDG_SURFACE_ERROR_INVALID_SERIAL,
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
        if ( m_cleanedUp || !IsAlive() || !m_surface || !HasActiveRole() || IsPopupDismissed() )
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
        if ( m_cleanedUp || !IsAlive() || !m_surface || !HasActiveRole() || IsPopupDismissed() )
            return 0;

        CancelIdleConfigure();

        WaylandDisplay *display = GetDisplay();
        if ( !display )
            return 0;

        u32 serial = m_scheduledSerial ? std::exchange( m_scheduledSerial, 0u ) : display->NextSerial();

        Configure configure;
        configure.serial = serial;
        if ( m_toplevel )
            m_toplevel->SendConfigureEvents();
        else if ( m_popup )
            configure.popup = m_popup->SendConfigureEvents();

        m_configureList.push_back( configure );
        xdg_surface_send_configure( m_resource, serial );
        return serial;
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

    void XdgSurface::UpdateGeometry( bool geometryCommitted )
    {
        if ( m_hasCurrentGeometry )
        {
            if ( !geometryCommitted )
                return;

            XdgBox extents = m_surface ? m_surface->GetExtents() : XdgBox{};
            XdgBox intersected = IntersectBoxes( extents, m_currentGeometry );
            m_geometry = intersected.IsEmpty() ? m_currentGeometry : intersected;
        }
        else
        {
            m_geometry = m_surface ? m_surface->GetExtents() : XdgBox{};
        }
    }

    void XdgSurface::Unmap()
    {
        PrivateRc<XdgSurface> self{ this };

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
            // Destroying the role also unmaps the surface without a null-buffer commit.
            if ( m_surface )
                m_surface->DropCurrentBuffer();
            m_observers.Notify( [&]( IXdgSurfaceObserver &observer )
            {
                observer.OnUnmap( *this );
            } );
        }

        DismissPopups();

        if ( wasMapped && m_surface )
            m_surface->NotifyUnmapped();
    }

    void XdgSurface::CleanupSurface()
    {
        if ( m_cleanedUp )
            return;
        m_cleanedUp = true;

        const bool wasDismissedPopup = IsPopupDismissed();
        Unmap();
        if ( wasDismissedPopup && m_surface && m_surface->HasBuffer() )
            m_surface->DropCurrentBuffer();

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

        m_observers.Notify( [&]( IXdgSurfaceObserver &observer )
        {
            observer.OnDestroy( *this );
        } );

        DetachRole();
        m_surface = nullptr;
    }

    wl_resource *XdgSurface::GetErrorResource() const
    {
        return ( m_wmBase && m_wmBase->IsAlive() ) ? m_wmBase->GetResource() : m_resource;
    }


    XdgWmBase::XdgWmBase( WaylandResourceDesc desc, XdgShell *shell )
        : WaylandResource{ desc }
        , m_shell{ shell }
    {
        if ( m_shell )
            m_shell->m_clients.push_back( this );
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
            wl_resource_post_error( m_resource, XDG_WM_BASE_ERROR_INVALID_SURFACE_STATE,
                "xdg_surface must not have a buffer at creation" );
            return;
        }

        WaylandResource::Create<XdgSurface>( GetClient(), m_version, id, this, surface );
    }

    void XdgWmBase::wire_pong( u32 )
    {
    }


    XdgShell::XdgShell( WaylandDisplay *display )
        : m_global{ WaylandGlobal::Create<XdgWmBase>( display->GetWlDisplay(), this ) }
    {
    }

    XdgShell::~XdgShell()
    {
        std::vector<std::unique_ptr<XdgPopupGrab>> grabs = std::move( m_popupGrabs );
        for ( const std::unique_ptr<XdgPopupGrab> &grab : grabs )
        {
            grab->shell = nullptr;
            if ( grab->seat )
                grab->seat->EndGrab( grab.get() );
            grab->OnGrabCancelled();
        }

        for ( XdgWmBase *client : m_clients )
            client->m_shell = nullptr;
    }

    XdgPopupGrab *XdgShell::GetOrCreatePopupGrab( Seat *seat )
    {
        for ( const std::unique_ptr<XdgPopupGrab> &grab : m_popupGrabs )
        {
            if ( grab->seat == seat )
                return grab.get();
        }
        return m_popupGrabs.emplace_back( std::make_unique<XdgPopupGrab>( this, seat ) ).get();
    }

    void XdgShell::RemovePopupGrab( XdgPopupGrab *grab )
    {
        std::erase_if( m_popupGrabs, [grab]( const std::unique_ptr<XdgPopupGrab> &entry )
        {
            return entry.get() == grab;
        } );
    }

    void XdgShell::AddObserver( IXdgShellObserver *observer )
    {
        m_observers.Add( observer );
    }

    void XdgShell::RemoveObserver( IXdgShellObserver *observer )
    {
        m_observers.Remove( observer );
    }

    void XdgShell::NotifyNewToplevel( XdgToplevel &toplevel )
    {
        m_observers.Notify( [&]( IXdgShellObserver &observer )
        {
            observer.OnNewToplevel( toplevel );
        } );
    }

    void XdgShell::NotifyNewPopup( XdgPopup &popup )
    {
        m_observers.Notify( [&]( IXdgShellObserver &observer )
        {
            observer.OnNewPopup( popup );
        } );
    }

}
