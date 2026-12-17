#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "lilypad_test_display.hpp"
#include "WaylandServer/SurfaceTree.h"

#include <Lilypad/Wayland/Core/wl_compositor.h>
#include <Lilypad/Wayland/Core/wl_output.h>
#include <Lilypad/Wayland/Core/wl_seat.h>
#include <Lilypad/Wayland/Core/wl_shm.h>
#include <Lilypad/Wayland/Core/wl_subcompositor.h>
#include <Lilypad/Wayland/XDG/xdg_shell.h>

#include <xdg-shell-client-protocol.h>

#include <linux/input-event-codes.h>
#include <optional>
#include <poll.h>
#include <unistd.h>

using namespace lilypad;

namespace
{
    struct XdgTestShellObserver final : public IXdgShellObserver
    {
        void OnNewToplevel( XdgToplevel &toplevel ) override { newToplevels.push_back( &toplevel ); }
        void OnNewPopup( XdgPopup &popup ) override { newPopups.push_back( &popup ); }

        std::vector<XdgToplevel *> newToplevels;
        std::vector<XdgPopup *> newPopups;
    };

    struct XdgTestSurfaceObserver final : public IXdgSurfaceObserver
    {
        void OnMap( XdgSurface & ) override { ++mapCount; }
        void OnUnmap( XdgSurface & ) override { ++unmapCount; }
        void OnCommit( XdgSurface &surface ) override
        {
            ++commitCount;
            lastInitialCommit = surface.IsInitialCommit();
            if ( configureOnInitial && surface.IsInitialCommit() )
                surface.ScheduleConfigure();
        }
        void OnDestroy( XdgSurface & ) override { ++destroyCount; }

        bool configureOnInitial = false;
        int mapCount = 0;
        int unmapCount = 0;
        int commitCount = 0;
        int destroyCount = 0;
        bool lastInitialCommit = false;
    };

    struct ClientXdgSurfaceEvents
    {
        std::vector<uint32_t> configures;
    };

    struct ClientToplevelEvents
    {
        int configureCount = 0;
        int32_t width = 0;
        int32_t height = 0;
        std::vector<uint32_t> states;
        int closeCount = 0;
    };

    struct ClientPopupEvents
    {
        int configureCount = 0;
        int32_t x = 0;
        int32_t y = 0;
        int32_t width = 0;
        int32_t height = 0;
        int popupDoneCount = 0;
        int repositionedCount = 0;
        uint32_t lastRepositionToken = 0;
        std::vector<int> *doneOrder = nullptr;
        int orderTag = 0;
    };

    const xdg_surface_listener s_XdgSurfaceListener =
    {
        .configure = []( void *data, xdg_surface *, uint32_t serial )
        {
            static_cast<ClientXdgSurfaceEvents *>( data )->configures.push_back( serial );
        },
    };

    const xdg_toplevel_listener s_XdgToplevelListener =
    {
        .configure = []( void *data, xdg_toplevel *, int32_t width, int32_t height, wl_array *states )
        {
            ClientToplevelEvents *ev = static_cast<ClientToplevelEvents *>( data );
            ++ev->configureCount;
            ev->width = width;
            ev->height = height;
            const uint32_t *ptr = static_cast<const uint32_t *>( states->data );
            ev->states.assign( ptr, ptr + states->size / sizeof( uint32_t ) );
        },
        .close = []( void *data, xdg_toplevel * )
        {
            ++static_cast<ClientToplevelEvents *>( data )->closeCount;
        },
        .configure_bounds = []( void *, xdg_toplevel *, int32_t, int32_t ) {},
        .wm_capabilities = []( void *, xdg_toplevel *, wl_array * ) {},
    };

    const xdg_popup_listener s_XdgPopupListener =
    {
        .configure = []( void *data, xdg_popup *, int32_t x, int32_t y, int32_t width, int32_t height )
        {
            ClientPopupEvents *ev = static_cast<ClientPopupEvents *>( data );
            ++ev->configureCount;
            ev->x = x;
            ev->y = y;
            ev->width = width;
            ev->height = height;
        },
        .popup_done = []( void *data, xdg_popup * )
        {
            ClientPopupEvents *ev = static_cast<ClientPopupEvents *>( data );
            ++ev->popupDoneCount;
            if ( ev->doneOrder )
                ev->doneOrder->push_back( ev->orderTag );
        },
        .repositioned = []( void *data, xdg_popup *, uint32_t token )
        {
            ClientPopupEvents *ev = static_cast<ClientPopupEvents *>( data );
            ++ev->repositionedCount;
            ev->lastRepositionToken = token;
        },
    };

    struct XdgTestFixture
    {
        WaylandTestDisplay server;
        Rc<WaylandGlobal> compositorGlobal;
        Rc<WaylandGlobal> shmGlobal;
        std::unique_ptr<XdgShell> shell;
        XdgTestShellObserver shellObserver;
        std::unique_ptr<WaylandOutput> output;
        std::unique_ptr<Seat> seat;

        WaylandTestClient client{ server };
        wl_compositor *compositor = nullptr;
        wl_shm *shm = nullptr;
        xdg_wm_base *wmBase = nullptr;
        wl_output *wlOutput = nullptr;
        wl_seat *wlSeat = nullptr;
        TestShmPool pool;

        XdgTestFixture()
        {
            server.Run( [this]
            {
                server.display.LinkShmFormatProvider( new TestShmFormatProvider( { DRM_FORMAT_ARGB8888 } ) );
                compositorGlobal = WaylandGlobal::Create<WlCompositor>( server.display.GetWlDisplay() );
                shmGlobal = WaylandGlobal::Create<WlShm>( server.display.GetWlDisplay() );
                shell = std::make_unique<XdgShell>( &server.display );
                shell->AddObserver( &shellObserver );
                output = std::make_unique<WaylandOutput>(
                    &server.display,
                    "DP-1",
                    WaylandOutputMode{ 1920, 1080, 60000 } );
                seat = std::make_unique<Seat>( &server.display, "seat0" );
            } );

            compositor = client.Bind<wl_compositor>( &wl_compositor_interface, WlCompositor::Version );
            shm = client.Bind<wl_shm>( &wl_shm_interface, 1 );
            wmBase = client.Bind<xdg_wm_base>( &xdg_wm_base_interface, XdgWmBase::Version );
            wlOutput = client.Bind<wl_output>( &wl_output_interface, WlOutput::Version );
            wlSeat = client.Bind<wl_seat>( &wl_seat_interface, WlSeat::Version );
        }

        ~XdgTestFixture()
        {
            server.Run( [this]
            {
                seat.reset();
                output.reset();
                shell.reset();
                compositorGlobal = nullptr;
                shmGlobal = nullptr;
                server.display.LinkShmFormatProvider( nullptr );
            } );
        }

        wl_buffer *CreateShmBuffer( int32_t width, int32_t height )
        {
            return pool.CreateBuffer( shm, width, height );
        }

        struct ToplevelHandle
        {
            wl_surface *surface = nullptr;
            xdg_surface *xdg = nullptr;
            xdg_toplevel *toplevel = nullptr;
            Rc<XdgSurface> serverXdg;
        };

        ToplevelHandle MapToplevel( ClientXdgSurfaceEvents &xdgEvents, wl_buffer *buf, ClientToplevelEvents *tlEvents = nullptr )
        {
            ToplevelHandle h;
            h.surface = wl_compositor_create_surface( compositor );
            h.xdg = xdg_wm_base_get_xdg_surface( wmBase, h.surface );
            xdg_surface_add_listener( h.xdg, &s_XdgSurfaceListener, &xdgEvents );
            h.toplevel = xdg_surface_get_toplevel( h.xdg );
            if ( tlEvents )
                xdg_toplevel_add_listener( h.toplevel, &s_XdgToplevelListener, tlEvents );
            h.serverXdg = client.ServerObject<XdgSurface>( h.xdg );
            wl_surface_commit( h.surface );
            server.Run( [&] { h.serverXdg->SendConfigure(); } );
            REQUIRE( client.Roundtrip() >= 0 );
            REQUIRE( !xdgEvents.configures.empty() );
            xdg_surface_ack_configure( h.xdg, xdgEvents.configures.back() );
            wl_surface_attach( h.surface, buf, 0, 0 );
            wl_surface_commit( h.surface );
            REQUIRE( client.Roundtrip() >= 0 );
            return h;
        }

        struct PopupHandle
        {
            wl_surface *surface = nullptr;
            xdg_surface *xdg = nullptr;
            xdg_popup *popup = nullptr;
        };

        PopupHandle CreatePopup( xdg_surface *parentXdg, ClientPopupEvents &popEvents, ClientXdgSurfaceEvents &xdgEvents,
                                 int32_t anchorX, int32_t anchorY, int32_t anchorW, int32_t anchorH,
                                 int32_t w, int32_t h, bool grab = false, uint32_t grabSerial = 1,
                                 wl_buffer *mapBuf = nullptr )
        {
            PopupHandle p;
            p.surface = wl_compositor_create_surface( compositor );
            p.xdg = xdg_wm_base_get_xdg_surface( wmBase, p.surface );
            xdg_surface_add_listener( p.xdg, &s_XdgSurfaceListener, &xdgEvents );
            xdg_positioner *pos = xdg_wm_base_create_positioner( wmBase );
            xdg_positioner_set_size( pos, w, h );
            xdg_positioner_set_anchor_rect( pos, anchorX, anchorY, anchorW, anchorH );
            xdg_positioner_set_anchor( pos, XDG_POSITIONER_ANCHOR_TOP_LEFT );
            xdg_positioner_set_gravity( pos, XDG_POSITIONER_GRAVITY_BOTTOM_RIGHT );
            p.popup = xdg_surface_get_popup( p.xdg, parentXdg, pos );
            xdg_popup_add_listener( p.popup, &s_XdgPopupListener, &popEvents );
            xdg_positioner_destroy( pos );
            if ( grab )
                xdg_popup_grab( p.popup, wlSeat, grabSerial );
            wl_surface_commit( p.surface );
            REQUIRE( client.Roundtrip() >= 0 );
            if ( mapBuf )
            {
                Rc<XdgSurface> xdgObj = client.ServerObject<XdgSurface>( p.xdg );
                server.Run( [&] { xdgObj->SendConfigure(); } );
                REQUIRE( client.Roundtrip() >= 0 );
                REQUIRE( !xdgEvents.configures.empty() );
                xdg_surface_ack_configure( p.xdg, xdgEvents.configures.back() );
                wl_surface_attach( p.surface, mapBuf, 0, 0 );
                wl_surface_commit( p.surface );
                REQUIRE( client.Roundtrip() >= 0 );
                server.Run( [&] { xdgObj = nullptr; } );
            }
            return p;
        }
    };
}

TEST_CASE( "xdg_toplevel lifecycle preserves activated state and clamps geometry", "[wayland_xdg_shell]" )
{
    XdgTestFixture test;

    wl_surface *surface = wl_compositor_create_surface( test.compositor );
    xdg_surface *xdgSurface = xdg_wm_base_get_xdg_surface( test.wmBase, surface );
    ClientXdgSurfaceEvents xdgEvents;
    xdg_surface_add_listener( xdgSurface, &s_XdgSurfaceListener, &xdgEvents );
    xdg_toplevel *toplevel = xdg_surface_get_toplevel( xdgSurface );
    ClientToplevelEvents tlEvents;
    xdg_toplevel_add_listener( toplevel, &s_XdgToplevelListener, &tlEvents );

    Rc<XdgSurface> xdgObj = test.client.ServerObject<XdgSurface>( xdgSurface );
    Rc<XdgToplevel> tlObj = test.client.ServerObject<XdgToplevel>( toplevel );

    XdgTestSurfaceObserver surfaceObs;
    test.server.Run( [&]
    {
        surfaceObs.configureOnInitial = true;
        xdgObj->AddObserver( &surfaceObs );
        tlObj->SetSize( 800, 600 );
        tlObj->SetActivated( true );
        tlObj->SetMaximized( true );
    } );
    REQUIRE( test.shellObserver.newToplevels.size() == 1 );
    REQUIRE( xdgEvents.configures.empty() );

    xdg_surface_set_window_geometry( xdgSurface, 0, 0, 800, 600 );
    wl_surface_commit( surface );
    REQUIRE( test.client.Roundtrip() >= 0 );
    REQUIRE( surfaceObs.lastInitialCommit );
    REQUIRE( xdgEvents.configures.size() == 1 );
    REQUIRE( tlEvents.width == 800 );
    REQUIRE( tlEvents.height == 600 );
    REQUIRE( std::ranges::contains( tlEvents.states, uint32_t( XDG_TOPLEVEL_STATE_ACTIVATED ) ) );
    REQUIRE( std::ranges::contains( tlEvents.states, uint32_t( XDG_TOPLEVEL_STATE_MAXIMIZED ) ) );

    wl_buffer *buf200 = test.CreateShmBuffer( 200, 150 );
    xdg_surface_ack_configure( xdgSurface, xdgEvents.configures.back() );
    wl_surface_attach( surface, buf200, 0, 0 );
    wl_surface_commit( surface );
    REQUIRE( test.client.Roundtrip() >= 0 );

    bool isMapped = false;
    XdgBox geom;
    test.server.Run( [&]
    {
        isMapped = xdgObj->IsMapped();
        geom = xdgObj->GetGeometry();
    } );
    REQUIRE( isMapped );
    REQUIRE( surfaceObs.mapCount == 1 );
    REQUIRE( geom == XdgBox{ 0, 0, 200, 150 } );

    // Explicit geometry stays fixed across commits that do not call set_window_geometry.
    wl_buffer *buf100 = test.CreateShmBuffer( 100, 75 );
    wl_surface_attach( surface, buf100, 0, 0 );
    wl_surface_commit( surface );
    REQUIRE( test.client.Roundtrip() >= 0 );
    test.server.Run( [&] { geom = xdgObj->GetGeometry(); } );
    REQUIRE( geom == XdgBox{ 0, 0, 200, 150 } );

    // Unmap and re-commit to verify activated persists and dynamic geometry resumes without explicit geometry.
    wl_surface_attach( surface, nullptr, 0, 0 );
    wl_surface_commit( surface );
    REQUIRE( test.client.Roundtrip() >= 0 );
    REQUIRE( surfaceObs.unmapCount == 1 );

    tlEvents.states.clear();
    wl_surface_commit( surface );
    REQUIRE( test.client.Roundtrip() >= 0 );
    REQUIRE( surfaceObs.lastInitialCommit );
    REQUIRE( std::ranges::contains( tlEvents.states, uint32_t( XDG_TOPLEVEL_STATE_ACTIVATED ) ) );

    xdg_surface_ack_configure( xdgSurface, xdgEvents.configures.back() );
    wl_surface_attach( surface, buf100, 0, 0 );
    wl_surface_commit( surface );
    REQUIRE( test.client.Roundtrip() >= 0 );
    REQUIRE( surfaceObs.mapCount == 2 );
    test.server.Run( [&] { geom = xdgObj->GetGeometry(); } );
    REQUIRE( geom == XdgBox{ 0, 0, 100, 75 } );

    // Destroying the toplevel allows recreating the same role, but not switching to popup.
    xdg_toplevel_destroy( toplevel );
    toplevel = xdg_surface_get_toplevel( xdgSurface );
    xdgEvents.configures.clear();
    wl_surface_commit( surface );
    REQUIRE( test.client.Roundtrip() >= 0 );
    REQUIRE( xdgEvents.configures.size() == 1 );
    xdg_surface_ack_configure( xdgSurface, xdgEvents.configures.back() );
    wl_surface_commit( surface );
    REQUIRE( test.client.Roundtrip() >= 0 );
    REQUIRE( surfaceObs.mapCount == 2 );
    wl_surface_attach( surface, buf200, 0, 0 );
    wl_surface_commit( surface );
    REQUIRE( test.client.Roundtrip() >= 0 );
    REQUIRE( surfaceObs.mapCount == 3 );

    xdg_toplevel_destroy( toplevel );
    xdg_positioner *pos = xdg_wm_base_create_positioner( test.wmBase );
    xdg_positioner_set_size( pos, 32, 32 );
    xdg_positioner_set_anchor_rect( pos, 0, 0, 10, 10 );
    xdg_surface_get_popup( xdgSurface, nullptr, pos );
    xdg_positioner_destroy( pos );
    REQUIRE( test.client.ProtocolError() == XDG_WM_BASE_ERROR_ROLE );
    wl_buffer_destroy( buf100 );
    wl_buffer_destroy( buf200 );
    test.server.Run( [&]
    {
        tlObj = nullptr;
        xdgObj = nullptr;
    } );
}

TEST_CASE( "xdg_positioner and nested popup layout", "[wayland_xdg_shell]" )
{
    XdgTestFixture test;

    xdg_positioner *pos = xdg_wm_base_create_positioner( test.wmBase );
    xdg_positioner_set_size( pos, 40, 20 );
    xdg_positioner_set_anchor_rect( pos, 100, 50, 30, 10 );
    xdg_positioner_set_anchor( pos, XDG_POSITIONER_ANCHOR_BOTTOM_RIGHT );
    xdg_positioner_set_gravity( pos, XDG_POSITIONER_GRAVITY_TOP_LEFT );
    xdg_positioner_set_offset( pos, 5, -3 );
    xdg_positioner_set_reactive( pos );

    Rc<XdgPositioner> posObj = test.client.ServerObject<XdgPositioner>( pos );
    XdgBox computedGeom;
    test.server.Run( [&]
    {
        computedGeom = posObj->GetRules().GetGeometry();
        posObj = nullptr;
    } );
    REQUIRE( computedGeom == XdgBox{ 95, 37, 40, 20 } );

    wl_buffer *parentBuf = test.CreateShmBuffer( 240, 240 );
    wl_buffer *p1Buf = test.CreateShmBuffer( 90, 50 );
    wl_buffer *p2Buf = test.CreateShmBuffer( 30, 20 );

    ClientXdgSurfaceEvents parentXdgEvents;
    auto parent = test.MapToplevel( parentXdgEvents, parentBuf );
    xdg_surface_set_window_geometry( parent.xdg, 10, 10, 200, 200 );
    wl_surface_commit( parent.surface );
    REQUIRE( test.client.Roundtrip() >= 0 );

    ClientXdgSurfaceEvents p1XdgEvents, p2XdgEvents;
    ClientPopupEvents p1Events, p2Events;
    auto p1 = test.CreatePopup( parent.xdg, p1Events, p1XdgEvents, 50, 60, 10, 10, 80, 40, false, 0, p1Buf );
    xdg_surface_set_window_geometry( p1.xdg, 5, 5, 80, 40 );
    wl_surface_commit( p1.surface );
    REQUIRE( test.client.Roundtrip() >= 0 );
    REQUIRE( test.shellObserver.newPopups.size() == 1 );
    REQUIRE( p1Events.x == 50 );
    REQUIRE( p1Events.y == 60 );

    auto p2 = test.CreatePopup( p1.xdg, p2Events, p2XdgEvents, 20, 10, 4, 4, 30, 20, false, 0, p2Buf );

    Rc<XdgSurface> p1XdgObj = test.client.ServerObject<XdgSurface>( p1.xdg );
    Rc<XdgSurface> p2XdgObj = test.client.ServerObject<XdgSurface>( p2.xdg );

    struct Visited { WlSurface *surface; i32 x; i32 y; };
    std::vector<Visited> visited;
    test.server.Run( [&]
    {
        parent.serverXdg->ForEachPopupSurface( [&]( WlSurface *s, i32 x, i32 y )
        {
            visited.push_back( { s, x, y } );
        } );
    } );
    REQUIRE( visited.size() == 2 );
    REQUIRE( visited[0].surface == p1XdgObj->GetSurface() );
    REQUIRE( visited[0].x == 55 );
    REQUIRE( visited[0].y == 65 );
    REQUIRE( visited[1].surface == p2XdgObj->GetSurface() );
    REQUIRE( visited[1].x == 80 );
    REQUIRE( visited[1].y == 80 );

    xdg_popup_reposition( p2.popup, pos, 777 );
    REQUIRE( test.client.Roundtrip() >= 0 );
    REQUIRE( p2Events.repositionedCount == 1 );
    REQUIRE( p2Events.lastRepositionToken == 777 );
    REQUIRE( p2Events.x == 95 );
    REQUIRE( p2Events.y == 37 );
    xdg_positioner_destroy( pos );

    wl_surface_attach( parent.surface, nullptr, 0, 0 );
    wl_surface_commit( parent.surface );
    REQUIRE( test.client.Roundtrip() >= 0 );
    REQUIRE( p2Events.popupDoneCount == 1 );
    REQUIRE( p1Events.popupDoneCount == 1 );

    test.server.Run( [&]
    {
        p2XdgObj = nullptr;
        p1XdgObj = nullptr;
        parent.serverXdg = nullptr;
    } );
    xdg_popup_destroy( p2.popup ); xdg_surface_destroy( p2.xdg ); wl_surface_destroy( p2.surface );
    xdg_popup_destroy( p1.popup ); xdg_surface_destroy( p1.xdg ); wl_surface_destroy( p1.surface );
    xdg_toplevel_destroy( parent.toplevel ); xdg_surface_destroy( parent.xdg ); wl_surface_destroy( parent.surface );
    wl_buffer_destroy( p2Buf ); wl_buffer_destroy( p1Buf ); wl_buffer_destroy( parentBuf );
}

TEST_CASE( "xdg_popup.grab focus and dismissal", "[wayland_xdg_shell]" )
{
    XdgTestFixture test;

    struct ClientInputLog
    {
        int pointerButtons = 0;
        uint32_t lastButtonSerial = 0;
        int touchDowns = 0;
        int keyboardEnters = 0;
        wl_surface *lastKeyboardEnter = nullptr;
        int keyboardLeaves = 0;
        int keyboardKeys = 0;
    };

    static const wl_pointer_listener s_PointerLog =
    {
        .enter = []( void *, wl_pointer *, uint32_t, wl_surface *, wl_fixed_t, wl_fixed_t ) {},
        .leave = []( void *, wl_pointer *, uint32_t, wl_surface * ) {},
        .motion = []( void *, wl_pointer *, uint32_t, wl_fixed_t, wl_fixed_t ) {},
        .button = []( void *data, wl_pointer *, uint32_t serial, uint32_t, uint32_t, uint32_t )
        {
            ClientInputLog *log = static_cast<ClientInputLog *>( data );
            ++log->pointerButtons;
            log->lastButtonSerial = serial;
        },
        .axis = []( void *, wl_pointer *, uint32_t, uint32_t, wl_fixed_t ) {},
        .frame = []( void *, wl_pointer * ) {},
        .axis_source = []( void *, wl_pointer *, uint32_t ) {},
        .axis_stop = []( void *, wl_pointer *, uint32_t, uint32_t ) {},
        .axis_discrete = []( void *, wl_pointer *, uint32_t, int32_t ) {},
        .axis_value120 = []( void *, wl_pointer *, uint32_t, int32_t ) {},
        .axis_relative_direction = []( void *, wl_pointer *, uint32_t, uint32_t ) {},
    };
    static const wl_touch_listener s_TouchLog =
    {
        .down = []( void *data, wl_touch *, uint32_t, uint32_t, wl_surface *, int32_t, wl_fixed_t, wl_fixed_t )
        {
            ++static_cast<ClientInputLog *>( data )->touchDowns;
        },
        .up = []( void *, wl_touch *, uint32_t, uint32_t, int32_t ) {},
        .motion = []( void *, wl_touch *, uint32_t, int32_t, wl_fixed_t, wl_fixed_t ) {},
        .frame = []( void *, wl_touch * ) {},
        .cancel = []( void *, wl_touch * ) {},
        .shape = []( void *, wl_touch *, int32_t, wl_fixed_t, wl_fixed_t ) {},
        .orientation = []( void *, wl_touch *, int32_t, wl_fixed_t ) {},
    };
    static const wl_keyboard_listener s_KeyboardLog =
    {
        .keymap = []( void *, wl_keyboard *, uint32_t, int32_t fd, uint32_t ) { close( fd ); },
        .enter = []( void *data, wl_keyboard *, uint32_t, wl_surface *surface, wl_array * )
        {
            ClientInputLog *log = static_cast<ClientInputLog *>( data );
            ++log->keyboardEnters;
            log->lastKeyboardEnter = surface;
        },
        .leave = []( void *data, wl_keyboard *, uint32_t, wl_surface * )
        {
            ++static_cast<ClientInputLog *>( data )->keyboardLeaves;
        },
        .key = []( void *data, wl_keyboard *, uint32_t, uint32_t, uint32_t, uint32_t )
        {
            ++static_cast<ClientInputLog *>( data )->keyboardKeys;
        },
        .modifiers = []( void *, wl_keyboard *, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t ) {},
        .repeat_info = []( void *, wl_keyboard *, int32_t, int32_t ) {},
    };

    ClientInputLog logA, logB;
    wl_pointer *ptrA = wl_seat_get_pointer( test.wlSeat );
    wl_keyboard *kbA = wl_seat_get_keyboard( test.wlSeat );
    wl_pointer_add_listener( ptrA, &s_PointerLog, &logA );
    wl_keyboard_add_listener( kbA, &s_KeyboardLog, &logA );

    WaylandTestClient otherClient{ test.server };
    wl_compositor *compB = otherClient.Bind<wl_compositor>( &wl_compositor_interface, WlCompositor::Version );
    wl_seat *seatB = otherClient.Bind<wl_seat>( &wl_seat_interface, WlSeat::Version );
    wl_pointer *ptrB = wl_seat_get_pointer( seatB );
    wl_touch *touchB = wl_seat_get_touch( seatB );
    wl_keyboard *kbB = wl_seat_get_keyboard( seatB );
    wl_pointer_add_listener( ptrB, &s_PointerLog, &logB );
    wl_touch_add_listener( touchB, &s_TouchLog, &logB );
    wl_keyboard_add_listener( kbB, &s_KeyboardLog, &logB );
    wl_surface *surfB = wl_compositor_create_surface( compB );
    Rc<WlSurface> serverSurfB = otherClient.ServerObject<WlSurface>( surfB );
    REQUIRE( otherClient.Roundtrip() >= 0 );

    wl_buffer *buf = test.CreateShmBuffer( 64, 64 );
    wl_buffer *popupBuf = test.CreateShmBuffer( 32, 32 );
    ClientXdgSurfaceEvents topEvents;
    auto top = test.MapToplevel( topEvents, buf );

    SECTION( "mapped nested popups hold topmost keyboard focus and restore deferred focus on dismiss" )
    {
        test.server.Run( [&]
        {
            test.seat->KeyboardEnter( top.serverXdg->GetSurface() );
            test.seat->PointerEnter( top.serverXdg->GetSurface(), 5, 5 );
            test.seat->PointerButton( 1, BTN_LEFT, true );
        } );
        REQUIRE( test.client.Roundtrip() >= 0 );
        REQUIRE( logA.lastButtonSerial != 0 );
        REQUIRE( logA.lastKeyboardEnter == top.surface );

        ClientPopupEvents p1Ev, p2Ev;
        ClientXdgSurfaceEvents p1Xdg, p2Xdg;
        auto p1 = test.CreatePopup( top.xdg, p1Ev, p1Xdg, 0, 0, 10, 10, 32, 32, true, logA.lastButtonSerial, popupBuf );
        REQUIRE( logA.lastKeyboardEnter == p1.surface );
        auto p2 = test.CreatePopup( p1.xdg, p2Ev, p2Xdg, 0, 0, 10, 10, 32, 32, true, logA.lastButtonSerial, popupBuf );
        REQUIRE( logA.lastKeyboardEnter == p2.surface );

        xdg_popup_destroy( p2.popup ); xdg_surface_destroy( p2.xdg ); wl_surface_destroy( p2.surface );
        REQUIRE( test.client.Roundtrip() >= 0 );
        REQUIRE( logA.lastKeyboardEnter == p1.surface );

        // Focus requested for B during the grab takes effect once p1 is dismissed.
        test.server.Run( [&] { test.seat->KeyboardEnter( serverSurfB.get() ); } );
        REQUIRE( otherClient.Roundtrip() >= 0 );
        REQUIRE( logB.keyboardEnters == 0 );

        // An unmatched release must not dismiss an active popup grab.
        test.server.Run( [&]
        {
            test.seat->PointerEnter( serverSurfB.get(), 5, 5 );
            test.seat->PointerButton( 2, BTN_RIGHT, false );
        } );
        REQUIRE( test.client.Roundtrip() >= 0 );
        REQUIRE( p1Ev.popupDoneCount == 0 );

        test.server.Run( [&]
        {
            test.seat->PointerButton( 3, BTN_LEFT, true );
        } );
        REQUIRE( test.client.Roundtrip() >= 0 );
        REQUIRE( otherClient.Roundtrip() >= 0 );
        REQUIRE( p1Ev.popupDoneCount == 1 );
        REQUIRE( logB.pointerButtons == 0 );
        REQUIRE( logB.keyboardEnters == 1 );
        REQUIRE( logB.lastKeyboardEnter == surfB );

        xdg_popup_destroy( p1.popup ); xdg_surface_destroy( p1.xdg ); wl_surface_destroy( p1.surface );
    }

    SECTION( "outside click and touch dismiss topmost-first and clear other client focus" )
    {
        test.server.Run( [&] { test.seat->KeyboardEnter( serverSurfB.get() ); } );
        REQUIRE( otherClient.Roundtrip() >= 0 );
        REQUIRE( logB.keyboardEnters == 1 );

        std::vector<int> doneOrder;
        ClientPopupEvents p1Ev{ .doneOrder = &doneOrder, .orderTag = 1 };
        ClientPopupEvents p2Ev{ .doneOrder = &doneOrder, .orderTag = 2 };
        ClientXdgSurfaceEvents p1Xdg, p2Xdg;
        auto p1 = test.CreatePopup( top.xdg, p1Ev, p1Xdg, 0, 0, 10, 10, 32, 32, true );
        auto p2 = test.CreatePopup( p1.xdg, p2Ev, p2Xdg, 0, 0, 10, 10, 32, 32, true );

        test.server.Run( [&] { test.seat->KeyboardKey( 1, KEY_A, true ); } );
        REQUIRE( otherClient.Roundtrip() >= 0 );
        REQUIRE( logB.keyboardLeaves == 1 );
        REQUIRE( logB.keyboardKeys == 0 );

        test.server.Run( [&]
        {
            test.seat->PointerEnter( serverSurfB.get(), 5, 5 );
            test.seat->PointerButton( 2, BTN_LEFT, true );
        } );
        REQUIRE( test.client.Roundtrip() >= 0 );
        REQUIRE( otherClient.Roundtrip() >= 0 );
        REQUIRE( logB.pointerButtons == 0 );
        REQUIRE( doneOrder == std::vector<int>{ 2, 1 } );

        xdg_popup_destroy( p2.popup ); xdg_surface_destroy( p2.xdg ); wl_surface_destroy( p2.surface );
        xdg_popup_destroy( p1.popup ); xdg_surface_destroy( p1.xdg ); wl_surface_destroy( p1.surface );

        ClientPopupEvents p3Ev;
        ClientXdgSurfaceEvents p3Xdg;
        auto p3 = test.CreatePopup( top.xdg, p3Ev, p3Xdg, 0, 0, 10, 10, 32, 32, true );
        test.server.Run( [&] { test.seat->TouchDown( serverSurfB.get(), 1, 0, 5, 5 ); } );
        REQUIRE( test.client.Roundtrip() >= 0 );
        REQUIRE( otherClient.Roundtrip() >= 0 );
        REQUIRE( p3Ev.popupDoneCount == 1 );
        REQUIRE( logB.touchDowns == 0 );
        xdg_popup_destroy( p3.popup ); xdg_surface_destroy( p3.xdg ); wl_surface_destroy( p3.surface );
    }

    SECTION( "dismissed parent sends popup_done and re-grab switches seats" )
    {
        ClientPopupEvents p1Ev, p2Ev;
        ClientXdgSurfaceEvents p1Xdg, p2Xdg;
        auto p1 = test.CreatePopup( top.xdg, p1Ev, p1Xdg, 0, 0, 10, 10, 32, 32, true );
        test.server.Run( [&] { test.seat->CancelGrab(); } );
        REQUIRE( test.client.Roundtrip() >= 0 );
        REQUIRE( p1Ev.popupDoneCount == 1 );

        auto p2 = test.CreatePopup( p1.xdg, p2Ev, p2Xdg, 0, 0, 10, 10, 32, 32, true );
        REQUIRE( p2Ev.popupDoneCount == 1 );
        xdg_popup_destroy( p2.popup ); xdg_surface_destroy( p2.xdg ); wl_surface_destroy( p2.surface );
        xdg_popup_destroy( p1.popup ); xdg_surface_destroy( p1.xdg ); wl_surface_destroy( p1.surface );

        std::unique_ptr<Seat> seat2;
        test.server.Run( [&] { seat2 = std::make_unique<Seat>( &test.server.display, "seat1" ); } );
        wl_seat *wlSeat2 = test.client.Bind<wl_seat>( &wl_seat_interface, WlSeat::Version );

        ClientPopupEvents r1Ev, r2Ev;
        ClientXdgSurfaceEvents r1Xdg, r2Xdg;
        auto r1 = test.CreatePopup( top.xdg, r1Ev, r1Xdg, 0, 0, 10, 10, 32, 32, true );
        xdg_popup_grab( r1.popup, wlSeat2, 2 );
        REQUIRE( test.client.Roundtrip() >= 0 );

        test.server.Run( [&] { test.seat->CancelGrab(); } );
        REQUIRE( test.client.Roundtrip() >= 0 );
        REQUIRE( r1Ev.popupDoneCount == 0 );

        auto r2 = test.CreatePopup( r1.xdg, r2Ev, r2Xdg, 0, 0, 10, 10, 32, 32, true );
        REQUIRE( r2Ev.popupDoneCount == 1 );
        REQUIRE( r1Ev.popupDoneCount == 0 );

        test.server.Run( [&] { seat2->CancelGrab(); } );
        REQUIRE( test.client.Roundtrip() >= 0 );
        REQUIRE( r1Ev.popupDoneCount == 1 );

        xdg_popup_destroy( r2.popup ); xdg_surface_destroy( r2.xdg ); wl_surface_destroy( r2.surface );
        xdg_popup_destroy( r1.popup ); xdg_surface_destroy( r1.xdg ); wl_surface_destroy( r1.surface );
        wl_seat_destroy( wlSeat2 );
        test.server.Run( [&] { seat2.reset(); } );
    }

    test.server.Run( [&] { top.serverXdg = nullptr; serverSurfB = nullptr; } );
    wl_buffer_destroy( popupBuf );
    wl_buffer_destroy( buf );
    xdg_toplevel_destroy( top.toplevel );
    xdg_surface_destroy( top.xdg );
    wl_surface_destroy( top.surface );
    wl_pointer_destroy( ptrA );
    wl_keyboard_destroy( kbA );
    wl_surface_destroy( surfB );
    wl_pointer_destroy( ptrB );
    wl_touch_destroy( touchB );
    wl_keyboard_destroy( kbB );
}

TEST_CASE( "xdg_shell protocol errors", "[wayland_xdg_shell]" )
{
    SECTION( "unconfigured buffer on commit" )
    {
        XdgTestFixture test;
        wl_surface *surf = wl_compositor_create_surface( test.compositor );
        xdg_surface *xdg = xdg_wm_base_get_xdg_surface( test.wmBase, surf );
        xdg_surface_get_toplevel( xdg );
        wl_buffer *buf = test.CreateShmBuffer( 4, 4 );
        wl_surface_attach( surf, buf, 0, 0 );
        wl_surface_commit( surf );
        REQUIRE( test.client.ProtocolError() == XDG_SURFACE_ERROR_UNCONFIGURED_BUFFER );
        wl_buffer_destroy( buf );
    }

    SECTION( "popup maps before parent" )
    {
        XdgTestFixture test;
        wl_surface *parentSurf = wl_compositor_create_surface( test.compositor );
        xdg_surface *parentXdg = xdg_wm_base_get_xdg_surface( test.wmBase, parentSurf );
        xdg_surface_get_toplevel( parentXdg );

        ClientPopupEvents p1Ev;
        ClientXdgSurfaceEvents p1Xdg;
        wl_buffer *buf = test.CreateShmBuffer( 20, 20 );
        auto popup = test.CreatePopup( parentXdg, p1Ev, p1Xdg, 0, 0, 10, 10, 20, 20, true );
        auto xdg = test.client.ServerObject<XdgSurface>( popup.xdg );
        test.server.Run( [&] { xdg->SendConfigure(); } );
        REQUIRE( test.client.Roundtrip() >= 0 );
        REQUIRE( !p1Xdg.configures.empty() );
        xdg_surface_ack_configure( popup.xdg, p1Xdg.configures.back() );
        wl_surface_attach( popup.surface, buf, 0, 0 );
        wl_surface_commit( popup.surface );
        REQUIRE( test.client.ProtocolError() == XDG_WM_BASE_ERROR_INVALID_POPUP_PARENT );
        wl_buffer_destroy( buf );
    }

    SECTION( "popup grab after map" )
    {
        XdgTestFixture test;
        ClientXdgSurfaceEvents parentEvents, p1Xdg;
        ClientPopupEvents p1Ev;
        wl_buffer *buf = test.CreateShmBuffer( 20, 20 );
        auto parent = test.MapToplevel( parentEvents, buf );
        auto p1 = test.CreatePopup( parent.xdg, p1Ev, p1Xdg, 0, 0, 10, 10, 20, 20, false, 0, buf );
        xdg_popup_grab( p1.popup, test.wlSeat, 1 );
        REQUIRE( test.client.ProtocolError() == XDG_POPUP_ERROR_INVALID_GRAB );
        wl_buffer_destroy( buf );
    }

    SECTION( "popup grab on ungrabbed parent popup" )
    {
        XdgTestFixture test;
        wl_surface *parentSurf = wl_compositor_create_surface( test.compositor );
        xdg_surface *parentXdg = xdg_wm_base_get_xdg_surface( test.wmBase, parentSurf );
        xdg_surface_get_toplevel( parentXdg );

        xdg_positioner *pos = xdg_wm_base_create_positioner( test.wmBase );
        xdg_positioner_set_size( pos, 20, 20 );
        xdg_positioner_set_anchor_rect( pos, 0, 0, 10, 10 );

        wl_surface *p1Surf = wl_compositor_create_surface( test.compositor );
        xdg_surface *p1Xdg = xdg_wm_base_get_xdg_surface( test.wmBase, p1Surf );
        xdg_surface_get_popup( p1Xdg, parentXdg, pos );

        wl_surface *p2Surf = wl_compositor_create_surface( test.compositor );
        xdg_surface *p2Xdg = xdg_wm_base_get_xdg_surface( test.wmBase, p2Surf );
        xdg_popup *p2 = xdg_surface_get_popup( p2Xdg, p1Xdg, pos );
        xdg_positioner_destroy( pos );

        xdg_popup_grab( p2, test.wlSeat, 1 );
        REQUIRE( test.client.ProtocolError() == XDG_POPUP_ERROR_INVALID_GRAB );
    }

    SECTION( "popup non-topmost destroy and sibling creation order" )
    {
        XdgTestFixture test;
        wl_buffer *rootBuf = test.CreateShmBuffer( 64, 64 );
        wl_buffer *popBuf = test.CreateShmBuffer( 20, 20 );

        ClientXdgSurfaceEvents rootEvents;
        auto root = test.MapToplevel( rootEvents, rootBuf );

        struct PopupHandle
        {
            ClientXdgSurfaceEvents xdgEv;
            ClientPopupEvents popEv;
            wl_surface *s = nullptr;
            xdg_surface *x = nullptr;
            xdg_popup *p = nullptr;
            Rc<XdgSurface> serverXdg;
        };

        auto makePopup = [&]( xdg_surface *parent, xdg_positioner *pos, bool map, bool grab = false )
        {
            auto h = std::make_unique<PopupHandle>();
            h->s = wl_compositor_create_surface( test.compositor );
            h->x = xdg_wm_base_get_xdg_surface( test.wmBase, h->s );
            xdg_surface_add_listener( h->x, &s_XdgSurfaceListener, &h->xdgEv );
            h->p = xdg_surface_get_popup( h->x, parent, pos );
            xdg_popup_add_listener( h->p, &s_XdgPopupListener, &h->popEv );
            h->serverXdg = test.client.ServerObject<XdgSurface>( h->x );
            if ( grab )
                xdg_popup_grab( h->p, test.wlSeat, 1 );
            wl_surface_commit( h->s );
            test.server.Run( [&] { h->serverXdg->SendConfigure(); } );
            REQUIRE( test.client.Roundtrip() >= 0 );
            REQUIRE( !h->xdgEv.configures.empty() );
            xdg_surface_ack_configure( h->x, h->xdgEv.configures.back() );
            if ( map )
            {
                wl_surface_attach( h->s, popBuf, 0, 0 );
                wl_surface_commit( h->s );
                REQUIRE( test.client.Roundtrip() >= 0 );
            }
            return h;
        };

        xdg_positioner *pos = xdg_wm_base_create_positioner( test.wmBase );
        xdg_positioner_set_size( pos, 20, 20 );
        xdg_positioner_set_anchor_rect( pos, 0, 0, 10, 10 );

        SECTION( "parent popup with living child is rejected" )
        {
            auto a = makePopup( root.xdg, pos, true );
            auto b = makePopup( a->x, pos, true );
            xdg_popup_destroy( a->p );
            REQUIRE( test.client.ProtocolError() == XDG_WM_BASE_ERROR_NOT_THE_TOPMOST_POPUP );
        }

        SECTION( "non-topmost grabbing popup is rejected" )
        {
            auto a = makePopup( root.xdg, pos, true, true );
            auto b = makePopup( root.xdg, pos, true, true );
            xdg_popup_destroy( a->p );
            REQUIRE( test.client.ProtocolError() == XDG_WM_BASE_ERROR_NOT_THE_TOPMOST_POPUP );
        }

        SECTION( "unmapping grabbing popup falls back when another grabbing popup is unmapped" )
        {
            test.server.Run( [&] { test.seat->KeyboardEnter( root.serverXdg->GetSurface() ); } );
            auto p1 = makePopup( root.xdg, pos, false, true );
            auto p2 = makePopup( root.xdg, pos, true, true );

            WlSurface *focus = nullptr;
            test.server.Run( [&] { focus = test.seat->GetKeyboardFocus(); } );
            REQUIRE( focus == p2->serverXdg->GetSurface() );

            xdg_popup_destroy( p2->p );
            REQUIRE( test.client.Roundtrip() >= 0 );
            test.server.Run( [&] { focus = test.seat->GetKeyboardFocus(); } );
            REQUIRE( focus == root.serverXdg->GetSurface() );

            xdg_surface_destroy( p2->x );
            wl_surface_destroy( p2->s );
            xdg_popup_destroy( p1->p );
            xdg_surface_destroy( p1->x );
            wl_surface_destroy( p1->s );
        }

        SECTION( "sibling creation order governs painting and teardown" )
        {
            auto a = makePopup( root.xdg, pos, true );
            auto b = makePopup( root.xdg, pos, true );
            auto c = makePopup( a->x, pos, true );

            std::vector<WlSurface *> order;
            test.server.Run( [&]
            {
                root.serverXdg->ForEachPopupSurface( [&]( WlSurface *s, i32, i32 ) { order.push_back( s ); } );
            } );
            REQUIRE( order == std::vector<WlSurface *>{
                a->serverXdg->GetSurface(),
                b->serverXdg->GetSurface(),
                c->serverXdg->GetSurface() } );

            // Destroying newest nested popup C and non-grabbing sibling A before B is valid.
            xdg_popup_destroy( c->p );
            xdg_surface_destroy( c->x );
            wl_surface_destroy( c->s );
            xdg_popup_destroy( a->p );
            xdg_surface_destroy( a->x );
            wl_surface_destroy( a->s );
            REQUIRE( test.client.Roundtrip() >= 0 );

            xdg_popup_destroy( b->p );
            xdg_surface_destroy( b->x );
            wl_surface_destroy( b->s );
        }

        SECTION( "unmapping the root dismisses grabs across branches newest first" )
        {
            std::vector<int> done;
            auto a = makePopup( root.xdg, pos, true, true );
            auto b = makePopup( root.xdg, pos, true, true );
            auto c = makePopup( a->x, pos, GENERATE( true, false ), true );
            a->popEv.doneOrder = b->popEv.doneOrder = c->popEv.doneOrder = &done;
            a->popEv.orderTag = 1;
            b->popEv.orderTag = 2;
            c->popEv.orderTag = 3;

            wl_surface_attach( root.surface, nullptr, 0, 0 );
            wl_surface_commit( root.surface );
            REQUIRE( test.client.Roundtrip() >= 0 );
            REQUIRE( done == std::vector<int>{ 3, 2, 1 } );

            for ( auto *popup : { c.get(), b.get(), a.get() } )
            {
                xdg_popup_destroy( popup->p );
                xdg_surface_destroy( popup->x );
                wl_surface_destroy( popup->s );
            }
        }

        SECTION( "queued SHM children cannot outlive a destroyed popup" )
        {
            Rc<WaylandGlobal> global;
            test.server.Run( [&]
            {
                global = WaylandGlobal::Create<WlSubcompositor>( test.server.display.GetWlDisplay() );
            } );
            auto *subcompositor = test.client.Bind<wl_subcompositor>( &wl_subcompositor_interface, WlSubcompositor::Version );
            auto popup = makePopup( root.xdg, pos, true );
            wl_surface *child = wl_compositor_create_surface( test.compositor );
            wl_subsurface *sub = wl_subcompositor_get_subsurface( subcompositor, child, popup->s );
            wl_subsurface_set_desync( sub );
            wl_surface_attach( child, popBuf, 0, 0 );
            wl_surface_commit( child );
            Rc<WlSurface> childObj = test.client.ServerObject<WlSurface>( child );

            auto getLink = [&]
            {
                REQUIRE( test.client.Roundtrip() >= 0 );
                gamescope::WaylandServer::ChildSurfaceLink link;
                test.server.Run( [&] { link = gamescope::WaylandServer::GetChildSurfaceLink( childObj.get() ); } );
                return link;
            };
            REQUIRE( getLink().root == root.serverXdg->GetSurface() );
            xdg_popup_destroy( popup->p );
            auto link = getLink();
            REQUIRE_FALSE( link.root );
            REQUIRE_FALSE( link.CanKeepTexture( true ) );
            xdg_surface_destroy( popup->x );
            link = getLink();
            REQUIRE_FALSE( link.root );
            REQUIRE_FALSE( link.CanKeepTexture( true ) );

            wl_subsurface_destroy( sub );
            wl_surface_destroy( child );
            wl_surface_destroy( popup->s );
            wl_subcompositor_destroy( subcompositor );
            test.server.Run( [&]
            {
                childObj = nullptr;
                global = nullptr;
            } );
        }

        SECTION( "dismissing unmapped popup still notifies surface unmap" )
        {
            struct UnmapObs final : IWlSurfaceObserver
            {
                int count = 0;
                void OnUnmapped( WlSurface & ) override { ++count; }
            } obs;

            auto p = makePopup( root.xdg, pos, false );
            test.server.Run( [&]
            {
                p->serverXdg->GetSurface()->AddObserver( &obs );
                p->serverXdg->GetPopup()->SendPopupDone();
                p->serverXdg->GetSurface()->RemoveObserver( &obs );
            } );
            REQUIRE( obs.count == 1 );
            xdg_popup_destroy( p->p );
            xdg_surface_destroy( p->x );
            wl_surface_destroy( p->s );
        }

        xdg_positioner_destroy( pos );
        xdg_toplevel_destroy( root.toplevel );
        xdg_surface_destroy( root.xdg );
        wl_surface_destroy( root.surface );
        wl_buffer_destroy( popBuf );
        wl_buffer_destroy( rootBuf );
    }
}

TEST_CASE( "XdgToplevel disconnect does not re-enter dying surface into Seat", "[wayland_xdg_shell]" )
{
    XdgTestFixture test;
    WlSurface *mouseFocus = nullptr;
    XdgSurface *topXdg = nullptr;
    XdgSurface *popXdg = nullptr;

    struct SurfaceObs final : IWlSurfaceObserver
    {
        Seat *seat = nullptr;
        WlSurface **mouseFocus = nullptr;

        SurfaceObs( Seat *seat, WlSurface **mouseFocus )
            : seat{ seat }, mouseFocus{ mouseFocus } {}

        void OnUnmapped( WlSurface &surf ) override
        {
            if ( seat->GetPointerFocus() == &surf && *mouseFocus )
                seat->PointerEnter( *mouseFocus, 10, 10 );
        }

        void OnSurfaceDestroyed( WlSurface &surf ) override
        {
            if ( *mouseFocus == &surf )
                *mouseFocus = nullptr;
        }
    } surfObs{ test.seat.get(), &mouseFocus };

    struct ShellObs final : IXdgShellObserver
    {
        XdgSurface **top = nullptr;
        XdgSurface **pop = nullptr;
        SurfaceObs *surfObs = nullptr;

        ShellObs( XdgSurface **top, XdgSurface **pop, SurfaceObs *surfObs )
            : top{ top }, pop{ pop }, surfObs{ surfObs } {}

        void OnNewToplevel( XdgToplevel &toplevel ) override
        {
            *top = toplevel.GetBase();
            toplevel.GetBase()->GetSurface()->AddObserver( surfObs );
        }

        void OnNewPopup( XdgPopup &popup ) override
        {
            *pop = popup.GetBase();
            popup.GetBase()->GetSurface()->AddObserver( surfObs );
        }
    } shellObs{ &topXdg, &popXdg, &surfObs };

    test.server.Run( [&] { test.shell->AddObserver( &shellObs ); } );

    std::optional<WaylandTestClient> c{ test.server };
    wl_compositor *comp = c->Bind<wl_compositor>( &wl_compositor_interface, WlCompositor::Version );
    wl_shm *shm = c->Bind<wl_shm>( &wl_shm_interface, 1 );
    xdg_wm_base *wmBase = c->Bind<xdg_wm_base>( &xdg_wm_base_interface, XdgWmBase::Version );
    wl_seat *wlSeat = c->Bind<wl_seat>( &wl_seat_interface, WlSeat::Version );
    REQUIRE( wl_seat_get_pointer( wlSeat ) != nullptr );

    ClientXdgSurfaceEvents topEvents, popEvents;
    wl_surface *topSurf = wl_compositor_create_surface( comp );
    xdg_surface *topXdgProxy = xdg_wm_base_get_xdg_surface( wmBase, topSurf );
    xdg_surface_add_listener( topXdgProxy, &s_XdgSurfaceListener, &topEvents );
    REQUIRE( xdg_surface_get_toplevel( topXdgProxy ) != nullptr );
    wl_surface_commit( topSurf );
    REQUIRE( c->Roundtrip() >= 0 );
    test.server.Run( [&] { topXdg->SendConfigure(); } );
    REQUIRE( c->Roundtrip() >= 0 );
    xdg_surface_ack_configure( topXdgProxy, topEvents.configures.back() );
    wl_surface_attach( topSurf, test.pool.CreateBuffer( shm, 64, 64 ), 0, 0 );
    wl_surface_commit( topSurf );
    REQUIRE( c->Roundtrip() >= 0 );

    wl_surface *popSurf = wl_compositor_create_surface( comp );
    xdg_surface *popXdgProxy = xdg_wm_base_get_xdg_surface( wmBase, popSurf );
    xdg_surface_add_listener( popXdgProxy, &s_XdgSurfaceListener, &popEvents );
    xdg_positioner *pos = xdg_wm_base_create_positioner( wmBase );
    xdg_positioner_set_size( pos, 32, 32 );
    xdg_positioner_set_anchor_rect( pos, 0, 0, 10, 10 );
    REQUIRE( xdg_surface_get_popup( popXdgProxy, topXdgProxy, pos ) != nullptr );
    xdg_positioner_destroy( pos );
    wl_surface_commit( popSurf );
    REQUIRE( c->Roundtrip() >= 0 );
    test.server.Run( [&] { popXdg->SendConfigure(); } );
    REQUIRE( c->Roundtrip() >= 0 );
    xdg_surface_ack_configure( popXdgProxy, popEvents.configures.back() );
    wl_surface_attach( popSurf, test.pool.CreateBuffer( shm, 32, 32 ), 0, 0 );
    wl_surface_commit( popSurf );
    REQUIRE( c->Roundtrip() >= 0 );

    test.server.Run( [&]
    {
        mouseFocus = topXdg->GetSurface();
        test.seat->PointerEnter( popXdg->GetSurface(), 5, 5 );
    } );
    REQUIRE( c->Roundtrip() >= 0 );

    // Disconnect abruptly so libwayland destroys wl_surface before xdg_surface.
    c.reset();

    WlSurface *focusAfter = nullptr;
    test.server.Run( [&]
    {
        focusAfter = test.seat->GetPointerFocus();
        test.seat->PointerClearFocus();
        test.shell->RemoveObserver( &shellObs );
    } );
    REQUIRE( focusAfter == nullptr );
}

TEST_CASE( "XdgToplevel idle configure is delivered without another client request", "[wayland_xdg_shell]" )
{
    XdgTestFixture test;
    ClientXdgSurfaceEvents xEvents;
    ClientToplevelEvents tEvents;
    wl_buffer *buf = test.CreateShmBuffer( 64, 64 );
    auto top = test.MapToplevel( xEvents, buf, &tEvents );

    const size_t priorConfigures = xEvents.configures.size();
    while ( wl_display_prepare_read( test.client.display ) != 0 )
        wl_display_dispatch_pending( test.client.display );
    wl_display_flush( test.client.display );

    test.server.Run( [&] { top.serverXdg->GetToplevel()->SetActivated( true ); } );

    pollfd pfd{ .fd = wl_display_get_fd( test.client.display ), .events = POLLIN };
    int ret = poll( &pfd, 1, 500 );
    if ( ret > 0 )
    {
        REQUIRE( wl_display_read_events( test.client.display ) == 0 );
        wl_display_dispatch_pending( test.client.display );
    }
    else
    {
        wl_display_cancel_read( test.client.display );
    }

    REQUIRE( ret > 0 );
    REQUIRE( xEvents.configures.size() > priorConfigures );

    test.server.Run( [&] { top.serverXdg = nullptr; } );
    wl_buffer_destroy( buf );
    xdg_toplevel_destroy( top.toplevel );
    xdg_surface_destroy( top.xdg );
    wl_surface_destroy( top.surface );
}
