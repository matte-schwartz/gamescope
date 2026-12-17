#include <catch2/catch_test_macros.hpp>

#include "lilypad_test_display.hpp"

#include <Lilypad/Wayland/Core/wl_compositor.h>
#include <Lilypad/Wayland/Core/wl_shm.h>

#include <set>

using namespace lilypad;

namespace
{
    constexpr int32_t k_nPoolSize = 4096;

    struct ShmTest
    {
        WaylandTestDisplay server;
        Rc<WaylandGlobal> compositorGlobal;
        Rc<WaylandGlobal> shmGlobal;
        WaylandTestClient client{ server };
        wl_compositor *compositor = nullptr;
        wl_shm *shm = nullptr;
        TestShmPool pool{ k_nPoolSize, "lilypad-test-shm" };
        uint32_t *pPixels = nullptr;

        ShmTest()
        {
            server.Run( [this]
            {
                server.display.LinkShmFormatProvider( new TestShmFormatProvider(
                {
                    DRM_FORMAT_ARGB8888,
                    DRM_FORMAT_XRGB8888,
                    DRM_FORMAT_RGB565,
                    DRM_FORMAT_ABGR16161616F,
                    DRM_FORMAT_ABGR2101010,
                    DRM_FORMAT_NV12,
                } ) );
                compositorGlobal = WaylandGlobal::Create<WlCompositor>( server.display.GetWlDisplay() );
                shmGlobal = WaylandGlobal::Create<WlShm>( server.display.GetWlDisplay() );
            } );
            compositor = client.Bind<wl_compositor>( &wl_compositor_interface, WlCompositor::Version );
            shm = client.Bind<wl_shm>( &wl_shm_interface, 1 );
            pPixels = static_cast<uint32_t *>( mmap( nullptr, k_nPoolSize, PROT_READ | PROT_WRITE, MAP_SHARED, pool.fd, 0 ) );
            REQUIRE( pPixels != MAP_FAILED );
        }

        ~ShmTest()
        {
            munmap( pPixels, k_nPoolSize );
            server.Run( [this]
            {
                compositorGlobal = nullptr;
                shmGlobal = nullptr;
                server.display.LinkShmFormatProvider( nullptr );
            } );
        }
    };

    const wl_buffer_listener s_ReleaseCounter =
    {
        .release = []( void *pData, wl_buffer * ) { ++*static_cast<int *>( pData ); },
    };
}

TEST_CASE( "wl_shm buffers read pixels at offset and track release lifecycle", "[wayland_shm]" )
{
    ShmTest test;
    wl_buffer *first = test.pool.CreateBuffer( test.shm, 4, 2, 16, WL_SHM_FORMAT_ARGB8888 );
    wl_buffer *second = test.pool.CreateBuffer( test.shm, 4, 2, 64, WL_SHM_FORMAT_XRGB8888 );
    for ( uint32_t i = 0; i < 8; i++ )
        test.pPixels[4 + i] = 0xff000000u | i;

    int firstReleases = 0, secondReleases = 0;
    wl_buffer_add_listener( first, &s_ReleaseCounter, &firstReleases );
    wl_buffer_add_listener( second, &s_ReleaseCounter, &secondReleases );

    wl_surface *surface = wl_compositor_create_surface( test.compositor );
    Rc<WlSurface> object = test.client.ServerObject<WlSurface>( surface );
    wl_surface_attach( surface, first, 0, 0 );
    wl_surface_commit( surface );
    REQUIRE( test.client.Roundtrip() >= 0 );

    ShmTextureAttributes attrs;
    uint32_t readback[8] = {};
    test.server.Run( [&]
    {
        attrs = object->GetCurrent().buffer->Texture()->Get<ShmTextureAttributes>();
        memcpy( readback, attrs.Access().Ptr(), sizeof( readback ) );
        attrs.pool = nullptr;
    } );
    REQUIRE( attrs.offset == 16 );
    REQUIRE( attrs.format == DRM_FORMAT_ARGB8888 );
    REQUIRE( memcmp( readback, test.pPixels + 4, sizeof( readback ) ) == 0 );
    REQUIRE( firstReleases == 0 );

    // Replacing a pending buffer before commit does not release it.
    wl_surface_attach( surface, second, 0, 0 );
    wl_surface_attach( surface, first, 0, 0 );
    wl_surface_commit( surface );
    REQUIRE( test.client.Roundtrip() >= 0 );
    REQUIRE( secondReleases == 0 );

    // Committing a different buffer releases the previous one, and null releases the current one.
    wl_surface_attach( surface, second, 0, 0 );
    wl_surface_commit( surface );
    REQUIRE( test.client.Roundtrip() >= 0 );
    REQUIRE( firstReleases == 1 );
    wl_surface_attach( surface, nullptr, 0, 0 );
    wl_surface_commit( surface );
    REQUIRE( test.client.Roundtrip() >= 0 );
    REQUIRE( secondReleases == 1 );

    test.server.Run( [&] { object = nullptr; } );
    wl_surface_destroy( surface );
    wl_buffer_destroy( second );
    wl_buffer_destroy( first );
}

TEST_CASE( "wl_shm_pool keeps reads valid across resize and reads zeroes after truncate", "[wayland_shm]" )
{
    ShmTest test;
    wl_shm_pool *pool = wl_shm_create_pool( test.shm, test.pool.fd, k_nPoolSize );
    wl_buffer *buffer = wl_shm_pool_create_buffer( pool, 0, 4, 4, 16, WL_SHM_FORMAT_ARGB8888 );
    for ( uint32_t i = 0; i < 16; i++ )
        test.pPixels[i] = 0xffcd0000u | i;

    wl_surface *surface = wl_compositor_create_surface( test.compositor );
    Rc<WlSurface> object = test.client.ServerObject<WlSurface>( surface );
    wl_surface_attach( surface, buffer, 0, 0 );
    wl_surface_commit( surface );
    REQUIRE( test.client.Roundtrip() >= 0 );

    ShmTextureAttributes attrs;
    test.server.Run( [&]
    {
        attrs = object->GetCurrent().buffer->Texture()->Get<ShmTextureAttributes>();
        object = nullptr;
    } );

    SECTION( "open ShmAccess survives pool resize" )
    {
        ShmAccess before = attrs.Access();
        REQUIRE( ftruncate( test.pool.fd, k_nPoolSize * 16 ) == 0 );
        wl_shm_pool_resize( pool, k_nPoolSize * 16 );
        REQUIRE( test.client.Roundtrip() >= 0 );

        ShmAccess after = attrs.Access();
        REQUIRE( after.Ptr() != before.Ptr() );
        REQUIRE( memcmp( before.Ptr(), test.pPixels, 64 ) == 0 );
        REQUIRE( memcmp( after.Ptr(), test.pPixels, 64 ) == 0 );
    }

    SECTION( "buffer truncated to zero reads zeroes on Wayland and worker threads until resize" )
    {
        REQUIRE( ftruncate( test.pool.fd, 0 ) == 0 );
        static constexpr uint32_t s_uZeroes[16] = {};
        uint32_t onWayland[16], onWorker[16];
        memset( onWayland, 0xff, sizeof( onWayland ) );
        memset( onWorker, 0xff, sizeof( onWorker ) );

        test.server.Run( [&] { memcpy( onWayland, attrs.Access().Ptr(), sizeof( onWayland ) ); } );
        memcpy( onWorker, attrs.Access().Ptr(), sizeof( onWorker ) );
        REQUIRE( memcmp( onWayland, s_uZeroes, sizeof( onWayland ) ) == 0 );
        REQUIRE( memcmp( onWorker, s_uZeroes, sizeof( onWorker ) ) == 0 );

        REQUIRE( ftruncate( test.pool.fd, k_nPoolSize ) == 0 );
        memset( test.pPixels, 0xab, 64 );
        wl_shm_pool_resize( pool, k_nPoolSize );
        REQUIRE( test.client.Roundtrip() >= 0 );
        REQUIRE( memcmp( attrs.Access().Ptr(), test.pPixels, 64 ) == 0 );
    }

    test.server.Run( [&] { attrs.pool = nullptr; } );
    wl_shm_pool_destroy( pool );
    wl_surface_destroy( surface );
    wl_buffer_destroy( buffer );
}

TEST_CASE( "wl_buffer cross-thread release handles re-ref and client destroy", "[wayland_shm]" )
{
    ShmTest test;
    wl_buffer *first = test.pool.CreateBuffer( test.shm, 4, 4, 0, WL_SHM_FORMAT_XRGB8888 );
    wl_buffer *second = test.pool.CreateBuffer( test.shm, 4, 4, 64, WL_SHM_FORMAT_XRGB8888 );

    int firstReleases = 0;
    wl_buffer_add_listener( first, &s_ReleaseCounter, &firstReleases );

    wl_surface *surface = wl_compositor_create_surface( test.compositor );
    Rc<WlSurface> object = test.client.ServerObject<WlSurface>( surface );
    wl_surface_attach( surface, first, 0, 0 );
    wl_surface_commit( surface );
    REQUIRE( test.client.Roundtrip() >= 0 );

    Rc<WlBuffer> held;
    test.server.Run( [&] { held = object->GetCurrent().buffer; } );

    wl_surface_attach( surface, second, 0, 0 );
    wl_surface_commit( surface );
    REQUIRE( test.client.Roundtrip() >= 0 );
    REQUIRE( firstReleases == 0 );

    SECTION( "released once last external ref drops" )
    {
        held = nullptr;
        REQUIRE( test.client.Roundtrip() >= 0 );
        REQUIRE( firstReleases == 1 );
    }

    SECTION( "re-ref before queued EmitRelease cancels premature release" )
    {
        Rc<WlBuffer> again;
        test.server.Run( [&]
        {
            WlBuffer *pBuffer = held.get();
            std::thread( [&] { held = nullptr; } ).join();
            again = pBuffer;
        } );
        REQUIRE( test.client.Roundtrip() >= 0 );
        REQUIRE( firstReleases == 0 );

        test.server.Run( [&] { again = nullptr; } );
        REQUIRE( test.client.Roundtrip() >= 0 );
        REQUIRE( firstReleases == 1 );
    }

    SECTION( "no release after client destroys wl_buffer" )
    {
        wl_buffer_destroy( first );
        REQUIRE( test.client.Roundtrip() >= 0 );
        held = nullptr;
        REQUIRE( test.client.Roundtrip() >= 0 );
        REQUIRE( firstReleases == 0 );
    }

    test.server.Run( [&] { object = nullptr; } );
    wl_surface_destroy( surface );
    wl_buffer_destroy( second );
}

TEST_CASE( "wl_shm advertises provider formats and computes RGB565 and FP16 strides", "[wayland_shm]" )
{
    ShmTest test;
    std::set<uint32_t> advertised;
    static const wl_shm_listener s_ShmListener =
    {
        .format = []( void *data, wl_shm *, uint32_t format )
        {
            static_cast<std::set<uint32_t> *>( data )->insert( format );
        },
    };
    wl_shm_add_listener( test.shm, &s_ShmListener, &advertised );
    REQUIRE( test.client.Roundtrip() >= 0 );
    REQUIRE( advertised == std::set<uint32_t>{
        WL_SHM_FORMAT_ARGB8888,
        WL_SHM_FORMAT_XRGB8888,
        WL_SHM_FORMAT_RGB565,
        WL_SHM_FORMAT_ABGR16161616F,
        WL_SHM_FORMAT_ABGR2101010,
    } );

    wl_buffer *rgb565 = test.pool.CreateBuffer( test.shm, 3, 2, 0, WL_SHM_FORMAT_RGB565, 6 );
    wl_buffer *fp16 = test.pool.CreateBuffer( test.shm, 4, 2, 64, WL_SHM_FORMAT_ABGR16161616F, 32 );
    wl_surface *surface = wl_compositor_create_surface( test.compositor );
    Rc<WlSurface> object = test.client.ServerObject<WlSurface>( surface );

    wl_surface_attach( surface, rgb565, 0, 0 );
    wl_surface_commit( surface );
    REQUIRE( test.client.Roundtrip() >= 0 );
    u32 format = 0, stride = 0;
    test.server.Run( [&]
    {
        const ShmTextureAttributes &a = object->GetCurrent().buffer->TextureRef().Get<ShmTextureAttributes>();
        format = a.format;
        stride = a.stride;
    } );
    REQUIRE( format == DRM_FORMAT_RGB565 );
    REQUIRE( stride == 6 );

    wl_surface_attach( surface, fp16, 0, 0 );
    wl_surface_commit( surface );
    REQUIRE( test.client.Roundtrip() >= 0 );
    test.server.Run( [&]
    {
        const ShmTextureAttributes &a = object->GetCurrent().buffer->TextureRef().Get<ShmTextureAttributes>();
        format = a.format;
        stride = a.stride;
        object = nullptr;
    } );
    REQUIRE( format == DRM_FORMAT_ABGR16161616F );
    REQUIRE( stride == 32 );

    wl_surface_destroy( surface );
    wl_buffer_destroy( fp16 );
    wl_buffer_destroy( rgb565 );
}

TEST_CASE( "WlBuffer notifies observers once on resource destruction", "[wayland_shm]" )
{
    ShmTest test;
    wl_buffer *buffer = test.pool.CreateBuffer( test.shm, 4, 2 );
    struct Obs final : IWlBufferObserver
    {
        int count = 0;
        void OnBufferDestroyed( WlBuffer & ) override { ++count; }
    } obs;
    Rc<WlBuffer> obj = test.client.ServerObject<WlBuffer>( buffer );
    test.server.Run( [&] { obj->AddObserver( &obs ); } );
    wl_buffer_destroy( buffer );
    REQUIRE( test.client.Roundtrip() >= 0 );
    test.server.Run( [&] { obj = nullptr; } );
    REQUIRE( obs.count == 1 );
}
