#include <catch2/catch_test_macros.hpp>

#include "lilypad_test_display.hpp"

#include <Lilypad/Wayland/Core/wl_compositor.h>
#include <Lilypad/Wayland/Core/wl_seat.h>
#include <Lilypad/Wayland/Core/wl_shm.h>
#include <Lilypad/Wayland/Core/wl_subcompositor.h>
#include <Lilypad/Wayland/WP/zwp_pointer_constraints_v1.h>

#include <pointer-constraints-unstable-v1-client-protocol.h>

using namespace lilypad;

namespace
{
    struct ConstraintEvents
    {
        int locked = 0, unlocked = 0, confined = 0, unconfined = 0;
    };

    const zwp_locked_pointer_v1_listener s_LockedListener =
    {
        .locked = []( void *d, zwp_locked_pointer_v1 * ) { ++static_cast<ConstraintEvents *>( d )->locked; },
        .unlocked = []( void *d, zwp_locked_pointer_v1 * ) { ++static_cast<ConstraintEvents *>( d )->unlocked; },
    };

    const zwp_confined_pointer_v1_listener s_ConfinedListener =
    {
        .confined = []( void *d, zwp_confined_pointer_v1 * ) { ++static_cast<ConstraintEvents *>( d )->confined; },
        .unconfined = []( void *d, zwp_confined_pointer_v1 * ) { ++static_cast<ConstraintEvents *>( d )->unconfined; },
    };

    struct ConstraintsObserver final : IPointerConstraintsV1Observer, IPointerConstraintV1Observer
    {
        void OnNewConstraint( PointerConstraintV1 &c ) override
        {
            constraints.push_back( &c );
            c.AddObserver( this );
        }
        void OnSetRegion( PointerConstraintV1 & ) override { ++setRegionCount; }
        void OnDestroy( PointerConstraintV1 &c ) override
        {
            ++destroyCount;
            if ( deactivateInDestroy )
                c.SendDeactivated();
        }

        std::vector<PointerConstraintV1 *> constraints;
        int setRegionCount = 0;
        int destroyCount = 0;
        bool deactivateInDestroy = false;
    };

    struct ConstraintsFixture
    {
        WaylandTestDisplay server;
        Rc<WaylandGlobal> compGlobal, shmGlobal;
        std::unique_ptr<Seat> seat;
        std::unique_ptr<PointerConstraintsV1> manager;
        ConstraintsObserver observer;

        WaylandTestClient client{ server };
        wl_compositor *compositor = nullptr;
        wl_shm *shm = nullptr;
        wl_seat *wlSeat = nullptr;
        wl_pointer *pointer = nullptr;
        zwp_pointer_constraints_v1 *constraints = nullptr;
        TestShmPool pool{ 256 * 256 * 4, "lilypad-test-constraints" };

        ConstraintsFixture()
        {
            server.Run( [this]
            {
                server.display.LinkShmFormatProvider( new TestShmFormatProvider( { DRM_FORMAT_ARGB8888 } ) );
                compGlobal = WaylandGlobal::Create<WlCompositor>( server.display.GetWlDisplay() );
                shmGlobal = WaylandGlobal::Create<WlShm>( server.display.GetWlDisplay() );
                seat = std::make_unique<Seat>( &server.display, "seat0" );
                manager = std::make_unique<PointerConstraintsV1>( &server.display );
                manager->AddObserver( &observer );
            } );
            compositor = client.Bind<wl_compositor>( &wl_compositor_interface, WlCompositor::Version );
            shm = client.Bind<wl_shm>( &wl_shm_interface, 1 );
            wlSeat = client.Bind<wl_seat>( &wl_seat_interface, WlSeat::Version );
            pointer = wl_seat_get_pointer( wlSeat );
            constraints = client.Bind<zwp_pointer_constraints_v1>( &zwp_pointer_constraints_v1_interface, 1 );
        }

        ~ConstraintsFixture()
        {
            server.Run( [this]
            {
                manager.reset();
                seat.reset();
                compGlobal = nullptr;
                shmGlobal = nullptr;
                server.display.LinkShmFormatProvider( nullptr );
            } );
        }
    };
}

TEST_CASE( "zwp_pointer_constraints_v1 lock, region intersection, and cursor hint", "[wayland_pointer_constraints]" )
{
    ConstraintsFixture test;
    wl_surface *surf = wl_compositor_create_surface( test.compositor );
    wl_buffer *buf = test.pool.CreateBuffer( test.shm, 100, 80 );
    wl_region *inputReg = wl_compositor_create_region( test.compositor );
    wl_region_add( inputReg, 0, 0, 90, 70 );
    wl_surface_set_input_region( surf, inputReg );
    wl_surface_attach( surf, buf, 0, 0 );
    wl_surface_commit( surf );
    wl_region_destroy( inputReg );

    wl_region *cRegion = wl_compositor_create_region( test.compositor );
    wl_region_add( cRegion, 10, 20, 100, 100 );
    zwp_locked_pointer_v1 *locked = zwp_pointer_constraints_v1_lock_pointer(
        test.constraints, surf, test.pointer, cRegion, ZWP_POINTER_CONSTRAINTS_V1_LIFETIME_PERSISTENT );
    wl_region_destroy( cRegion );

    ConstraintEvents ev;
    zwp_locked_pointer_v1_add_listener( locked, &s_LockedListener, &ev );
    REQUIRE( test.client.Roundtrip() >= 0 );

    Rc<ZwpLockedPointerV1> lockObj = test.client.ServerObject<ZwpLockedPointerV1>( locked );
    bool inside = false, clipped = true;
    test.server.Run( [&]
    {
        inside = lockObj->GetEffectiveRegion().ContainsPoint( 50, 50 );
        clipped = lockObj->GetEffectiveRegion().ContainsPoint( 95, 50 );
        lockObj->SendActivated();
        lockObj->SendActivated();
    } );
    REQUIRE( inside );
    REQUIRE( !clipped );
    REQUIRE( test.client.Roundtrip() >= 0 );
    REQUIRE( ev.locked == 1 );

    // Empty region yields empty effective region, null restores input region, hint waits for commit.
    wl_region *emptyReg = wl_compositor_create_region( test.compositor );
    zwp_locked_pointer_v1_set_region( locked, emptyReg );
    wl_region_destroy( emptyReg );
    wl_surface_commit( surf );
    REQUIRE( test.client.Roundtrip() >= 0 );
    bool isEmpty = false;
    test.server.Run( [&] { isEmpty = lockObj->GetEffectiveRegion().IsEmpty(); } );
    REQUIRE( isEmpty );

    zwp_locked_pointer_v1_set_region( locked, nullptr );
    zwp_locked_pointer_v1_set_cursor_position_hint( locked, wl_fixed_from_double( 12.5 ), wl_fixed_from_double( 24.25 ) );
    wl_surface_commit( surf );
    REQUIRE( test.client.Roundtrip() >= 0 );
    PointerConstraintState state;
    test.server.Run( [&]
    {
        state = lockObj->GetCurrent();
        inside = lockObj->GetEffectiveRegion().ContainsPoint( 50, 50 );
        lockObj->SendDeactivated();
        lockObj = nullptr;
    } );
    REQUIRE( inside );
    REQUIRE( state.cursorHint.enabled );
    REQUIRE( state.cursorHint.x == 12.5 );
    REQUIRE( state.cursorHint.y == 24.25 );
    REQUIRE( test.client.Roundtrip() >= 0 );
    REQUIRE( ev.unlocked == 1 );

    zwp_locked_pointer_v1_destroy( locked );
    wl_surface_destroy( surf );
    wl_buffer_destroy( buf );
}

TEST_CASE( "zwp_pointer_constraints_v1 enforces oneshot re-entrancy and already_constrained", "[wayland_pointer_constraints]" )
{
    SECTION( "oneshot becomes inert without re-entrant double destroy" )
    {
        ConstraintsFixture test;
        wl_surface *surf = wl_compositor_create_surface( test.compositor );
        zwp_confined_pointer_v1 *confined = zwp_pointer_constraints_v1_confine_pointer(
            test.constraints, surf, test.pointer, nullptr, ZWP_POINTER_CONSTRAINTS_V1_LIFETIME_ONESHOT );
        ConstraintEvents ev;
        zwp_confined_pointer_v1_add_listener( confined, &s_ConfinedListener, &ev );
        REQUIRE( test.client.Roundtrip() >= 0 );

        Rc<ZwpConfinedPointerV1> confObj = test.client.ServerObject<ZwpConfinedPointerV1>( confined );
        bool isInert = false;
        test.server.Run( [&]
        {
            test.observer.deactivateInDestroy = true;
            confObj->SendActivated();
            confObj->SendDeactivated();
            isInert = confObj->IsInert();
            confObj = nullptr;
        } );
        REQUIRE( isInert );
        REQUIRE( test.client.Roundtrip() >= 0 );
        REQUIRE( ev.confined == 1 );
        REQUIRE( ev.unconfined == 1 );
        REQUIRE( test.observer.destroyCount == 1 );

        zwp_confined_pointer_v1_destroy( confined );
        wl_surface_destroy( surf );
    }

    SECTION( "duplicate constraint on same surface and seat fails" )
    {
        ConstraintsFixture test;
        wl_surface *surf = wl_compositor_create_surface( test.compositor );
        zwp_pointer_constraints_v1_lock_pointer(
            test.constraints, surf, test.pointer, nullptr, ZWP_POINTER_CONSTRAINTS_V1_LIFETIME_PERSISTENT );
        zwp_pointer_constraints_v1_confine_pointer(
            test.constraints, surf, test.pointer, nullptr, ZWP_POINTER_CONSTRAINTS_V1_LIFETIME_PERSISTENT );
        REQUIRE( test.client.ProtocolError() == ZWP_POINTER_CONSTRAINTS_V1_ERROR_ALREADY_CONSTRAINED );
    }
}

TEST_CASE( "zwp_pointer_constraints_v1 snapshots pending state on synchronized subsurfaces", "[wayland_pointer_constraints]" )
{
    ConstraintsFixture test;
    Rc<WaylandGlobal> subcompGlobal;
    test.server.Run( [&] { subcompGlobal = WaylandGlobal::Create<WlSubcompositor>( test.server.display.GetWlDisplay() ); } );

    wl_subcompositor *subcomp = test.client.Bind<wl_subcompositor>( &wl_subcompositor_interface, 1 );
    wl_surface *parent = wl_compositor_create_surface( test.compositor );
    wl_surface *child = wl_compositor_create_surface( test.compositor );
    wl_subsurface *sub = wl_subcompositor_get_subsurface( subcomp, child, parent );
    wl_subsurface_set_sync( sub );

    zwp_locked_pointer_v1 *locked = zwp_pointer_constraints_v1_lock_pointer(
        test.constraints, child, test.pointer, nullptr, ZWP_POINTER_CONSTRAINTS_V1_LIFETIME_PERSISTENT );
    wl_buffer *buf = test.pool.CreateBuffer( test.shm, 64, 64 );
    wl_surface_attach( child, buf, 0, 0 );

    zwp_locked_pointer_v1_set_cursor_position_hint( locked, wl_fixed_from_double( 10.0 ), wl_fixed_from_double( 10.0 ) );
    wl_region *r1 = wl_compositor_create_region( test.compositor );
    wl_region_add( r1, 0, 0, 20, 20 );
    zwp_locked_pointer_v1_set_region( locked, r1 );
    wl_region_destroy( r1 );
    wl_surface_commit( child );

    // Uncommitted pending changes must not overwrite the cached snapshot.
    zwp_locked_pointer_v1_set_cursor_position_hint( locked, wl_fixed_from_double( 20.0 ), wl_fixed_from_double( 20.0 ) );
    wl_region *r2 = wl_compositor_create_region( test.compositor );
    wl_region_add( r2, 0, 0, 40, 40 );
    zwp_locked_pointer_v1_set_region( locked, r2 );
    wl_region_destroy( r2 );
    wl_surface_commit( parent );
    REQUIRE( test.client.Roundtrip() >= 0 );

    PointerConstraintState state;
    test.server.Run( [&] { state = test.observer.constraints.back()->GetCurrent(); } );
    REQUIRE( state.cursorHint.x == 10.0 );
    REQUIRE( state.cursorHint.y == 10.0 );
    REQUIRE( state.hasRegion );
    REQUIRE( state.region.ContainsPoint( 15, 15 ) );
    REQUIRE( !state.region.ContainsPoint( 30, 30 ) );

    zwp_locked_pointer_v1_destroy( locked );
    wl_subsurface_destroy( sub );
    wl_surface_destroy( child );
    wl_surface_destroy( parent );
    wl_buffer_destroy( buf );
    wl_subcompositor_destroy( subcomp );
    REQUIRE( test.client.Roundtrip() >= 0 );
    test.server.Run( [&] { subcompGlobal = nullptr; } );
}
