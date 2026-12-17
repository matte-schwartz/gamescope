#include <catch2/catch_test_macros.hpp>

#include "lilypad_test_display.hpp"

#include <Lilypad/Wayland/Core/wl_compositor.h>
#include <Lilypad/Wayland/Core/wl_shm.h>

using namespace lilypad;

namespace
{
    struct SurfaceTest
    {
        WaylandTestDisplay server;
        Rc<WaylandGlobal> compositorGlobal;
        Rc<WaylandGlobal> shmGlobal;
        WaylandTestClient client{ server };
        wl_compositor *compositor = nullptr;
        wl_shm *shm = nullptr;

        SurfaceTest( uint32_t version = WlCompositor::Version, bool withShm = false )
        {
            server.Run( [this, withShm]
            {
                if ( withShm )
                {
                    server.display.LinkShmFormatProvider( new TestShmFormatProvider( { DRM_FORMAT_ARGB8888 } ) );
                    shmGlobal = WaylandGlobal::Create<WlShm>( server.display.GetWlDisplay() );
                }
                compositorGlobal = WaylandGlobal::Create<WlCompositor>( server.display.GetWlDisplay() );
            } );
            compositor = client.Bind<wl_compositor>( &wl_compositor_interface, version );
            if ( withShm )
                shm = client.Bind<wl_shm>( &wl_shm_interface, 1 );
        }

        ~SurfaceTest()
        {
            server.Run( [this]
            {
                compositorGlobal = nullptr;
                shmGlobal = nullptr;
                server.display.LinkShmFormatProvider( nullptr );
            } );
        }
    };

    struct TestRole final : IWaylandSurfaceRole
    {
        TestRole( WaylandRoleHaver *haver, const char *name )
            : IWaylandSurfaceRole{ haver, name }
        {
        }

        bool OnClientCommit() override
        {
            ++clientCommits;
            return interceptCommit;
        }

        void OnCommit() override { ++commits; }

        void OnSurfaceDestroyed() override
        {
            ++destroys;
            DetachRole();
        }

        bool interceptCommit = false;
        int clientCommits = 0;
        int commits = 0;
        int destroys = 0;
    };

    struct TestSurfaceObserver final : IWlSurfaceObserver
    {
        bool removeOnCommit = false;
        int commits = 0;
        int destroys = 0;

        void OnCommit( WlSurface &surface ) override
        {
            ++commits;
            if ( removeOnCommit )
                surface.RemoveObserver( this );
        }

        void OnSurfaceDestroyed( WlSurface & ) override { ++destroys; }
    };
}

TEST_CASE( "wl_surface double-buffered state and frame callbacks", "[wayland_surface]" )
{
    SurfaceTest test{ WlCompositor::Version, true };
    TestShmPool pool;
    wl_surface *surface = wl_compositor_create_surface( test.compositor );
    wl_buffer *buf = pool.CreateBuffer( test.shm, 40, 60 );
    wl_region *region = wl_compositor_create_region( test.compositor );
    wl_region_add( region, 10, 10, 20, 20 );
    wl_region_subtract( region, 15, 15, 5, 5 );
    wl_surface_set_input_region( surface, region );
    wl_surface_set_opaque_region( surface, region );
    wl_region_destroy( region );

    Rc<WlSurface> object = test.client.ServerObject<WlSurface>( surface );
    bool beforeInput = false;
    test.server.Run( [&] { beforeInput = object->GetCurrent().inputRegion.ContainsPoint( 0, 0 ); } );
    REQUIRE( beforeInput );

    static const wl_callback_listener s_CbListener =
    {
        .done = []( void *data, wl_callback *cb, uint32_t time )
        {
            *static_cast<uint32_t *>( data ) = time;
            wl_callback_destroy( cb );
        },
    };
    uint32_t frameTime = 0;
    wl_callback_add_listener( wl_surface_frame( surface ), &s_CbListener, &frameTime );

    wl_surface_attach( surface, buf, 0, 0 );
    wl_surface_damage( surface, 0, 0, 10, 10 );
    wl_surface_damage_buffer( surface, 20, 20, 10, 10 );
    wl_surface_offset( surface, 3, 4 );
    wl_surface_set_buffer_scale( surface, 2 );
    wl_surface_set_buffer_transform( surface, WL_OUTPUT_TRANSFORM_90 );
    wl_surface_commit( surface );
    REQUIRE( test.client.Roundtrip() >= 0 );

    u64 attachment = 0, nextAttachment = 0;
    bool inside = false, hole = true, opaque = false, dmg = false, bufDmg = false;
    bool effTransformed = false, effBufDmg = false, effUntransformed = true;
    int32_t dx = 0, dy = 0, scale = 0, transform = 0;
    test.server.Run( [&]
    {
        const WlSurfaceState &s = object->GetCurrent();
        inside = s.inputRegion.ContainsPoint( 12, 12 );
        hole = s.inputRegion.ContainsPoint( 17, 17 );
        opaque = s.opaqueRegion.ContainsPoint( 12, 12 );
        dmg = s.surfaceDamage.ContainsPoint( 5, 5 );
        bufDmg = s.bufferDamage.ContainsPoint( 25, 25 );
        Region eff = object->GetEffectiveBufferDamage();
        effTransformed = eff.ContainsPoint( 10, 50 );
        effBufDmg = eff.ContainsPoint( 25, 25 );
        effUntransformed = eff.ContainsPoint( 5, 5 );
        dx = s.dx;
        dy = s.dy;
        scale = s.scale;
        transform = s.transform;
        attachment = object->GetBufferSerial();
        object->SendFrameDone( 222 );
    } );
    REQUIRE( test.client.Roundtrip() >= 0 );
    REQUIRE( inside );
    REQUIRE( !hole );
    REQUIRE( opaque );
    REQUIRE( dmg );
    REQUIRE( bufDmg );
    REQUIRE( effTransformed );
    REQUIRE( effBufDmg );
    REQUIRE( !effUntransformed );
    REQUIRE( dx == 3 );
    REQUIRE( dy == 4 );
    REQUIRE( scale == 2 );
    REQUIRE( transform == WL_OUTPUT_TRANSFORM_90 );
    REQUIRE( frameTime == 222 );

    // Damage and offset clear on the next commit while scale and transform persist.
    wl_surface_set_input_region( surface, nullptr );
    wl_surface_commit( surface );
    REQUIRE( test.client.Roundtrip() >= 0 );
    test.server.Run( [&]
    {
        const WlSurfaceState &s = object->GetCurrent();
        inside = s.inputRegion.ContainsPoint( 0, 0 );
        dmg = s.surfaceDamage.ContainsPoint( 5, 5 );
        bufDmg = s.bufferDamage.ContainsPoint( 25, 25 );
        dx = s.dx;
        dy = s.dy;
        nextAttachment = object->GetBufferSerial();
    } );
    REQUIRE( inside );
    REQUIRE( !dmg );
    REQUIRE( !bufDmg );
    REQUIRE( dx == 0 );
    REQUIRE( dy == 0 );
    REQUIRE( nextAttachment == attachment );

    wl_surface_attach( surface, buf, 0, 0 );
    wl_surface_commit( surface );
    REQUIRE( test.client.Roundtrip() >= 0 );
    test.server.Run( [&]
    {
        nextAttachment = object->GetBufferSerial();
        object = nullptr;
    } );
    REQUIRE( nextAttachment != attachment );

    wl_buffer_destroy( buf );
    wl_surface_destroy( surface );
}

TEST_CASE( "wl_surface rejects role changes and survives observer self-removal", "[wayland_surface]" )
{
    SurfaceTest test;
    wl_surface *surface = wl_compositor_create_surface( test.compositor );
    Rc<WlSurface> object = test.client.ServerObject<WlSurface>( surface );

    std::unique_ptr<TestRole> role;
    TestSurfaceObserver selfRemoving;
    selfRemoving.removeOnCommit = true;
    TestSurfaceObserver steady;

    bool canSet = false, conflict = true;
    test.server.Run( [&]
    {
        canSet = object->CanSetRole( "xdg_toplevel" );
        role = std::make_unique<TestRole>( object.get(), "xdg_toplevel" );
        conflict = object->CanSetRole( "xdg_toplevel" ) || object->CanSetRole( "wl_subsurface" );
        object->AddObserver( &selfRemoving );
        object->AddObserver( &steady );
    } );
    REQUIRE( canSet );
    REQUIRE( !conflict );

    wl_surface_commit( surface );
    wl_surface_commit( surface );
    REQUIRE( test.client.Roundtrip() >= 0 );
    REQUIRE( role->clientCommits == 2 );
    REQUIRE( role->commits == 2 );
    REQUIRE( selfRemoving.commits == 1 );
    REQUIRE( steady.commits == 2 );

    role->interceptCommit = true;
    wl_surface_set_buffer_scale( surface, 3 );
    wl_surface_commit( surface );
    REQUIRE( test.client.Roundtrip() >= 0 );
    REQUIRE( role->commits == 2 );

    int32_t scale = 0;
    test.server.Run( [&]
    {
        object->ApplyState( object->TakePending() );
        scale = object->GetCurrent().scale;
    } );
    REQUIRE( scale == 3 );

    wl_surface_destroy( surface );
    REQUIRE( test.client.ProtocolError() == WL_SURFACE_ERROR_DEFUNCT_ROLE_OBJECT );

    int roleDestroys = 0;
    test.server.Run( [&]
    {
        roleDestroys = role->destroys;
        role.reset();
        object = nullptr;
    } );
    REQUIRE( roleDestroys == 1 );
    REQUIRE( steady.destroys == 1 );
}

TEST_CASE( "wl_surface validates buffer scale divisibility only for non-cursor roles", "[wayland_surface]" )
{
    SurfaceTest test{ WlCompositor::Version, true };
    TestShmPool pool{ 5 * 4 * 4, "lilypad-test-surface-scale" };
    wl_buffer *buffer = pool.CreateBuffer( test.shm, 5, 4 );

    SECTION( "role-less and cursor surfaces allow non-divisible buffer sizes" )
    {
        wl_surface *roleless = wl_compositor_create_surface( test.compositor );
        wl_surface_attach( roleless, buffer, 0, 0 );
        wl_surface_set_buffer_scale( roleless, 2 );
        wl_surface_commit( roleless );
        REQUIRE( test.client.Roundtrip() >= 0 );

        wl_surface *cursor = wl_compositor_create_surface( test.compositor );
        Rc<WlSurface> cursorObj = test.client.ServerObject<WlSurface>( cursor );
        bool setRoleOk = false;
        test.server.Run( [&] { setRoleOk = cursorObj->SetStatelessRole( "wl_pointer-cursor" ); } );
        REQUIRE( setRoleOk );
        wl_surface_attach( cursor, buffer, 0, 0 );
        wl_surface_set_buffer_scale( cursor, 2 );
        wl_surface_commit( cursor );
        REQUIRE( test.client.Roundtrip() >= 0 );

        test.server.Run( [&] { cursorObj = nullptr; } );
        wl_surface_destroy( cursor );
        wl_surface_destroy( roleless );
    }

    SECTION( "non-cursor role rejects non-divisible buffer size" )
    {
        wl_surface *surface = wl_compositor_create_surface( test.compositor );
        Rc<WlSurface> surfaceObj = test.client.ServerObject<WlSurface>( surface );
        std::unique_ptr<TestRole> role;
        test.server.Run( [&] { role = std::make_unique<TestRole>( surfaceObj.get(), "test_role" ); } );

        wl_surface_attach( surface, buffer, 0, 0 );
        wl_surface_set_buffer_scale( surface, 2 );
        wl_surface_commit( surface );
        REQUIRE( test.client.ProtocolError() == WL_SURFACE_ERROR_INVALID_SIZE );

        test.server.Run( [&]
        {
            role.reset();
            surfaceObj = nullptr;
        } );
    }

    wl_buffer_destroy( buffer );
}
