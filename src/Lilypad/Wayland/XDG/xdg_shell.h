#pragma once

#include <Lilypad/Core/Types.h>
#include <Lilypad/Utils/NonCopyable.h>
#include <Lilypad/Utils/ObserverList.h>
#include <Lilypad/Wayland/Core/wl_surface.h>
#include <Lilypad/Wayland/Utils/WaylandProtocol.h>
#include <Lilypad/Wayland/Utils/WaylandRole.h>

#include <functional>
#include <memory>
#include <vector>
#include <xdg-shell-protocol.h>

namespace lilypad
{

    class Seat;
    class XdgWmBase;
    class XdgPositioner;
    class XdgSurface;
    class XdgToplevel;
    class XdgPopup;
    class XdgShell;
    struct XdgPopupGrab;

    using XdgBox = SurfaceBox;

    enum XdgToplevelWmCapability : u32
    {
        XdgWmCapabilityWindowMenu = 1u << 0,
        XdgWmCapabilityMaximize   = 1u << 1,
        XdgWmCapabilityFullscreen = 1u << 2,
        XdgWmCapabilityMinimize   = 1u << 3,
        XdgWmCapabilityAll        = XdgWmCapabilityWindowMenu | XdgWmCapabilityMaximize |
                                    XdgWmCapabilityFullscreen | XdgWmCapabilityMinimize,
    };

    class IXdgPopupParent
    {
    public:
        virtual ~IXdgPopupParent() = default;
        virtual bool IsMapped() const = 0;
        virtual WlSurface *GetPopupParentSurface() const = 0;
        virtual XdgBox GetPopupParentGeometry() const = 0;

        void AddPopup( XdgPopup *popup );
        void RemovePopup( XdgPopup *popup );
        void DismissPopups();
        const std::vector<XdgPopup *> &GetPopups() const { return m_popups; }

        void ForEachPopupSurface( const std::function<void( WlSurface *, i32, i32 )> &fn ) const;

    private:
        struct PopupSurfaceEntry
        {
            const XdgPopup *popup = nullptr;
            i64 ox = 0;
            i64 oy = 0;
        };
        void CollectPopupSurfaces( i64 ox, i64 oy, std::vector<PopupSurfaceEntry> &entries ) const;

        std::vector<XdgPopup *> m_popups;
    };

    struct XdgPositionerRules
    {
        i32 width = 0;
        i32 height = 0;
        XdgBox anchorRect;
        u32 anchor = XDG_POSITIONER_ANCHOR_NONE;
        u32 gravity = XDG_POSITIONER_GRAVITY_NONE;
        i32 offsetX = 0;
        i32 offsetY = 0;
        bool hasSize = false;
        bool hasAnchorRect = false;

        bool IsComplete() const { return hasSize && hasAnchorRect; }
        XdgBox GetGeometry() const;
    };

    class XdgPositioner final : public WaylandResource
    {
    public:
        WL_PROTO_DEFINE( xdg_positioner, 6 );
        WL_PROTO_DEFAULT_CONSTRUCTOR();

        const XdgPositionerRules &GetRules() const { return m_rules; }

        void wire_set_size( i32 width, i32 height );
        void wire_set_anchor_rect( i32 x, i32 y, i32 width, i32 height );
        void wire_set_anchor( u32 anchor );
        void wire_set_gravity( u32 gravity );
        void wire_set_constraint_adjustment( u32 adjustment );
        void wire_set_offset( i32 x, i32 y );
        void wire_set_reactive();
        void wire_set_parent_size( i32 width, i32 height );
        void wire_set_parent_configure( u32 serial );

    private:
        XdgPositionerRules m_rules;
    };

    inline const struct xdg_positioner_interface XdgPositioner::Implementation =
    {
        WL_PROTO_DESTROY( destroy ),
        WL_PROTO_WIRE( XdgPositioner, set_size ),
        WL_PROTO_WIRE( XdgPositioner, set_anchor_rect ),
        WL_PROTO_WIRE( XdgPositioner, set_anchor ),
        WL_PROTO_WIRE( XdgPositioner, set_gravity ),
        WL_PROTO_WIRE( XdgPositioner, set_constraint_adjustment ),
        WL_PROTO_WIRE( XdgPositioner, set_offset ),
        WL_PROTO_WIRE( XdgPositioner, set_reactive ),
        WL_PROTO_WIRE( XdgPositioner, set_parent_size ),
        WL_PROTO_WIRE( XdgPositioner, set_parent_configure ),
    };

    struct XdgToplevelConfigureState
    {
        i32 width = 0;
        i32 height = 0;
        bool maximized = false;
        bool fullscreen = false;
        bool activated = false;
        u32 wmCapabilities = 0;
        bool hasWmCapabilities = false;
    };

    struct XdgToplevelRequested
    {
        bool maximized = false;
        bool fullscreen = false;
    };

    struct XdgToplevelSizeLimits
    {
        i32 minWidth = 0;
        i32 minHeight = 0;
        i32 maxWidth = 0;
        i32 maxHeight = 0;
    };

    class IXdgToplevelObserver
    {
    public:
        virtual ~IXdgToplevelObserver() = default;
        virtual void OnRequestMaximize( XdgToplevel & ) {}
        virtual void OnRequestFullscreen( XdgToplevel & ) {}
        virtual void OnDestroy( XdgToplevel & ) {}
    };

    class IXdgSurfaceObserver
    {
    public:
        virtual ~IXdgSurfaceObserver() = default;
        virtual void OnMap( XdgSurface & ) {}
        virtual void OnUnmap( XdgSurface & ) {}
        virtual void OnCommit( XdgSurface & ) {}
        virtual void OnDestroy( XdgSurface & ) {}
    };

    class IXdgShellObserver
    {
    public:
        virtual ~IXdgShellObserver() = default;
        virtual void OnNewToplevel( XdgToplevel & ) {}
        virtual void OnNewPopup( XdgPopup & ) {}
    };

    class XdgToplevel final : public WaylandResource
    {
    public:
        WL_PROTO_DEFINE( xdg_toplevel, 6 );

        XdgToplevel( WaylandResourceDesc desc, XdgSurface *base );

        static XdgToplevel *TryFromSurface( WlSurface *surface );

        void OnResourceDestroyed() override;

        void AddObserver( IXdgToplevelObserver *observer );
        void RemoveObserver( IXdgToplevelObserver *observer );

        void wire_set_parent( wl_resource *parentResource );
        void wire_set_title( const char *title );
        void wire_set_app_id( const char *appId );
        void wire_show_window_menu( wl_resource *seatResource, u32 serial, i32 x, i32 y );
        void wire_move( wl_resource *seatResource, u32 serial );
        void wire_resize( wl_resource *seatResource, u32 serial, u32 edges );
        void wire_set_max_size( i32 width, i32 height );
        void wire_set_min_size( i32 width, i32 height );
        void wire_set_maximized();
        void wire_unset_maximized();
        void wire_set_fullscreen( wl_resource *outputResource );
        void wire_unset_fullscreen();
        void wire_set_minimized();

        u32 SetSize( i32 width, i32 height );
        u32 SetMaximized( bool maximized );
        u32 SetFullscreen( bool fullscreen );
        u32 SetActivated( bool activated );
        u32 SetWmCapabilities( u32 capabilities );

        XdgSurface *GetBase() const { return m_base; }
        XdgToplevel *GetParent() const { return m_parent; }
        const XdgToplevelRequested &GetRequested() const { return m_requested; }

    private:
        friend class XdgSurface;
        friend struct XdgPopupGrab;

        bool ValidateCommit();
        void SendConfigureEvents();
        u32 ScheduleConfigureIfInitialized();
        void SetParentInternal( XdgToplevel *parent );
        void ReparentChildren( XdgToplevel *newParent );
        void Reset();
        void UnlinkFromBase();

        XdgSurface *m_base = nullptr;
        XdgToplevel *m_parent = nullptr;
        std::vector<XdgToplevel *> m_children;

        XdgToplevelRequested m_requested;
        XdgToplevelSizeLimits m_pendingLimits;
        XdgToplevelConfigureState m_scheduled;
        ObserverList<IXdgToplevelObserver> m_observers;
    };

    inline const struct xdg_toplevel_interface XdgToplevel::Implementation =
    {
        WL_PROTO_DESTROY( destroy ),
        WL_PROTO_WIRE( XdgToplevel, set_parent ),
        WL_PROTO_WIRE( XdgToplevel, set_title ),
        WL_PROTO_WIRE( XdgToplevel, set_app_id ),
        WL_PROTO_WIRE( XdgToplevel, show_window_menu ),
        WL_PROTO_WIRE( XdgToplevel, move ),
        WL_PROTO_WIRE( XdgToplevel, resize ),
        WL_PROTO_WIRE( XdgToplevel, set_max_size ),
        WL_PROTO_WIRE( XdgToplevel, set_min_size ),
        WL_PROTO_WIRE( XdgToplevel, set_maximized ),
        WL_PROTO_WIRE( XdgToplevel, unset_maximized ),
        WL_PROTO_WIRE( XdgToplevel, set_fullscreen ),
        WL_PROTO_WIRE( XdgToplevel, unset_fullscreen ),
        WL_PROTO_WIRE( XdgToplevel, set_minimized ),
    };

    class XdgPopup final : public WaylandResource
    {
    public:
        static constexpr const char *k_SubRoleName = "xdg_popup";
        WL_PROTO_DEFINE( xdg_popup, 6 );

        XdgPopup( WaylandResourceDesc desc, XdgSurface *base, IXdgPopupParent *parent, const XdgPositionerRules &rules );

        static XdgPopup *TryFromSurface( WlSurface *surface );

        void OnResourceDestroyed() override;

        bool SetParent( IXdgPopupParent *parent );
        void ClearParent();
        IXdgPopupParent *GetParent() const { return m_parent; }
        WlSurface *GetParentSurface() const { return m_parent ? m_parent->GetPopupParentSurface() : nullptr; }

        void wire_destroy();
        void wire_grab( wl_resource *seatResource, u32 serial );
        void wire_reposition( wl_resource *positionerResource, u32 token );

        void SendPopupDone();
        void GetPosition( double *sx, double *sy ) const;

        XdgSurface *GetBase() const { return m_base; }
        bool IsDismissed() const { return m_sentPopupDone; }
        u64 GetCreateOrder() const { return m_createOrder; }

    private:
        friend class XdgSurface;
        friend struct XdgPopupGrab;

        struct ConfigureState
        {
            XdgBox geometry;
        };

        bool ValidateCommit();
        void ApplyAckedConfigure( const ConfigureState &state );
        ConfigureState SendConfigureEvents();
        void Reset();
        bool IsTopmost() const;
        void OnMapped();
        void DismissChildren();
        void ReleaseGrab();
        void UnlinkFromBase();

        XdgSurface *m_base = nullptr;
        IXdgPopupParent *m_parent = nullptr;
        XdgPopupGrab *m_grab = nullptr;
        XdgBox m_scheduledGeometry;
        XdgBox m_currentGeometry;
        u64 m_createOrder = 0;
        u32 m_repositionToken = 0;
        bool m_hasRepositionToken = false;
        bool m_sentPopupDone = false;
        bool m_hadGrab = false;
    };

    inline const struct xdg_popup_interface XdgPopup::Implementation =
    {
        WL_PROTO_WIRE( XdgPopup, destroy ),
        WL_PROTO_WIRE( XdgPopup, grab ),
        WL_PROTO_WIRE( XdgPopup, reposition ),
    };

    class XdgSurface final : public WaylandResource, public IWaylandSurfaceRole, public IXdgPopupParent
    {
    public:
        static constexpr const char *k_RoleName = "xdg_surface";
        WL_PROTO_DEFINE( xdg_surface, 6 );

        enum class Role
        {
            Unassigned,
            Toplevel,
            Popup,
        };

        XdgSurface( WaylandResourceDesc desc, XdgWmBase *wmBase, WlSurface *surface );

        static XdgSurface *TryFromSurface( WlSurface *surface );

        void OnResourceDestroyed() override;
        bool OnClientCommit() override;
        void OnCommit() override;
        void OnSurfaceDestroyed() override;

        WlSurface *GetPopupParentSurface() const override { return m_surface; }
        XdgBox GetPopupParentGeometry() const override { return GetGeometry(); }

        void AddObserver( IXdgSurfaceObserver *observer );
        void RemoveObserver( IXdgSurfaceObserver *observer );

        void wire_destroy();
        void wire_get_toplevel( u32 id );
        void wire_get_popup( u32 id, wl_resource *parentResource, wl_resource *positionerResource );
        void wire_set_window_geometry( i32 x, i32 y, i32 width, i32 height );
        void wire_ack_configure( u32 serial );

        u32 ScheduleConfigure();
        u32 SendConfigure();

        WlSurface *GetSurface() const { return m_surface; }
        Role GetRoleType() const { return m_roleType; }
        XdgToplevel *GetToplevel() const { return m_toplevel; }
        XdgPopup *GetPopup() const { return m_popup; }

        bool IsInitialized() const { return m_initialized; }
        bool IsInitialCommit() const { return m_initialCommit; }
        bool IsConfigured() const { return m_configured; }
        bool IsMapped() const override { return m_mapped; }
        XdgBox GetGeometry() const { return m_geometry; }

    private:
        friend class XdgWmBase;
        friend class XdgToplevel;
        friend class XdgPopup;

        struct Configure
        {
            u32 serial = 0;
            XdgPopup::ConfigureState popup;
        };

        static void OnIdleConfigure( void *data );
        bool HasActiveRole() const { return m_toplevel || m_popup; }
        bool IsPopupDismissed() const { return m_popup && m_popup->IsDismissed(); }
        void CancelIdleConfigure();
        void UpdateGeometry( bool geometryCommitted );
        void Unmap();
        void CleanupSurface();
        wl_resource *GetErrorResource() const;

        XdgWmBase *m_wmBase = nullptr;
        WlSurface *m_surface = nullptr;
        Role m_roleType = Role::Unassigned;
        XdgToplevel *m_toplevel = nullptr;
        XdgPopup *m_popup = nullptr;

        bool m_initialized = false;
        bool m_initialCommit = false;
        bool m_configured = false;
        bool m_mapped = false;
        bool m_cleanedUp = false;

        bool m_hasPendingGeometry = false;
        bool m_hasCurrentGeometry = false;
        XdgBox m_pendingGeometry;
        XdgBox m_currentGeometry;
        XdgBox m_geometry;

        wl_event_source *m_idleSource = nullptr;
        u32 m_scheduledSerial = 0;
        std::vector<Configure> m_configureList;
        Configure m_pendingConfigure;
        bool m_hasPendingConfigure = false;

        ObserverList<IXdgSurfaceObserver> m_observers;
    };

    inline const struct xdg_surface_interface XdgSurface::Implementation =
    {
        WL_PROTO_WIRE( XdgSurface, destroy ),
        WL_PROTO_WIRE( XdgSurface, get_toplevel ),
        WL_PROTO_WIRE( XdgSurface, get_popup ),
        WL_PROTO_WIRE( XdgSurface, set_window_geometry ),
        WL_PROTO_WIRE( XdgSurface, ack_configure ),
    };

    class XdgWmBase final : public WaylandResource
    {
    public:
        WL_PROTO_DEFINE( xdg_wm_base, 6 );

        XdgWmBase( WaylandResourceDesc desc, XdgShell *shell = nullptr );

        void OnResourceDestroyed() override;

        void wire_destroy();
        void wire_create_positioner( u32 id );
        void wire_get_xdg_surface( u32 id, wl_resource *surfaceResource );
        void wire_pong( u32 serial );

        XdgShell *GetShell() const { return m_shell; }

    private:
        friend class XdgShell;
        friend class XdgSurface;

        XdgShell *m_shell = nullptr;
        std::vector<XdgSurface *> m_surfaces;
    };

    inline const struct xdg_wm_base_interface XdgWmBase::Implementation =
    {
        WL_PROTO_WIRE( XdgWmBase, destroy ),
        WL_PROTO_WIRE( XdgWmBase, create_positioner ),
        WL_PROTO_WIRE( XdgWmBase, get_xdg_surface ),
        WL_PROTO_WIRE( XdgWmBase, pong ),
    };

    class XdgShell : public NonCopyable
    {
    public:
        explicit XdgShell( WaylandDisplay *display );
        ~XdgShell();

        void AddObserver( IXdgShellObserver *observer );
        void RemoveObserver( IXdgShellObserver *observer );

    private:
        friend class XdgWmBase;
        friend class XdgSurface;
        friend class XdgPopup;
        friend struct XdgPopupGrab;

        XdgPopupGrab *GetOrCreatePopupGrab( Seat *seat );
        void RemovePopupGrab( XdgPopupGrab *grab );

        void NotifyNewToplevel( XdgToplevel &toplevel );
        void NotifyNewPopup( XdgPopup &popup );

        std::vector<XdgWmBase *> m_clients;
        std::vector<std::unique_ptr<XdgPopupGrab>> m_popupGrabs;
        ObserverList<IXdgShellObserver> m_observers;
        Rc<WaylandGlobal> m_global;
    };

}
