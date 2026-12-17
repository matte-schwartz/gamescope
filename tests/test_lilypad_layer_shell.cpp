#include <catch2/catch_test_macros.hpp>

#include "lilypad_test_display.hpp"

#include <Lilypad/Wayland/Core/wl_compositor.h>
#include <Lilypad/Wayland/Core/wl_output.h>
#include <Lilypad/Wayland/Core/wl_seat.h>
#include <Lilypad/Wayland/Core/wl_shm.h>
#include <Lilypad/Wayland/WLR/wlr_layer_shell_v1.h>
#include <Lilypad/Wayland/XDG/xdg_shell.h>

#define namespace _namespace
#include <wlr-layer-shell-unstable-v1-client-protocol.h>
#undef namespace
#include <xdg-shell-client-protocol.h>

#include <optional>

using namespace lilypad;

namespace
{
    struct TestLayerShellObserver final : public IWlrLayerShellV1Observer
    {
        void OnNewLayerSurface( WlrLayerSurfaceV1 &surface ) override { surfaces.push_back( &surface ); }
        std::vector<WlrLayerSurfaceV1 *> surfaces;
    };

    struct TestLayerSurfaceObserver final : public IWlrLayerSurfaceV1Observer
    {
        void OnMap( WlrLayerSurfaceV1 & ) override { ++mapCount; }
        void OnUnmap( WlrLayerSurfaceV1 & ) override { ++unmapCount; }
        void OnCommit( WlrLayerSurfaceV1 &surface ) override
        {
            ++commitCount;
            lastInitialCommit = surface.IsInitialCommit();
            if ( configureOnInitial && surface.IsInitialCommit() )
                surface.Configure( configureWidth, configureHeight );
        }
        void OnNewPopup( WlrLayerSurfaceV1 &, XdgPopup & ) override { ++newPopupCount; }
        void OnDestroy( WlrLayerSurfaceV1 & ) override { ++destroyCount; }

        bool configureOnInitial = false;
        u32 configureWidth = 200;
        u32 configureHeight = 40;
        int mapCount = 0;
        int unmapCount = 0;
        int commitCount = 0;
        int newPopupCount = 0;
        int destroyCount = 0;
        bool lastInitialCommit = false;
    };

    struct ClientLayerEvents
    {
        struct Configure { uint32_t serial = 0; uint32_t width = 0; uint32_t height = 0; };
        std::vector<Configure> configures;
        int closedCount = 0;
    };

    struct ClientXdgSurfaceEvents { std::vector<uint32_t> configures; };
    struct ClientPopupEvents { int configureCount = 0; int popupDoneCount = 0; };

    const zwlr_layer_surface_v1_listener s_LayerSurfaceListener =
    {
        .configure = []( void *data, zwlr_layer_surface_v1 *, uint32_t serial, uint32_t width, uint32_t height )
        {
            static_cast<ClientLayerEvents *>( data )->configures.push_back( { serial, width, height } );
        },
        .closed = []( void *data, zwlr_layer_surface_v1 * )
        {
            ++static_cast<ClientLayerEvents *>( data )->closedCount;
        },
    };
    const xdg_surface_listener s_XdgSurfaceListener =
    {
        .configure = []( void *data, xdg_surface *, uint32_t serial )
        {
            static_cast<ClientXdgSurfaceEvents *>( data )->configures.push_back( serial );
        },
    };
    const xdg_popup_listener s_XdgPopupListener =
    {
        .configure = []( void *data, xdg_popup *, int32_t, int32_t, int32_t, int32_t )
        {
            ++static_cast<ClientPopupEvents *>( data )->configureCount;
        },
        .popup_done = []( void *data, xdg_popup * )
        {
            ++static_cast<ClientPopupEvents *>( data )->popupDoneCount;
        },
    };

    struct LayerTestFixture
    {
        WaylandTestDisplay server;
        Rc<WaylandGlobal> compositorGlobal;
        Rc<WaylandGlobal> shmGlobal;
        std::unique_ptr<WaylandOutput> output;
        std::unique_ptr<XdgShell> xdgShell;
        std::unique_ptr<WlrLayerShellV1> layerShell;
        TestLayerShellObserver shellObserver;

        WaylandTestClient client{ server };
        wl_compositor *compositor = nullptr;
        wl_shm *shm = nullptr;
        wl_output *wlOutput = nullptr;
        xdg_wm_base *wmBase = nullptr;
        zwlr_layer_shell_v1 *zwlrLayerShell = nullptr;
        TestShmPool pool;

        LayerTestFixture()
        {
            server.Run( [this]
            {
                server.display.LinkShmFormatProvider( new TestShmFormatProvider( { DRM_FORMAT_ARGB8888 } ) );
                compositorGlobal = WaylandGlobal::Create<WlCompositor>( server.display.GetWlDisplay() );
                shmGlobal = WaylandGlobal::Create<WlShm>( server.display.GetWlDisplay() );
                output = std::make_unique<WaylandOutput>(
                    &server.display,
                    "DP-1",
                    WaylandOutputMode{ 1920, 1080, 60000 } );
                xdgShell = std::make_unique<XdgShell>( &server.display );
                layerShell = std::make_unique<WlrLayerShellV1>( &server.display );
                layerShell->AddObserver( &shellObserver );
            } );

            compositor = client.Bind<wl_compositor>( &wl_compositor_interface, WlCompositor::Version );
            shm = client.Bind<wl_shm>( &wl_shm_interface, 1 );
            wlOutput = client.Bind<wl_output>( &wl_output_interface, WlOutput::Version );
            wmBase = client.Bind<xdg_wm_base>( &xdg_wm_base_interface, XdgWmBase::Version );
            zwlrLayerShell = client.Bind<zwlr_layer_shell_v1>( &zwlr_layer_shell_v1_interface, ZwlrLayerShellV1::Version );
        }

        ~LayerTestFixture()
        {
            server.Run( [this]
            {
                layerShell.reset();
                xdgShell.reset();
                output.reset();
                compositorGlobal = nullptr;
                shmGlobal = nullptr;
                server.display.LinkShmFormatProvider( nullptr );
            } );
        }

        wl_buffer *CreateShmBuffer( int32_t width, int32_t height )
        {
            return pool.CreateBuffer( shm, width, height );
        }

        struct LayerHandle
        {
            wl_surface *surface = nullptr;
            zwlr_layer_surface_v1 *layer = nullptr;
            Rc<WlrLayerSurfaceV1> serverObj;
        };

        LayerHandle MapLayerSurface( uint32_t width, uint32_t height, ClientLayerEvents &events,
                                     wl_buffer *buf, TestLayerSurfaceObserver *obs = nullptr )
        {
            LayerHandle h;
            h.surface = wl_compositor_create_surface( compositor );
            h.layer = zwlr_layer_shell_v1_get_layer_surface(
                zwlrLayerShell, h.surface, wlOutput, ZWLR_LAYER_SHELL_V1_LAYER_TOP, "dock" );
            zwlr_layer_surface_v1_add_listener( h.layer, &s_LayerSurfaceListener, &events );
            zwlr_layer_surface_v1_set_size( h.layer, width, height );
            h.serverObj = client.ServerObject<WlrLayerSurfaceV1>( h.layer );
            if ( obs )
            {
                obs->configureOnInitial = true;
                obs->configureWidth = width;
                obs->configureHeight = height;
                server.Run( [&] { h.serverObj->AddObserver( obs ); } );
            }
            wl_surface_commit( h.surface );
            if ( !obs )
                server.Run( [&] { h.serverObj->Configure( width, height ); } );
            REQUIRE( client.Roundtrip() >= 0 );
            REQUIRE( !events.configures.empty() );
            zwlr_layer_surface_v1_ack_configure( h.layer, events.configures.back().serial );
            wl_surface_attach( h.surface, buf, 0, 0 );
            wl_surface_commit( h.surface );
            REQUIRE( client.Roundtrip() >= 0 );
            return h;
        }
    };
}

TEST_CASE( "zwlr_layer_surface_v1 lifecycle and popups", "[wayland_layer_shell]" )
{
    SECTION( "lifecycle, popup hosting, and close dismissal" )
    {
        LayerTestFixture test;
        ClientLayerEvents layerEvents;
        TestLayerSurfaceObserver obs;
        wl_buffer *layerBuf = test.CreateShmBuffer( 200, 40 );
        auto layer = test.MapLayerSurface( 200, 40, layerEvents, layerBuf, &obs );
        REQUIRE( test.shellObserver.surfaces.size() == 1 );
        REQUIRE( obs.mapCount == 1 );

        // Double-buffered layer state applies on commit.
        zwlr_layer_surface_v1_set_layer( layer.layer, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY );
        zwlr_layer_surface_v1_set_exclusive_zone( layer.layer, 40 );
        REQUIRE( test.client.Roundtrip() >= 0 );
        LayerSurfaceState state;
        test.server.Run( [&] { state = layer.serverObj->GetCurrent(); } );
        REQUIRE( state.layer == ZWLR_LAYER_SHELL_V1_LAYER_TOP );
        REQUIRE( state.exclusiveZone == 0 );
        wl_surface_commit( layer.surface );
        REQUIRE( test.client.Roundtrip() >= 0 );
        test.server.Run( [&] { state = layer.serverObj->GetCurrent(); } );
        REQUIRE( state.layer == ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY );
        REQUIRE( state.exclusiveZone == 40 );

        xdg_positioner *pos = xdg_wm_base_create_positioner( test.wmBase );
        xdg_positioner_set_size( pos, 80, 50 );
        xdg_positioner_set_anchor_rect( pos, 10, 30, 20, 10 );
        xdg_positioner_set_anchor( pos, XDG_POSITIONER_ANCHOR_BOTTOM_LEFT );
        xdg_positioner_set_gravity( pos, XDG_POSITIONER_GRAVITY_BOTTOM_RIGHT );

        wl_surface *popSurf = wl_compositor_create_surface( test.compositor );
        xdg_surface *popXdg = xdg_wm_base_get_xdg_surface( test.wmBase, popSurf );
        ClientXdgSurfaceEvents popXdgEvents;
        xdg_surface_add_listener( popXdg, &s_XdgSurfaceListener, &popXdgEvents );
        xdg_popup *popProxy = xdg_surface_get_popup( popXdg, nullptr, pos );
        ClientPopupEvents popEvents;
        xdg_popup_add_listener( popProxy, &s_XdgPopupListener, &popEvents );
        zwlr_layer_surface_v1_get_popup( layer.layer, popProxy );
        xdg_positioner_destroy( pos );

        Rc<XdgSurface> popXdgObj = test.client.ServerObject<XdgSurface>( popXdg );
        wl_surface_commit( popSurf );
        test.server.Run( [&] { popXdgObj->SendConfigure(); } );
        REQUIRE( test.client.Roundtrip() >= 0 );
        REQUIRE( obs.newPopupCount == 1 );
        wl_buffer *popBuf = test.CreateShmBuffer( 80, 50 );
        xdg_surface_ack_configure( popXdg, popXdgEvents.configures[0] );
        wl_surface_attach( popSurf, popBuf, 0, 0 );
        wl_surface_commit( popSurf );
        REQUIRE( test.client.Roundtrip() >= 0 );

        struct Visited { WlSurface *surface; i32 x; i32 y; };
        std::vector<Visited> visited;
        test.server.Run( [&]
        {
            layer.serverObj->ForEachPopupSurface( [&]( WlSurface *s, i32 x, i32 y )
            {
                visited.push_back( { s, x, y } );
            } );
        } );
        REQUIRE( visited.size() == 1 );
        REQUIRE( visited[0].surface == popXdgObj->GetSurface() );
        REQUIRE( visited[0].x == 10 );
        REQUIRE( visited[0].y == 40 );

        wl_surface_attach( layer.surface, nullptr, 0, 0 );
        wl_surface_commit( layer.surface );
        REQUIRE( test.client.Roundtrip() >= 0 );
        REQUIRE( popEvents.popupDoneCount == 1 );
        REQUIRE( obs.unmapCount == 1 );

        xdg_popup_destroy( popProxy );
        xdg_surface_destroy( popXdg );
        wl_surface_destroy( popSurf );
        zwlr_layer_surface_v1_destroy( layer.layer );
        wl_surface_destroy( layer.surface );
        wl_buffer_destroy( popBuf );
        wl_buffer_destroy( layerBuf );
        test.server.Run( [&]
        {
            popXdgObj = nullptr;
            layer.serverObj = nullptr;
        } );
    }

    SECTION( "role conflict" )
    {
        LayerTestFixture test;
        wl_surface *surf = wl_compositor_create_surface( test.compositor );
        zwlr_layer_shell_v1_get_layer_surface( test.zwlrLayerShell, surf, nullptr, ZWLR_LAYER_SHELL_V1_LAYER_TOP, "a" );
        zwlr_layer_shell_v1_get_layer_surface( test.zwlrLayerShell, surf, nullptr, ZWLR_LAYER_SHELL_V1_LAYER_TOP, "b" );
        REQUIRE( test.client.ProtocolError() == ZWLR_LAYER_SHELL_V1_ERROR_ROLE );
    }

    SECTION( "buffer committed before configure" )
    {
        LayerTestFixture test;
        wl_surface *surf = wl_compositor_create_surface( test.compositor );
        zwlr_layer_surface_v1 *layer = zwlr_layer_shell_v1_get_layer_surface(
            test.zwlrLayerShell, surf, nullptr, ZWLR_LAYER_SHELL_V1_LAYER_TOP, "panel" );
        zwlr_layer_surface_v1_set_size( layer, 20, 20 );
        wl_buffer *buf = test.CreateShmBuffer( 20, 20 );
        wl_surface_attach( surf, buf, 0, 0 );
        wl_surface_commit( surf );
        REQUIRE( test.client.ProtocolError() == ZWLR_LAYER_SURFACE_V1_ERROR_INVALID_SURFACE_STATE );
        wl_buffer_destroy( buf );
    }

    SECTION( "remapping with bare commit preserves size and anchors" )
    {
        LayerTestFixture test;
        wl_buffer *buf = test.CreateShmBuffer( 64, 64 );
        ClientLayerEvents events;
        auto layer = test.MapLayerSurface( 64, 64, events, buf );

        wl_surface_attach( layer.surface, nullptr, 0, 0 );
        wl_surface_commit( layer.surface );
        REQUIRE( test.client.Roundtrip() >= 0 );

        wl_surface_commit( layer.surface );
        REQUIRE( test.client.Roundtrip() >= 0 );
        bool isInitialCommit = false;
        test.server.Run( [&] { isInitialCommit = layer.serverObj->IsInitialCommit(); } );
        REQUIRE( isInitialCommit );

        zwlr_layer_surface_v1_destroy( layer.layer );
        wl_surface_destroy( layer.surface );
        wl_buffer_destroy( buf );
        test.server.Run( [&] { layer.serverObj = nullptr; } );
    }

    SECTION( "get_popup ignores already dismissed popup" )
    {
        LayerTestFixture test;
        wl_buffer *buf = test.CreateShmBuffer( 64, 64 );
        ClientLayerEvents layerEvents;
        auto layer = test.MapLayerSurface( 64, 64, layerEvents, buf );

        wl_surface *popSurf = wl_compositor_create_surface( test.compositor );
        xdg_surface *popXdg = xdg_wm_base_get_xdg_surface( test.wmBase, popSurf );
        xdg_positioner *pos = xdg_wm_base_create_positioner( test.wmBase );
        xdg_positioner_set_size( pos, 32, 32 );
        xdg_positioner_set_anchor_rect( pos, 0, 0, 10, 10 );
        xdg_popup *popProxy = xdg_surface_get_popup( popXdg, nullptr, pos );
        xdg_positioner_destroy( pos );
        REQUIRE( test.client.Roundtrip() >= 0 );

        Rc<XdgPopup> popObj = test.client.ServerObject<XdgPopup>( popProxy );
        test.server.Run( [&] { popObj->SendPopupDone(); } );
        REQUIRE( test.client.Roundtrip() >= 0 );

        zwlr_layer_surface_v1_get_popup( layer.layer, popProxy );
        REQUIRE( test.client.Roundtrip() >= 0 );

        xdg_popup_destroy( popProxy );
        xdg_surface_destroy( popXdg );
        wl_surface_destroy( popSurf );
        zwlr_layer_surface_v1_destroy( layer.layer );
        wl_surface_destroy( layer.surface );
        wl_buffer_destroy( buf );
        test.server.Run( [&]
        {
            popObj = nullptr;
            layer.serverObj = nullptr;
        } );
    }
}

TEST_CASE( "WlrLayerSurfaceV1 unmaps before dismissing popups and notifies surface observers", "[wayland_layer_shell]" )
{
    auto runTeardown = []( bool disconnect )
    {
        LayerTestFixture test;
        std::unique_ptr<Seat> seat;
        std::vector<WlSurface *> overlays;
        WlrLayerSurfaceV1 *layerSrv = nullptr;
        XdgSurface *popXdg = nullptr;
        int layerUnmapped = 0;
        int spuriousEnters = 0;
        Seat *seatRaw = nullptr;

        struct SurfaceObs final : IWlSurfaceObserver
        {
            Seat **seat = nullptr;
            std::vector<WlSurface *> *overlays = nullptr;
            WlrLayerSurfaceV1 **layerSrv = nullptr;
            int *layerUnmapped = nullptr;
            int *spuriousEnters = nullptr;

            SurfaceObs( Seat **seat, std::vector<WlSurface *> *overlays, WlrLayerSurfaceV1 **layerSrv,
                        int *layerUnmapped, int *spuriousEnters )
                : seat{ seat }, overlays{ overlays }, layerSrv{ layerSrv },
                  layerUnmapped{ layerUnmapped }, spuriousEnters{ spuriousEnters } {}

            void OnUnmapped( WlSurface &surf ) override
            {
                if ( *layerSrv && ( *layerSrv )->GetSurface() == &surf )
                    ++( *layerUnmapped );
                if ( ( *seat )->GetPointerFocus() == &surf || !overlays->empty() )
                {
                    if ( !overlays->empty() && overlays->front()->GetCurrent().buffer )
                    {
                        ++( *spuriousEnters );
                        ( *seat )->PointerEnter( overlays->front(), 5, 5 );
                    }
                    else
                    {
                        ( *seat )->PointerClearFocus();
                    }
                }
            }
        } surfObs{ &seatRaw, &overlays, &layerSrv, &layerUnmapped, &spuriousEnters };

        struct LayerObs final : IWlrLayerSurfaceV1Observer
        {
            std::vector<WlSurface *> *overlays = nullptr;
            explicit LayerObs( std::vector<WlSurface *> *overlays ) : overlays{ overlays } {}
            void OnUnmap( WlrLayerSurfaceV1 &layer ) override { std::erase( *overlays, layer.GetSurface() ); }
        } layerObs{ &overlays };

        struct LayerShellObs final : IWlrLayerShellV1Observer
        {
            WlrLayerSurfaceV1 **layerSrv = nullptr;
            LayerObs *layerObs = nullptr;
            SurfaceObs *surfObs = nullptr;

            LayerShellObs( WlrLayerSurfaceV1 **layerSrv, LayerObs *layerObs, SurfaceObs *surfObs )
                : layerSrv{ layerSrv }, layerObs{ layerObs }, surfObs{ surfObs } {}

            void OnNewLayerSurface( WlrLayerSurfaceV1 &layer ) override
            {
                *layerSrv = &layer;
                layer.AddObserver( layerObs );
                layer.GetSurface()->AddObserver( surfObs );
            }
        } layerShellObs{ &layerSrv, &layerObs, &surfObs };

        struct XdgShellObs final : IXdgShellObserver
        {
            XdgSurface **popXdg = nullptr;
            SurfaceObs *surfObs = nullptr;

            XdgShellObs( XdgSurface **popXdg, SurfaceObs *surfObs )
                : popXdg{ popXdg }, surfObs{ surfObs } {}

            void OnNewPopup( XdgPopup &popup ) override
            {
                *popXdg = popup.GetBase();
                popup.GetBase()->GetSurface()->AddObserver( surfObs );
            }
        } xdgShellObs{ &popXdg, &surfObs };

        test.server.Run( [&]
        {
            test.xdgShell->AddObserver( &xdgShellObs );
            test.layerShell->AddObserver( &layerShellObs );
            seat = std::make_unique<Seat>( &test.server.display, "seat0" );
            seatRaw = seat.get();
        } );

        std::optional<WaylandTestClient> c{ test.server };
        wl_compositor *comp = c->Bind<wl_compositor>( &wl_compositor_interface, WlCompositor::Version );
        wl_shm *shm = c->Bind<wl_shm>( &wl_shm_interface, 1 );
        xdg_wm_base *wm = c->Bind<xdg_wm_base>( &xdg_wm_base_interface, XdgWmBase::Version );
        zwlr_layer_shell_v1 *ls = c->Bind<zwlr_layer_shell_v1>( &zwlr_layer_shell_v1_interface, ZwlrLayerShellV1::Version );
        wl_seat *wlSeat = c->Bind<wl_seat>( &wl_seat_interface, WlSeat::Version );
        REQUIRE( wl_seat_get_pointer( wlSeat ) != nullptr );

        ClientLayerEvents layerEvents;
        wl_surface *lSurf = wl_compositor_create_surface( comp );
        zwlr_layer_surface_v1 *lProxy = zwlr_layer_shell_v1_get_layer_surface(
            ls, lSurf, nullptr, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "test" );
        zwlr_layer_surface_v1_set_size( lProxy, 64, 64 );
        zwlr_layer_surface_v1_add_listener( lProxy, &s_LayerSurfaceListener, &layerEvents );
        wl_surface_commit( lSurf );
        REQUIRE( c->Roundtrip() >= 0 );
        test.server.Run( [&] { layerSrv->Configure( 64, 64 ); } );
        REQUIRE( c->Roundtrip() >= 0 );
        zwlr_layer_surface_v1_ack_configure( lProxy, layerEvents.configures.back().serial );
        wl_surface_attach( lSurf, test.pool.CreateBuffer( shm, 64, 64 ), 0, 0 );
        wl_surface_commit( lSurf );
        REQUIRE( c->Roundtrip() >= 0 );

        ClientXdgSurfaceEvents popEvents;
        wl_surface *pSurf = wl_compositor_create_surface( comp );
        xdg_surface *pXdg = xdg_wm_base_get_xdg_surface( wm, pSurf );
        xdg_surface_add_listener( pXdg, &s_XdgSurfaceListener, &popEvents );
        xdg_positioner *pos = xdg_wm_base_create_positioner( wm );
        xdg_positioner_set_size( pos, 32, 32 );
        xdg_positioner_set_anchor_rect( pos, 0, 0, 10, 10 );
        xdg_popup *pProxy = xdg_surface_get_popup( pXdg, nullptr, pos );
        xdg_positioner_destroy( pos );
        zwlr_layer_surface_v1_get_popup( lProxy, pProxy );
        wl_surface_commit( pSurf );
        REQUIRE( c->Roundtrip() >= 0 );
        test.server.Run( [&] { popXdg->SendConfigure(); } );
        REQUIRE( c->Roundtrip() >= 0 );
        xdg_surface_ack_configure( pXdg, popEvents.configures.back() );
        wl_surface_attach( pSurf, test.pool.CreateBuffer( shm, 32, 32 ), 0, 0 );
        wl_surface_commit( pSurf );
        REQUIRE( c->Roundtrip() >= 0 );

        test.server.Run( [&]
        {
            overlays.push_back( layerSrv->GetSurface() );
            seat->PointerEnter( popXdg->GetSurface(), 5, 5 );
        } );
        REQUIRE( c->Roundtrip() >= 0 );

        WlSurface *focusAfter = nullptr;
        if ( disconnect )
        {
            c.reset();
            test.server.Run( [&]
            {
                focusAfter = seat->GetPointerFocus();
                seat->PointerClearFocus();
            } );
        }
        else
        {
            wl_surface_attach( lSurf, nullptr, 0, 0 );
            wl_surface_commit( lSurf );
            REQUIRE( c->Roundtrip() >= 0 );
            test.server.Run( [&] { focusAfter = seat->GetPointerFocus(); } );
            c.reset();
        }

        test.server.Run( [&]
        {
            test.xdgShell->RemoveObserver( &xdgShellObs );
            test.layerShell->RemoveObserver( &layerShellObs );
            seat.reset();
        } );

        REQUIRE( spuriousEnters == 0 );
        REQUIRE( focusAfter == nullptr );
        if ( !disconnect )
            REQUIRE( layerUnmapped == 1 );
    };

    SECTION( "null buffer unmap" ) { runTeardown( false ); }
    SECTION( "client disconnect" ) { runTeardown( true ); }
}

TEST_CASE( "zwlr_layer_surface_v1 destroy drops current buffer for role recreation", "[wayland_layer_shell]" )
{
    LayerTestFixture test;
    wl_buffer *buf = test.CreateShmBuffer( 32, 32 );
    wl_surface *surf = wl_compositor_create_surface( test.compositor );
    Rc<WlSurface> surfObj = test.client.ServerObject<WlSurface>( surf );

    auto mapLayer = [&]( ClientLayerEvents &ev )
    {
        zwlr_layer_surface_v1 *layer = zwlr_layer_shell_v1_get_layer_surface(
            test.zwlrLayerShell, surf, nullptr, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "recreate" );
        zwlr_layer_surface_v1_add_listener( layer, &s_LayerSurfaceListener, &ev );
        zwlr_layer_surface_v1_set_size( layer, 32, 32 );
        Rc<WlrLayerSurfaceV1> layerObj = test.client.ServerObject<WlrLayerSurfaceV1>( layer );
        wl_surface_commit( surf );
        test.server.Run( [&] { layerObj->Configure( 32, 32 ); } );
        REQUIRE( test.client.Roundtrip() >= 0 );
        REQUIRE( !ev.configures.empty() );
        zwlr_layer_surface_v1_ack_configure( layer, ev.configures.back().serial );
        wl_surface_attach( surf, buf, 0, 0 );
        wl_surface_commit( surf );
        REQUIRE( test.client.Roundtrip() >= 0 );
        return layer;
    };

    ClientLayerEvents ev1;
    zwlr_layer_surface_v1 *layer1 = mapLayer( ev1 );
    zwlr_layer_surface_v1_destroy( layer1 );
    REQUIRE( test.client.Roundtrip() >= 0 );

    bool hasBuffer = true;
    test.server.Run( [&] { hasBuffer = surfObj->HasBuffer(); } );
    REQUIRE( !hasBuffer );

    ClientLayerEvents ev2;
    zwlr_layer_surface_v1 *layer2 = mapLayer( ev2 );
    REQUIRE( test.client.Roundtrip() >= 0 );

    zwlr_layer_surface_v1_destroy( layer2 );
    wl_surface_destroy( surf );
    wl_buffer_destroy( buf );
}
