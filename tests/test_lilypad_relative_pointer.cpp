#include <catch2/catch_test_macros.hpp>

#include "lilypad_test_display.hpp"

#include <Lilypad/Wayland/Core/wl_compositor.h>
#include <Lilypad/Wayland/Core/wl_seat.h>
#include <Lilypad/Wayland/WP/zwp_relative_pointer_v1.h>

#include <relative-pointer-unstable-v1-client-protocol.h>

using namespace lilypad;

namespace
{
    struct RelMotion
    {
        uint64_t timeUsec = 0;
        double dx = 0.0, dy = 0.0, dxUnaccel = 0.0, dyUnaccel = 0.0;
    };

    const zwp_relative_pointer_v1_listener s_RelListener =
    {
        .relative_motion = []( void *d, zwp_relative_pointer_v1 *, uint32_t hi, uint32_t lo,
                               wl_fixed_t dx, wl_fixed_t dy, wl_fixed_t udx, wl_fixed_t udy )
        {
            static_cast<std::vector<RelMotion> *>( d )->push_back( {
                ( uint64_t( hi ) << 32 ) | lo,
                wl_fixed_to_double( dx ), wl_fixed_to_double( dy ),
                wl_fixed_to_double( udx ), wl_fixed_to_double( udy ),
            } );
        },
    };

    struct RelFixture
    {
        WaylandTestDisplay server;
        Rc<WaylandGlobal> compGlobal;
        std::unique_ptr<Seat> seat;
        std::unique_ptr<RelativePointerManagerV1> manager;

        RelFixture()
        {
            server.Run( [this]
            {
                compGlobal = WaylandGlobal::Create<WlCompositor>( server.display.GetWlDisplay() );
                seat = std::make_unique<Seat>( &server.display, "seat0" );
                manager = std::make_unique<RelativePointerManagerV1>( &server.display );
            } );
        }

        ~RelFixture()
        {
            server.Run( [this] { manager.reset(); seat.reset(); compGlobal = nullptr; } );
        }
    };

    struct RelClient
    {
        WaylandTestClient client;
        wl_compositor *comp = nullptr;
        wl_seat *seat = nullptr;
        wl_pointer *ptr = nullptr;
        zwp_relative_pointer_manager_v1 *mgr = nullptr;
        wl_surface *surf = nullptr;
        Rc<WlSurface> srvSurf;

        explicit RelClient( RelFixture &test ) : client{ test.server }
        {
            comp = client.Bind<wl_compositor>( &wl_compositor_interface, WlCompositor::Version );
            seat = client.Bind<wl_seat>( &wl_seat_interface, WlSeat::Version );
            ptr = wl_seat_get_pointer( seat );
            mgr = client.Bind<zwp_relative_pointer_manager_v1>( &zwp_relative_pointer_manager_v1_interface, 1 );
            surf = wl_compositor_create_surface( comp );
            srvSurf = client.ServerObject<WlSurface>( surf );
        }
    };
}

TEST_CASE( "zwp_relative_pointer_v1 sends 64-bit motion only to focused client", "[wayland_relative_pointer]" )
{
    RelFixture test;
    RelClient a{ test };
    RelClient b{ test };

    zwp_relative_pointer_v1 *aRel = zwp_relative_pointer_manager_v1_get_relative_pointer( a.mgr, a.ptr );
    zwp_relative_pointer_v1 *bRel = zwp_relative_pointer_manager_v1_get_relative_pointer( b.mgr, b.ptr );
    std::vector<RelMotion> aEv, bEv;
    zwp_relative_pointer_v1_add_listener( aRel, &s_RelListener, &aEv );
    zwp_relative_pointer_v1_add_listener( bRel, &s_RelListener, &bEv );
    REQUIRE( a.client.Roundtrip() >= 0 );
    REQUIRE( b.client.Roundtrip() >= 0 );

    constexpr uint64_t k_time = 0x123456789abcdef0ull;
    test.server.Run( [&]
    {
        test.manager->SendRelativeMotion( test.seat.get(), 100, 1.0, 2.0, 3.0, 4.0 );
        test.seat->PointerEnter( a.srvSurf.get(), 10, 10 );
        test.manager->SendRelativeMotion( test.seat.get(), k_time, 12.5, -3.25, 15.0, -4.5 );
    } );
    REQUIRE( a.client.Roundtrip() >= 0 );
    REQUIRE( b.client.Roundtrip() >= 0 );
    REQUIRE( aEv.size() == 1 );
    REQUIRE( bEv.empty() );
    REQUIRE( aEv[0].timeUsec == k_time );
    REQUIRE( aEv[0].dx == 12.5 );
    REQUIRE( aEv[0].dy == -3.25 );
    REQUIRE( aEv[0].dxUnaccel == 15.0 );
    REQUIRE( aEv[0].dyUnaccel == -4.5 );

    // Releasing wl_pointer marks relative pointer inert without crashing on subsequent sends.
    wl_pointer_release( a.ptr );
    REQUIRE( a.client.Roundtrip() >= 0 );
    test.server.Run( [&] { test.manager->SendRelativeMotion( test.seat.get(), 200, 1, 1, 1, 1 ); } );
    REQUIRE( a.client.Roundtrip() >= 0 );
    REQUIRE( aEv.size() == 1 );

    zwp_relative_pointer_v1_destroy( aRel );
    zwp_relative_pointer_v1_destroy( bRel );
}
