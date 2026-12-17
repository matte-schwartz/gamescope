#include <catch2/catch_test_macros.hpp>

#include "lilypad_test_display.hpp"
#include "WaylandServer/SurfaceTree.h"

#include <Lilypad/Wayland/Core/wl_compositor.h>
#include <Lilypad/Wayland/Core/wl_shm.h>
#include <Lilypad/Wayland/Core/wl_subcompositor.h>

using namespace lilypad;

namespace
{
    constexpr int32_t k_nPoolSize = 4096;

    struct SubsurfaceTest
    {
        WaylandTestDisplay server;
        lilypad::Rc<WaylandGlobal> compositorGlobal;
        lilypad::Rc<WaylandGlobal> subcompositorGlobal;
        lilypad::Rc<WaylandGlobal> shmGlobal;
        WaylandTestClient client{ server };
        wl_compositor *compositor = nullptr;
        wl_subcompositor *subcompositor = nullptr;
        wl_shm *shm = nullptr;
        TestShmPool pool{ k_nPoolSize, "lilypad-test-subsurface" };

        SubsurfaceTest()
        {
            server.Run( [this]
            {
                server.display.LinkShmFormatProvider( new TestShmFormatProvider );
                compositorGlobal = WaylandGlobal::Create<WlCompositor>( server.display.GetWlDisplay() );
                subcompositorGlobal = WaylandGlobal::Create<WlSubcompositor>( server.display.GetWlDisplay() );
                shmGlobal = WaylandGlobal::Create<WlShm>( server.display.GetWlDisplay() );
            } );
            compositor = client.Bind<wl_compositor>( &wl_compositor_interface, WlCompositor::Version );
            subcompositor = client.Bind<wl_subcompositor>( &wl_subcompositor_interface, WlSubcompositor::Version );
            shm = client.Bind<wl_shm>( &wl_shm_interface, 1 );
        }

        ~SubsurfaceTest()
        {
            server.Run( [this]
            {
                compositorGlobal = nullptr;
                subcompositorGlobal = nullptr;
                shmGlobal = nullptr;
                server.display.LinkShmFormatProvider( nullptr );
            } );
        }

        wl_buffer *CreateShmBuffer( int32_t width = 4, int32_t height = 4, int32_t offset = 0 )
        {
            return pool.CreateBuffer( shm, width, height, offset );
        }
    };

    const wl_buffer_listener s_ReleaseCounter =
    {
        .release = []( void *pData, wl_buffer * ) { ++*static_cast<int *>( pData ); },
    };

    struct CommitToken
    {
        int id = 0;
        std::vector<int> *released = nullptr;
        ~CommitToken()
        {
            if ( released )
                released->push_back( id );
        }
    };

    struct TestCommitState final : public WlSurfaceCommitState
    {
        std::shared_ptr<CommitToken> token;
        std::vector<int> *applied = nullptr;

        TestCommitState( std::shared_ptr<CommitToken> t, std::vector<int> *a )
            : token{ std::move( t ) }
            , applied{ a }
        {
        }

        const void *GetKey() const override
        {
            static constexpr char k_Key = 0;
            return &k_Key;
        }

        void MergeFrom( WlSurfaceCommitState *newerBase, bool newBuffer ) override
        {
            auto *newer = static_cast<TestCommitState *>( newerBase );
            if ( newBuffer )
                token = newer ? std::move( newer->token ) : nullptr;
            else if ( newer && newer->token )
                token = std::move( newer->token );
        }

        void Apply( WlSurface & ) override
        {
            if ( token && applied )
                applied->push_back( token->id );
        }
    };

    struct TestCommitStateObserver final : public IWlSurfaceObserver
    {
        std::shared_ptr<CommitToken> pending;
        std::vector<int> *applied = nullptr;
        bool sawSubsurfaceRoleOnCommit = false;

        void OnTakePending( WlSurface &, WlSurfacePendingState &commit ) override
        {
            if ( pending || commit.newBuffer )
                commit.commitStates.push_back( std::make_unique<TestCommitState>( std::move( pending ), applied ) );
        }

        void OnCommit( WlSurface &surface ) override
        {
            sawSubsurfaceRoleOnCommit = WlSubsurface::TryFromSurface( &surface ) != nullptr;
        }
    };
}

TEST_CASE( "wl_subsurface caches synchronized commits until parent commits", "[wayland_subsurface]" )
{
    SubsurfaceTest test;

    wl_buffer *first = test.CreateShmBuffer( 6, 6, 0 );
    wl_buffer *second = test.CreateShmBuffer( 6, 6, 144 );

    int nFirstReleases = 0, nSecondReleases = 0;
    wl_buffer_add_listener( first, &s_ReleaseCounter, &nFirstReleases );
    wl_buffer_add_listener( second, &s_ReleaseCounter, &nSecondReleases );

    wl_surface *parent = wl_compositor_create_surface( test.compositor );
    wl_surface *child = wl_compositor_create_surface( test.compositor );
    wl_subsurface *sub = wl_subcompositor_get_subsurface( test.subcompositor, child, parent );

    lilypad::Rc<WlSurface> parentObj = test.client.ServerObject<WlSurface>( parent );
    lilypad::Rc<WlSurface> childObj = test.client.ServerObject<WlSurface>( child );
    lilypad::Rc<WlSubsurface> subObj = test.client.ServerObject<WlSubsurface>( sub );

    // Subsurfaces start synchronized, so child commits wait for the parent.
    wl_surface_attach( child, first, 0, 0 );
    wl_surface_set_buffer_scale( child, 2 );
    wl_surface_commit( child );
    wl_surface_attach( child, second, 0, 0 );
    wl_surface_set_buffer_scale( child, 3 );
    wl_surface_commit( child );
    REQUIRE( test.client.Roundtrip() >= 0 );

    bool bHasChildBuffer = true;
    size_t nAboveCount = 99;
    int32_t scale = 0;
    test.server.Run( [&]
    {
        bHasChildBuffer = childObj->GetCurrent().buffer != nullptr;
        scale = childObj->GetCurrent().scale;
        nAboveCount = parentObj->GetCurrentSubsurfacesAbove().size();
    } );
    REQUIRE( !bHasChildBuffer );
    REQUIRE( scale == 1 );
    REQUIRE( nAboveCount == 0 );
    // Merging into a single cached commit releases the superseded buffer immediately.
    REQUIRE( nFirstReleases == 1 );
    REQUIRE( nSecondReleases == 0 );

    wl_surface_commit( parent );
    REQUIRE( test.client.Roundtrip() >= 0 );

    bool bSameSecond = false;
    test.server.Run( [&]
    {
        nAboveCount = parentObj->GetCurrentSubsurfacesAbove().size();
        scale = childObj->GetCurrent().scale;
        bSameSecond = childObj->GetCurrent().buffer != nullptr;
    } );
    REQUIRE( nAboveCount == 1 );
    REQUIRE( scale == 3 );
    REQUIRE( bSameSecond );
    REQUIRE( nFirstReleases == 1 );
    REQUIRE( nSecondReleases == 0 );

    wl_subsurface_destroy( sub );
    wl_surface_destroy( child );
    wl_surface_destroy( parent );
    REQUIRE( test.client.Roundtrip() >= 0 );
    REQUIRE( nSecondReleases == 1 );

    test.server.Run( [&]
    {
        subObj = nullptr;
        childObj = nullptr;
        parentObj = nullptr;
    } );
}

TEST_CASE( "wl_subsurface set_desync applies immediately and flushes cache", "[wayland_subsurface]" )
{
    SubsurfaceTest test;

    wl_surface *parent = wl_compositor_create_surface( test.compositor );
    wl_surface *child = wl_compositor_create_surface( test.compositor );
    wl_subsurface *sub = wl_subcompositor_get_subsurface( test.subcompositor, child, parent );
    wl_surface_commit( parent );

    lilypad::Rc<WlSurface> childObj = test.client.ServerObject<WlSurface>( child );

    wl_surface_set_buffer_scale( child, 2 );
    wl_surface_commit( child );
    REQUIRE( test.client.Roundtrip() >= 0 );

    int32_t scale = 0;
    test.server.Run( [&] { scale = childObj->GetCurrent().scale; } );
    REQUIRE( scale == 1 );

    wl_subsurface_set_desync( sub );
    REQUIRE( test.client.Roundtrip() >= 0 );
    test.server.Run( [&] { scale = childObj->GetCurrent().scale; } );
    REQUIRE( scale == 2 );

    wl_surface_set_buffer_scale( child, 4 );
    wl_surface_commit( child );
    REQUIRE( test.client.Roundtrip() >= 0 );
    test.server.Run( [&]
    {
        scale = childObj->GetCurrent().scale;
        childObj = nullptr;
    } );
    REQUIRE( scale == 4 );
}

TEST_CASE( "nested subsurfaces inherit effective synchronization", "[wayland_subsurface]" )
{
    SubsurfaceTest test;

    wl_surface *root = wl_compositor_create_surface( test.compositor );
    wl_surface *mid = wl_compositor_create_surface( test.compositor );
    wl_surface *leaf = wl_compositor_create_surface( test.compositor );
    wl_subsurface *midSub = wl_subcompositor_get_subsurface( test.subcompositor, mid, root );
    wl_subsurface *leafSub = wl_subcompositor_get_subsurface( test.subcompositor, leaf, mid );
    wl_surface_commit( mid );
    wl_surface_commit( root );
    REQUIRE( test.client.Roundtrip() >= 0 );

    lilypad::Rc<WlSurface> midObj = test.client.ServerObject<WlSurface>( mid );
    lilypad::Rc<WlSurface> leafObj = test.client.ServerObject<WlSurface>( leaf );

    // Desync leaf stays effectively synchronized while mid is synchronized.
    wl_subsurface_set_desync( leafSub );
    wl_surface_set_buffer_scale( leaf, 2 );
    wl_surface_commit( leaf );
    REQUIRE( test.client.Roundtrip() >= 0 );

    int32_t leafScale = 0;
    test.server.Run( [&] { leafScale = leafObj->GetCurrent().scale; } );
    REQUIRE( leafScale == 1 );

    // Switching mid to desync flushes leaf even when mid had no cached commits.
    wl_subsurface_set_desync( midSub );
    REQUIRE( test.client.Roundtrip() >= 0 );
    test.server.Run( [&] { leafScale = leafObj->GetCurrent().scale; } );
    REQUIRE( leafScale == 2 );

    wl_subsurface_set_sync( midSub );
    wl_subsurface_set_sync( leafSub );
    wl_surface_set_buffer_scale( leaf, 3 );
    wl_surface_commit( leaf );
    wl_surface_set_buffer_scale( mid, 5 );
    wl_surface_commit( mid );
    REQUIRE( test.client.Roundtrip() >= 0 );

    int32_t midScale = 0;
    test.server.Run( [&]
    {
        midScale = midObj->GetCurrent().scale;
        leafScale = leafObj->GetCurrent().scale;
    } );
    REQUIRE( midScale == 1 );
    REQUIRE( leafScale == 2 );

    wl_surface_commit( root );
    REQUIRE( test.client.Roundtrip() >= 0 );
    test.server.Run( [&]
    {
        midScale = midObj->GetCurrent().scale;
        leafScale = leafObj->GetCurrent().scale;
        midObj = nullptr;
        leafObj = nullptr;
    } );
    REQUIRE( midScale == 5 );
    REQUIRE( leafScale == 3 );

    // Pending-only desync child also flushes when its parent switches to desync without committing.
    wl_surface *pendingLeaf = wl_compositor_create_surface( test.compositor );
    wl_subsurface *pendingLeafSub = wl_subcompositor_get_subsurface( test.subcompositor, pendingLeaf, mid );
    lilypad::Rc<WlSurface> pendingLeafObj = test.client.ServerObject<WlSurface>( pendingLeaf );
    wl_subsurface_set_desync( pendingLeafSub );
    wl_surface_set_buffer_scale( pendingLeaf, 6 );
    wl_surface_commit( pendingLeaf );
    REQUIRE( test.client.Roundtrip() >= 0 );

    int32_t pendingLeafScale = 0;
    test.server.Run( [&] { pendingLeafScale = pendingLeafObj->GetCurrent().scale; } );
    REQUIRE( pendingLeafScale == 1 );

    wl_subsurface_set_desync( midSub );
    REQUIRE( test.client.Roundtrip() >= 0 );
    test.server.Run( [&]
    {
        pendingLeafScale = pendingLeafObj->GetCurrent().scale;
        pendingLeafObj = nullptr;
    } );
    REQUIRE( pendingLeafScale == 6 );
}

TEST_CASE( "wl_subsurface double-buffers position and stacking order", "[wayland_subsurface]" )
{
    SubsurfaceTest test;

    wl_surface *parent = wl_compositor_create_surface( test.compositor );
    wl_surface *a = wl_compositor_create_surface( test.compositor );
    wl_surface *b = wl_compositor_create_surface( test.compositor );
    wl_subsurface *subA = wl_subcompositor_get_subsurface( test.subcompositor, a, parent );
    wl_subsurface *subB = wl_subcompositor_get_subsurface( test.subcompositor, b, parent );

    lilypad::Rc<WlSurface> parentObj = test.client.ServerObject<WlSurface>( parent );
    lilypad::Rc<WlSubsurface> objA = test.client.ServerObject<WlSubsurface>( subA );
    lilypad::Rc<WlSubsurface> objB = test.client.ServerObject<WlSubsurface>( subB );

    wl_subsurface_set_position( subA, 15, -25 );
    wl_subsurface_place_below( subA, parent );
    wl_subsurface_place_below( subB, a );
    REQUIRE( test.client.Roundtrip() >= 0 );

    int32_t ax = -1, ay = -1;
    size_t nBelow = 99, nAbove = 99;
    test.server.Run( [&]
    {
        ax = objA->GetX();
        ay = objA->GetY();
        nBelow = parentObj->GetCurrentSubsurfacesBelow().size();
        nAbove = parentObj->GetCurrentSubsurfacesAbove().size();
    } );
    REQUIRE( ax == 0 );
    REQUIRE( ay == 0 );
    REQUIRE( nBelow == 0 );
    REQUIRE( nAbove == 0 );

    wl_surface_commit( parent );
    REQUIRE( test.client.Roundtrip() >= 0 );

    std::vector<WlSubsurface *> below;
    std::vector<WlSubsurface *> above;
    test.server.Run( [&]
    {
        ax = objA->GetX();
        ay = objA->GetY();
        below = parentObj->GetCurrentSubsurfacesBelow();
        above = parentObj->GetCurrentSubsurfacesAbove();
    } );
    REQUIRE( ax == 15 );
    REQUIRE( ay == -25 );
    REQUIRE( below == std::vector<WlSubsurface *>{ objB.get(), objA.get() } );
    REQUIRE( above.empty() );

    wl_subsurface_place_above( subB, parent );
    wl_subsurface_place_above( subA, b );
    wl_surface_commit( parent );
    REQUIRE( test.client.Roundtrip() >= 0 );

    test.server.Run( [&]
    {
        below = parentObj->GetCurrentSubsurfacesBelow();
        above = parentObj->GetCurrentSubsurfacesAbove();
    } );
    REQUIRE( below.empty() );
    REQUIRE( above == std::vector<WlSubsurface *>{ objB.get(), objA.get() } );

    test.server.Run( [&]
    {
        objA = nullptr;
        objB = nullptr;
        parentObj = nullptr;
    } );
}

TEST_CASE( "wl_surface subsurface traversal and hit-testing", "[wayland_subsurface]" )
{
    SubsurfaceTest test;

    wl_buffer *parentBuf = test.CreateShmBuffer( 20, 20 );
    wl_buffer *belowBuf = test.CreateShmBuffer( 10, 10 );
    wl_buffer *aboveBuf = test.CreateShmBuffer( 8, 8 );
    wl_buffer *leafBuf = test.CreateShmBuffer( 4, 4 );

    wl_surface *parent = wl_compositor_create_surface( test.compositor );
    wl_surface *below = wl_compositor_create_surface( test.compositor );
    wl_surface *above = wl_compositor_create_surface( test.compositor );
    wl_surface *leaf = wl_compositor_create_surface( test.compositor );

    wl_subsurface *subBelow = wl_subcompositor_get_subsurface( test.subcompositor, below, parent );
    wl_subsurface *subAbove = wl_subcompositor_get_subsurface( test.subcompositor, above, parent );
    wl_subsurface *subLeaf = wl_subcompositor_get_subsurface( test.subcompositor, leaf, above );

    wl_subsurface_place_below( subBelow, parent );
    wl_subsurface_set_position( subBelow, -5, -4 );
    wl_subsurface_place_above( subAbove, parent );
    wl_subsurface_set_position( subAbove, 10, 10 );
    wl_subsurface_set_position( subLeaf, 16, 15 );

    wl_surface_attach( parent, parentBuf, 0, 0 );
    wl_surface_attach( below, belowBuf, 0, 0 );
    wl_surface_attach( above, aboveBuf, 0, 0 );
    wl_surface_attach( leaf, leafBuf, 0, 0 );

    wl_region *aboveInput = wl_compositor_create_region( test.compositor );
    wl_region_add( aboveInput, 4, 4, 4, 4 );
    wl_surface_set_input_region( above, aboveInput );
    wl_region_destroy( aboveInput );

    wl_surface_commit( leaf );
    wl_surface_commit( above );
    wl_surface_commit( below );
    wl_surface_commit( parent );
    REQUIRE( test.client.Roundtrip() >= 0 );

    Rc<WlSurface> parentObj = test.client.ServerObject<WlSurface>( parent );
    Rc<WlSurface> belowObj = test.client.ServerObject<WlSurface>( below );
    Rc<WlSurface> aboveObj = test.client.ServerObject<WlSurface>( above );
    Rc<WlSurface> leafObj = test.client.ServerObject<WlSurface>( leaf );

    struct Visited
    {
        WlSurface *surface;
        i32 x;
        i32 y;
    };
    std::vector<Visited> visited;
    SurfaceBox extents;

    test.server.Run( [&]
    {
        parentObj->ForEachSurface( [&]( WlSurface *s, i32 x, i32 y )
        {
            visited.push_back( { s, x, y } );
        } );
        extents = parentObj->GetExtents();
    } );

    REQUIRE( visited.size() == 4 );
    REQUIRE( visited[0].surface == belowObj.get() );
    REQUIRE( visited[0].x == -5 );
    REQUIRE( visited[0].y == -4 );
    REQUIRE( visited[1].surface == parentObj.get() );
    REQUIRE( visited[1].x == 0 );
    REQUIRE( visited[1].y == 0 );
    REQUIRE( visited[2].surface == aboveObj.get() );
    REQUIRE( visited[2].x == 10 );
    REQUIRE( visited[2].y == 10 );
    REQUIRE( visited[3].surface == leafObj.get() );
    REQUIRE( visited[3].x == 26 );
    REQUIRE( visited[3].y == 25 );

    // Min (-5, -4) and max at leaf (26 + 4, 25 + 4) = (30, 29) give width 35 and height 33.
    REQUIRE( extents == SurfaceBox{ -5, -4, 35, 33 } );


    // Gamescope paints only above-parent branches at the root.
    WlSurface *rootFromLeaf = nullptr;
    WlSurface *hitAbove = nullptr;
    WlSurface *hitFallthrough = nullptr;
    WlSurface *hitBelow = nullptr;
    WlSurface *hitLeaf = nullptr;
    double subX = 0.0, subY = 0.0;
    double leafX = 0.0, leafY = 0.0;
    bool inParent = false;
    bool inAbove = false;
    bool inSelf = false;
    bool inBelow = true;
    bool parentInLeaf = true;
    test.server.Run( [&]
    {
        using namespace gamescope::WaylandServer;
        auto visible = [&]( WlSurface *s ) { return s != leafObj.get(); };
        rootFromLeaf = GetChildSurfaceLink( leafObj.get() ).root;
        inParent = SurfaceInSubtree( leafObj.get(), parentObj.get() );
        inAbove = SurfaceInSubtree( leafObj.get(), aboveObj.get() );
        inSelf = SurfaceInSubtree( leafObj.get(), leafObj.get() );
        inBelow = SurfaceInSubtree( leafObj.get(), belowObj.get() );
        parentInLeaf = SurfaceInSubtree( parentObj.get(), leafObj.get() );
        hitBelow = ChildSurfaceAt( parentObj.get(), -2.0, -1.0, &subX, &subY, visible );
        hitAbove = ChildSurfaceAt( parentObj.get(), 15.5, 15.0, &subX, &subY, visible );
        hitFallthrough = ChildSurfaceAt( parentObj.get(), 11.0, 11.0, &subX, &subY, visible );
        hitLeaf = ChildSurfaceAt( parentObj.get(), 27.5, 26.5, &leafX, &leafY, visible );
    } );
    REQUIRE( rootFromLeaf == parentObj.get() );
    REQUIRE( inParent );
    REQUIRE( inAbove );
    REQUIRE( inSelf );
    REQUIRE( !inBelow );
    REQUIRE( !parentInLeaf );
    REQUIRE( !hitBelow );
    REQUIRE( hitAbove == aboveObj.get() );
    REQUIRE( subX == 5.5 );
    REQUIRE( subY == 5.0 );
    REQUIRE( !hitFallthrough );
    REQUIRE( !hitLeaf );

    // Re-linking must find buffered descendants through a bufferless intermediate
    // while skipping below-parent branches at the root.
    wl_surface_attach( above, nullptr, 0, 0 );
    wl_surface_commit( above );
    wl_subsurface_destroy( subAbove );
    REQUIRE( test.client.Roundtrip() >= 0 );
    gamescope::WaylandServer::ChildSurfaceLink detachedLink;
    test.server.Run( [&] { detachedLink = gamescope::WaylandServer::GetChildSurfaceLink( leafObj.get() ); } );
    REQUIRE_FALSE( detachedLink.root );
    REQUIRE( detachedLink.CanKeepTexture( true ) );
    REQUIRE_FALSE( detachedLink.CanKeepTexture( false ) );

    subAbove = wl_subcompositor_get_subsurface( test.subcompositor, above, parent );
    wl_surface_commit( parent );
    REQUIRE( test.client.Roundtrip() >= 0 );
    bool foundForImport = false;
    bool foundBelowForImport = false;
    bool leafVisible = false;
    auto visitLeaf = [&]( WlSurface *s, i32, i32 ) { leafVisible |= s == leafObj.get(); };
    test.server.Run( [&]
    {
        using namespace gamescope::WaylandServer;
        ForEachLinkedSubsurface( parentObj.get(), [&]( WlSurface *s )
        {
            if ( s == leafObj.get() && s->HasBuffer() )
                foundForImport = true;
            if ( s == belowObj.get() )
                foundBelowForImport = true;
        } );
        ForEachChildSurface( parentObj.get(), visitLeaf );
    } );
    REQUIRE( foundForImport );
    REQUIRE_FALSE( foundBelowForImport );
    REQUIRE_FALSE( leafVisible );

    wl_surface_attach( above, aboveBuf, 0, 0 );
    wl_surface_commit( above );
    wl_surface_commit( parent );
    REQUIRE( test.client.Roundtrip() >= 0 );
    test.server.Run( [&] { gamescope::WaylandServer::ForEachChildSurface( parentObj.get(), visitLeaf ); } );
    REQUIRE( leafVisible );

    wl_subsurface_destroy( subLeaf );
    wl_subsurface_destroy( subAbove );
    wl_subsurface_destroy( subBelow );
    wl_surface_destroy( leaf );
    wl_surface_destroy( above );
    wl_surface_destroy( below );
    wl_surface_destroy( parent );
    wl_buffer_destroy( leafBuf );
    wl_buffer_destroy( aboveBuf );
    wl_buffer_destroy( belowBuf );
    wl_buffer_destroy( parentBuf );
    test.server.Run( [&]
    {
        leafObj = nullptr;
        aboveObj = nullptr;
        belowObj = nullptr;
        parentObj = nullptr;
    } );
}

TEST_CASE( "wl_subsurface validates buffer_scale against cached buffer", "[wayland_subsurface]" )
{
    SECTION( "cached replacement buffer allows scale valid for new buffer" )
    {
        SubsurfaceTest test;
        wl_buffer *buf5 = test.CreateShmBuffer( 5, 5, 0 );
        wl_buffer *buf4 = test.CreateShmBuffer( 4, 4, 256 );

        wl_surface *parent = wl_compositor_create_surface( test.compositor );
        wl_surface *child = wl_compositor_create_surface( test.compositor );
        wl_subsurface *sub = wl_subcompositor_get_subsurface( test.subcompositor, child, parent );
        Rc<WlSurface> childObj = test.client.ServerObject<WlSurface>( child );

        wl_surface_attach( child, buf5, 0, 0 );
        wl_surface_commit( child );
        wl_surface_commit( parent );
        REQUIRE( test.client.Roundtrip() >= 0 );

        wl_surface_attach( child, buf4, 0, 0 );
        wl_surface_commit( child );
        wl_surface_set_buffer_scale( child, 2 );
        wl_surface_commit( child );
        wl_surface_commit( parent );
        REQUIRE( test.client.Roundtrip() >= 0 );
        REQUIRE( test.client.ProtocolError() == -1 );

        int32_t scale = 0;
        int32_t width = 0;
        test.server.Run( [&]
        {
            scale = childObj->GetCurrent().scale;
            width = childObj->GetBufferWidth();
        } );
        REQUIRE( scale == 2 );
        REQUIRE( width == 4 );

        wl_subsurface_destroy( sub );
        wl_surface_destroy( child );
        wl_surface_destroy( parent );
        wl_buffer_destroy( buf4 );
        wl_buffer_destroy( buf5 );
        test.server.Run( [&] { childObj = nullptr; } );
    }

    SECTION( "cached replacement buffer rejects scale invalid for new buffer" )
    {
        SubsurfaceTest test;
        wl_buffer *buf4 = test.CreateShmBuffer( 4, 4, 0 );
        wl_buffer *buf5 = test.CreateShmBuffer( 5, 5, 256 );

        wl_surface *parent = wl_compositor_create_surface( test.compositor );
        wl_surface *child = wl_compositor_create_surface( test.compositor );
        wl_subcompositor_get_subsurface( test.subcompositor, child, parent );

        wl_surface_attach( child, buf4, 0, 0 );
        wl_surface_commit( child );
        wl_surface_commit( parent );
        REQUIRE( test.client.Roundtrip() >= 0 );

        wl_surface_attach( child, buf5, 0, 0 );
        wl_surface_commit( child );
        wl_surface_set_buffer_scale( child, 2 );
        wl_surface_commit( child );
        REQUIRE( test.client.ProtocolError() == WL_SURFACE_ERROR_INVALID_SIZE );

        wl_buffer_destroy( buf5 );
        wl_buffer_destroy( buf4 );
    }

    SECTION( "cached null detach skips scale divisibility check" )
    {
        SubsurfaceTest test;
        wl_buffer *buf5 = test.CreateShmBuffer( 5, 5 );

        wl_surface *parent = wl_compositor_create_surface( test.compositor );
        wl_surface *child = wl_compositor_create_surface( test.compositor );
        wl_subsurface *sub = wl_subcompositor_get_subsurface( test.subcompositor, child, parent );
        Rc<WlSurface> childObj = test.client.ServerObject<WlSurface>( child );

        wl_surface_attach( child, buf5, 0, 0 );
        wl_surface_commit( child );
        wl_surface_commit( parent );
        REQUIRE( test.client.Roundtrip() >= 0 );

        wl_surface_attach( child, nullptr, 0, 0 );
        wl_surface_commit( child );
        wl_surface_set_buffer_scale( child, 2 );
        wl_surface_commit( child );
        wl_surface_commit( parent );
        REQUIRE( test.client.Roundtrip() >= 0 );
        REQUIRE( test.client.ProtocolError() == -1 );

        bool hasBuffer = true;
        int32_t scale = 0;
        test.server.Run( [&]
        {
            hasBuffer = childObj->HasBuffer();
            scale = childObj->GetCurrent().scale;
        } );
        REQUIRE( !hasBuffer );
        REQUIRE( scale == 2 );

        wl_subsurface_destroy( sub );
        wl_surface_destroy( child );
        wl_surface_destroy( parent );
        wl_buffer_destroy( buf5 );
        test.server.Run( [&] { childObj = nullptr; } );
    }
}

TEST_CASE( "nested synchronized subsurfaces apply snapshotted commits atomically", "[wayland_subsurface]" )
{
    SubsurfaceTest test;

    wl_buffer *buf = test.CreateShmBuffer();

    wl_surface *root = wl_compositor_create_surface( test.compositor );
    wl_surface *mid = wl_compositor_create_surface( test.compositor );
    wl_surface *leaf = wl_compositor_create_surface( test.compositor );
    wl_subsurface *subMid = wl_subcompositor_get_subsurface( test.subcompositor, mid, root );
    wl_subsurface *subLeaf = wl_subcompositor_get_subsurface( test.subcompositor, leaf, mid );
    Rc<WlSurface> leafObj = test.client.ServerObject<WlSurface>( leaf );

    SECTION( "later leaf commits wait for the next mid and root commit" )
    {
        wl_surface_set_buffer_scale( leaf, 2 );
        wl_surface_commit( leaf );
        wl_surface_commit( mid );

        wl_surface_set_buffer_scale( leaf, 3 );
        wl_surface_commit( leaf );
        wl_surface_commit( root );
        REQUIRE( test.client.Roundtrip() >= 0 );

        int32_t scale = 0;
        test.server.Run( [&] { scale = leafObj->GetCurrent().scale; } );
        REQUIRE( scale == 2 );

        wl_surface_commit( mid );
        wl_surface_commit( root );
        REQUIRE( test.client.Roundtrip() >= 0 );

        test.server.Run( [&] { scale = leafObj->GetCurrent().scale; } );
        REQUIRE( scale == 3 );
    }

    SECTION( "multiple mid commits merge leaf snapshots without dropping earlier buffer" )
    {
        wl_surface_attach( leaf, buf, 0, 0 );
        wl_surface_set_buffer_scale( leaf, 2 );
        wl_surface_commit( leaf );
        wl_surface_commit( mid );

        wl_surface_set_buffer_scale( leaf, 4 );
        wl_surface_commit( leaf );
        wl_surface_commit( mid );

        wl_surface_commit( root );
        REQUIRE( test.client.Roundtrip() >= 0 );

        bool hasBuffer = false;
        int32_t scale = 0;
        test.server.Run( [&]
        {
            hasBuffer = leafObj->HasBuffer();
            scale = leafObj->GetCurrent().scale;
        } );
        REQUIRE( hasBuffer );
        REQUIRE( scale == 4 );
    }

    wl_subsurface_destroy( subLeaf );
    wl_subsurface_destroy( subMid );
    wl_surface_destroy( leaf );
    wl_surface_destroy( mid );
    wl_surface_destroy( root );
    wl_buffer_destroy( buf );
    test.server.Run( [&] { leafObj = nullptr; } );
}

TEST_CASE( "wl_surface commit extensions retire superseded synchronized commits", "[wayland_subsurface]" )
{
    SubsurfaceTest test;
    wl_buffer *bufA = test.CreateShmBuffer( 4, 4, 0 );
    wl_buffer *bufB = test.CreateShmBuffer( 4, 4, 64 );

    wl_surface *parent = wl_compositor_create_surface( test.compositor );
    wl_surface *child = wl_compositor_create_surface( test.compositor );
    wl_subsurface *sub = wl_subcompositor_get_subsurface( test.subcompositor, child, parent );
    Rc<WlSurface> childObj = test.client.ServerObject<WlSurface>( child );

    std::vector<int> released;
    std::vector<int> applied;
    TestCommitStateObserver observer;
    observer.applied = &applied;
    test.server.Run( [&] { childObj->AddObserver( &observer ); } );

    auto makeToken = [&]( int id )
    {
        auto token = std::make_shared<CommitToken>();
        token->id = id;
        token->released = &released;
        return token;
    };

    // Commit A with token 1, then supersede with commit B and token 2.
    test.server.Run( [&] { observer.pending = makeToken( 1 ); } );
    wl_surface_attach( child, bufA, 0, 0 );
    wl_surface_commit( child );
    REQUIRE( test.client.Roundtrip() >= 0 );
    REQUIRE( released.empty() );

    test.server.Run( [&] { observer.pending = makeToken( 2 ); } );
    wl_surface_attach( child, bufB, 0, 0 );
    wl_surface_commit( child );
    REQUIRE( test.client.Roundtrip() >= 0 );
    REQUIRE( released == std::vector<int>{ 1 } );
    REQUIRE( applied.empty() );

    // A bufferless commit keeps token 2 alive until parent commit applies it.
    wl_surface_set_buffer_scale( child, 2 );
    wl_surface_commit( child );
    wl_surface_commit( parent );
    REQUIRE( test.client.Roundtrip() >= 0 );
    REQUIRE( applied == std::vector<int>{ 2 } );
    REQUIRE( released == std::vector<int>{ 1, 2 } );

    // Destroying the subsurface applies its cached commit immediately.
    test.server.Run( [&] { observer.pending = makeToken( 3 ); } );
    wl_surface_attach( child, bufA, 0, 0 );
    wl_surface_commit( child );
    REQUIRE( test.client.Roundtrip() >= 0 );
    wl_subsurface_destroy( sub );
    REQUIRE( test.client.Roundtrip() >= 0 );
    REQUIRE( applied == std::vector<int>{ 2, 3 } );
    REQUIRE( released == std::vector<int>{ 1, 2, 3 } );

    test.server.Run( [&]
    {
        childObj->RemoveObserver( &observer );
        childObj = nullptr;
    } );
    wl_surface_destroy( child );
    wl_surface_destroy( parent );
    wl_buffer_destroy( bufB );
    wl_buffer_destroy( bufA );
}

TEST_CASE( "destroying a snapshotted nested subsurface releases buffer and commit state immediately", "[wayland_subsurface]" )
{
    SubsurfaceTest test;
    wl_buffer *buf = test.CreateShmBuffer();

    int nReleases = 0;
    wl_buffer_add_listener( buf, &s_ReleaseCounter, &nReleases );

    // Create leaf first so client disconnect destroys leaf before mid after DEFUNCT_ROLE_OBJECT.
    wl_surface *leaf = wl_compositor_create_surface( test.compositor );
    wl_surface *root = wl_compositor_create_surface( test.compositor );
    wl_surface *mid = wl_compositor_create_surface( test.compositor );
    wl_subsurface *subMid = wl_subcompositor_get_subsurface( test.subcompositor, mid, root );
    wl_subsurface *subLeaf = wl_subcompositor_get_subsurface( test.subcompositor, leaf, mid );
    Rc<WlSurface> leafObj = test.client.ServerObject<WlSurface>( leaf );

    std::vector<int> applied;
    std::vector<int> released;
    TestCommitStateObserver observer;
    observer.applied = &applied;
    test.server.Run( [&]
    {
        leafObj->AddObserver( &observer );
        auto token = std::make_shared<CommitToken>();
        token->id = 1;
        token->released = &released;
        observer.pending = std::move( token );
    } );

    static const wl_callback_listener s_FrameListener =
    {
        .done = []( void *data, wl_callback *cb, uint32_t time )
        {
            *static_cast<uint32_t *>( data ) = time;
            wl_callback_destroy( cb );
        },
    };
    uint32_t frameTime = 0;
    wl_callback_add_listener( wl_surface_frame( leaf ), &s_FrameListener, &frameTime );

    wl_surface_attach( leaf, buf, 0, 0 );
    wl_surface_commit( leaf );
    wl_surface_commit( mid );
    REQUIRE( test.client.Roundtrip() >= 0 );
    REQUIRE( nReleases == 0 );
    REQUIRE( applied.empty() );
    REQUIRE( released.empty() );

    SECTION( "role destroyed while surface stays alive applies snapshotted state" )
    {
        wl_subsurface_destroy( subLeaf );
        REQUIRE( test.client.Roundtrip() >= 0 );

        bool hasBuffer = false;
        bool sawRoleOnCommit = false;
        bool liveSubAfter = true;
        bool hasSubRoleAfter = false;
        test.server.Run( [&]
        {
            hasBuffer = leafObj->GetCurrent().buffer != nullptr;
            sawRoleOnCommit = observer.sawSubsurfaceRoleOnCommit;
            liveSubAfter = WlSubsurface::TryFromSurface( leafObj.get() ) != nullptr;
            hasSubRoleAfter = leafObj->HasRole( WlSubsurface::k_RoleName );
            leafObj->SendFrameDone( 77 );
        } );
        REQUIRE( test.client.Roundtrip() >= 0 );
        REQUIRE( hasBuffer );
        REQUIRE( sawRoleOnCommit );
        REQUIRE( !liveSubAfter );
        REQUIRE( hasSubRoleAfter );
        REQUIRE( applied == std::vector<int>{ 1 } );
        REQUIRE( released == std::vector<int>{ 1 } );
        REQUIRE( nReleases == 0 );
        REQUIRE( frameTime == 77 );

        wl_surface_destroy( leaf );
        REQUIRE( test.client.Roundtrip() >= 0 );
        REQUIRE( nReleases == 1 );
    }

    SECTION( "surface destroyed before role releases snapshotted state immediately" )
    {
        wl_surface_destroy( leaf );
        REQUIRE( test.client.ProtocolError() == WL_SURFACE_ERROR_DEFUNCT_ROLE_OBJECT );
        std::vector<int> appliedAfter;
        std::vector<int> releasedAfter;
        test.server.Run( [&]
        {
            appliedAfter = applied;
            releasedAfter = released;
        } );
        REQUIRE( appliedAfter.empty() );
        REQUIRE( releasedAfter == std::vector<int>{ 1 } );
        REQUIRE( frameTime == 0 );

        wl_subsurface_destroy( subLeaf );
    }

    test.server.Run( [&]
    {
        leafObj->RemoveObserver( &observer );
        leafObj = nullptr;
    } );
    wl_subsurface_destroy( subMid );
    wl_surface_destroy( mid );
    wl_surface_destroy( root );
    wl_buffer_destroy( buf );
}

TEST_CASE( "wl_subsurface teardown applies cached commit and notifies unmap on parent destroy", "[wayland_subsurface]" )
{
    SubsurfaceTest test;
    wl_buffer *buf = test.CreateShmBuffer();

    SECTION( "destroying wl_subsurface applies cached buffer and frame callback" )
    {
        wl_surface *parent = wl_compositor_create_surface( test.compositor );
        wl_surface *child = wl_compositor_create_surface( test.compositor );
        wl_subsurface *sub = wl_subcompositor_get_subsurface( test.subcompositor, child, parent );
        Rc<WlSurface> childObj = test.client.ServerObject<WlSurface>( child );

        int frameDoneCount = 0;
        static const wl_callback_listener s_FrameListener =
        {
            .done = []( void *data, wl_callback *cb, uint32_t )
            {
                ++*static_cast<int *>( data );
                wl_callback_destroy( cb );
            },
        };
        wl_callback *cb = wl_surface_frame( child );
        wl_callback_add_listener( cb, &s_FrameListener, &frameDoneCount );
        wl_surface_attach( child, buf, 0, 0 );
        wl_surface_commit( child );
        REQUIRE( test.client.Roundtrip() >= 0 );

        wl_subsurface_destroy( sub );
        REQUIRE( test.client.Roundtrip() >= 0 );

        bool hasBuffer = false;
        test.server.Run( [&]
        {
            hasBuffer = childObj->HasBuffer();
            childObj->SendFrameDone( 42 );
            childObj = nullptr;
        } );
        REQUIRE( hasBuffer );
        REQUIRE( test.client.Roundtrip() >= 0 );
        REQUIRE( frameDoneCount == 1 );

        wl_surface_destroy( child );
        wl_surface_destroy( parent );
    }

    SECTION( "destroying parent surface applies cached commit and notifies child unmapped" )
    {
        struct UnmapObserver final : IWlSurfaceObserver
        {
            int unmaps = 0;
            void OnUnmapped( WlSurface & ) override { ++unmaps; }
        } observer;

        wl_surface *parent = wl_compositor_create_surface( test.compositor );
        wl_surface *child = wl_compositor_create_surface( test.compositor );
        wl_subsurface *sub = wl_subcompositor_get_subsurface( test.subcompositor, child, parent );
        Rc<WlSurface> childObj = test.client.ServerObject<WlSurface>( child );
        test.server.Run( [&] { childObj->AddObserver( &observer ); } );

        wl_surface_attach( child, buf, 0, 0 );
        wl_surface_commit( child );
        REQUIRE( test.client.Roundtrip() >= 0 );

        wl_surface_destroy( parent );
        REQUIRE( test.client.Roundtrip() >= 0 );
        bool hasBuffer = false;
        test.server.Run( [&] { hasBuffer = childObj->HasBuffer(); } );
        REQUIRE( observer.unmaps == 1 );
        REQUIRE( hasBuffer );

        wl_subsurface_destroy( sub );
        REQUIRE( test.client.Roundtrip() >= 0 );
        REQUIRE( observer.unmaps == 1 );

        test.server.Run( [&]
        {
            childObj->RemoveObserver( &observer );
            childObj = nullptr;
        } );
        wl_surface_destroy( child );
    }

    SECTION( "parent commit reports subsurface position and stacking changes" )
    {
        struct SubsurfaceChangeObserver final : IWlSurfaceObserver
        {
            bool changed = false;
            void OnCommit( WlSurface &surf ) override { changed = surf.DidSubsurfacesChange(); }
        } observer;

        wl_surface *parent = wl_compositor_create_surface( test.compositor );
        wl_surface *childA = wl_compositor_create_surface( test.compositor );
        wl_surface *childB = wl_compositor_create_surface( test.compositor );
        wl_subsurface *subA = wl_subcompositor_get_subsurface( test.subcompositor, childA, parent );
        wl_subsurface *subB = wl_subcompositor_get_subsurface( test.subcompositor, childB, parent );
        Rc<WlSurface> parentObj = test.client.ServerObject<WlSurface>( parent );
        test.server.Run( [&] { parentObj->AddObserver( &observer ); } );

        wl_surface_commit( parent );
        REQUIRE( test.client.Roundtrip() >= 0 );
        REQUIRE( observer.changed );

        wl_surface_commit( parent );
        REQUIRE( test.client.Roundtrip() >= 0 );
        REQUIRE( !observer.changed );

        wl_subsurface_set_position( subA, 10, 20 );
        wl_surface_commit( parent );
        REQUIRE( test.client.Roundtrip() >= 0 );
        REQUIRE( observer.changed );

        wl_surface_commit( parent );
        REQUIRE( test.client.Roundtrip() >= 0 );
        REQUIRE( !observer.changed );

        wl_subsurface_place_below( subB, childA );
        wl_surface_commit( parent );
        REQUIRE( test.client.Roundtrip() >= 0 );
        REQUIRE( observer.changed );

        test.server.Run( [&]
        {
            parentObj->RemoveObserver( &observer );
            parentObj = nullptr;
        } );
        wl_subsurface_destroy( subB );
        wl_subsurface_destroy( subA );
        wl_surface_destroy( childB );
        wl_surface_destroy( childA );
        wl_surface_destroy( parent );
    }

    SECTION( "destroying intermediate sync subsurface flushes desync child" )
    {
        wl_surface *root = wl_compositor_create_surface( test.compositor );
        wl_surface *mid = wl_compositor_create_surface( test.compositor );
        wl_surface *leaf = wl_compositor_create_surface( test.compositor );
        wl_subsurface *subMid = wl_subcompositor_get_subsurface( test.subcompositor, mid, root );
        wl_subsurface *subLeaf = wl_subcompositor_get_subsurface( test.subcompositor, leaf, mid );
        wl_subsurface_set_desync( subLeaf );
        Rc<WlSurface> leafObj = test.client.ServerObject<WlSurface>( leaf );

        wl_surface_attach( leaf, buf, 0, 0 );
        wl_surface_commit( leaf );
        REQUIRE( test.client.Roundtrip() >= 0 );

        bool hasBefore = true;
        bool hasAfter = false;
        test.server.Run( [&] { hasBefore = leafObj->HasBuffer(); } );
        REQUIRE( !hasBefore );

        wl_subsurface_destroy( subMid );
        REQUIRE( test.client.Roundtrip() >= 0 );
        test.server.Run( [&]
        {
            hasAfter = leafObj->HasBuffer();
            leafObj = nullptr;
        } );
        REQUIRE( hasAfter );

        wl_subsurface_destroy( subLeaf );
        wl_surface_destroy( leaf );
        wl_surface_destroy( mid );
        wl_surface_destroy( root );
    }

    wl_buffer_destroy( buf );
}
