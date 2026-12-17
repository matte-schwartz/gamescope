#include <catch2/catch_test_macros.hpp>

#include "lilypad_test_display.hpp"

#include <Lilypad/Wayland/Core/wl_compositor.h>
#include <Lilypad/Wayland/LinuxDmabuf/linux_dmabuf_v1.h>

#include "linux-dmabuf-v1-client-protocol.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <set>

using namespace lilypad;

namespace
{
    constexpr uint64_t k_ulTiled = 0x0100000000000001ul;
    using FormatModifier = std::pair<uint32_t, uint64_t>;

    class TestModifiers final : public RcObjectOverridable, public IDrmModifierProvider
    {
    public:
        RC_FORWARD( RcObjectOverridable )

        const DrmFormatModifierSet &GetSupportedDrmModifiers() const override { return m_modifiers; }

        DrmFormatModifierSet m_modifiers =
        {
            { DRM_FORMAT_ARGB8888, { DRM_FORMAT_MOD_INVALID, DRM_FORMAT_MOD_LINEAR } },
            { DRM_FORMAT_XRGB8888, { DRM_FORMAT_MOD_INVALID, DRM_FORMAT_MOD_LINEAR, k_ulTiled } },
        };
    };

    struct DmabufTest
    {
        WaylandTestDisplay server;
        Rc<WaylandGlobal> compositorGlobal;
        Rc<WaylandGlobal> dmabufGlobal;
        WaylandTestClient client{ server };
        wl_compositor *compositor = nullptr;
        zwp_linux_dmabuf_v1 *dmabuf = nullptr;
        dev_t device = makedev( 226, 128 );

        DmabufTest( uint32_t version = 4, DrmFormatModifierSet modifiers = {}, int drmFd = -1 )
        {
            server.Run( [this, modifiers = std::move( modifiers ), drmFd]() mutable
            {
                auto *provider = new TestModifiers;
                if ( !modifiers.empty() )
                    provider->m_modifiers = std::move( modifiers );
                server.display.LinkDrmModifierProvider( provider, device, drmFd );
                compositorGlobal = WaylandGlobal::Create<WlCompositor>( server.display.GetWlDisplay() );
                dmabufGlobal = WaylandGlobal::Create<LinuxDmabufV1>( server.display.GetWlDisplay() );
            } );
            compositor = client.Bind<wl_compositor>( &wl_compositor_interface, WlCompositor::Version );
            dmabuf = client.Bind<zwp_linux_dmabuf_v1>( &zwp_linux_dmabuf_v1_interface, version );
        }

        ~DmabufTest()
        {
            server.Run( [this]
            {
                compositorGlobal = nullptr;
                dmabufGlobal = nullptr;
                server.display.LinkDrmModifierProvider( nullptr, 0 );
            } );
        }

        static int CreateFile( size_t size )
        {
            int fd = memfd_create( "lilypad-test-dmabuf", MFD_CLOEXEC );
            REQUIRE( fd >= 0 );
            REQUIRE( ftruncate( fd, size ) == 0 );
            return fd;
        }
    };

    struct ParamsResult
    {
        wl_buffer *created = nullptr;
        bool failed = false;
    };

    const zwp_linux_buffer_params_v1_listener s_ParamsListener =
    {
        .created = []( void *data, zwp_linux_buffer_params_v1 *, wl_buffer *buf ) { static_cast<ParamsResult *>( data )->created = buf; },
        .failed = []( void *data, zwp_linux_buffer_params_v1 * ) { static_cast<ParamsResult *>( data )->failed = true; },
    };
}

TEST_CASE( "linux-dmabuf v4 advertises feedback and imports planes", "[wayland_dmabuf]" )
{
    DmabufTest test;

    struct Feedback
    {
        int tableFd = -1;
        uint32_t tableSize = 0;
        dev_t mainDevice = 0;
        std::vector<uint16_t> indices;
        bool done = false;
    } fb;
    static const zwp_linux_dmabuf_feedback_v1_listener s_FbListener =
    {
        .done = []( void *d, zwp_linux_dmabuf_feedback_v1 * ) { static_cast<Feedback *>( d )->done = true; },
        .format_table = []( void *d, zwp_linux_dmabuf_feedback_v1 *, int32_t fd, uint32_t size )
        {
            auto *f = static_cast<Feedback *>( d );
            f->tableFd = fd;
            f->tableSize = size;
        },
        .main_device = []( void *d, zwp_linux_dmabuf_feedback_v1 *, wl_array *dev )
        {
            memcpy( &static_cast<Feedback *>( d )->mainDevice, dev->data, sizeof( dev_t ) );
        },
        .tranche_done = []( void *, zwp_linux_dmabuf_feedback_v1 * ) {},
        .tranche_target_device = []( void *, zwp_linux_dmabuf_feedback_v1 *, wl_array * ) {},
        .tranche_formats = []( void *d, zwp_linux_dmabuf_feedback_v1 *, wl_array *idx )
        {
            auto *p = static_cast<const uint16_t *>( idx->data );
            static_cast<Feedback *>( d )->indices.assign( p, p + idx->size / sizeof( uint16_t ) );
        },
        .tranche_flags = []( void *, zwp_linux_dmabuf_feedback_v1 *, uint32_t ) {},
    };

    zwp_linux_dmabuf_feedback_v1 *fbObj = zwp_linux_dmabuf_v1_get_default_feedback( test.dmabuf );
    zwp_linux_dmabuf_feedback_v1_add_listener( fbObj, &s_FbListener, &fb );
    REQUIRE( test.client.Roundtrip() >= 0 );
    REQUIRE( fb.done );
    REQUIRE( fb.mainDevice == test.device );
    REQUIRE( fb.indices.size() == 5 );

    struct Entry { uint32_t format, pad; uint64_t mod; };
    const Entry *table = static_cast<const Entry *>( mmap( nullptr, fb.tableSize, PROT_READ, MAP_PRIVATE, fb.tableFd, 0 ) );
    REQUIRE( table != MAP_FAILED );
    std::set<FormatModifier> listed;
    for ( uint16_t i : fb.indices )
        listed.emplace( table[i].format, table[i].mod );
    REQUIRE( listed == std::set<FormatModifier>{
        { DRM_FORMAT_ARGB8888, DRM_FORMAT_MOD_INVALID }, { DRM_FORMAT_ARGB8888, DRM_FORMAT_MOD_LINEAR },
        { DRM_FORMAT_XRGB8888, DRM_FORMAT_MOD_INVALID }, { DRM_FORMAT_XRGB8888, DRM_FORMAT_MOD_LINEAR },
        { DRM_FORMAT_XRGB8888, k_ulTiled },
    } );
    munmap( const_cast<Entry *>( table ), fb.tableSize );
    close( fb.tableFd );

    int fd = DmabufTest::CreateFile( 64 * 256 + 128 );
    zwp_linux_buffer_params_v1 *params = zwp_linux_dmabuf_v1_create_params( test.dmabuf );
    zwp_linux_buffer_params_v1_add( params, fd, 0, 128, 256, k_ulTiled >> 32, k_ulTiled & 0xffffffff );
    ParamsResult result;
    zwp_linux_buffer_params_v1_add_listener( params, &s_ParamsListener, &result );
    zwp_linux_buffer_params_v1_create( params, 64, 64, DRM_FORMAT_XRGB8888, 0 );
    REQUIRE( test.client.Roundtrip() >= 0 );
    REQUIRE( !result.failed );
    REQUIRE( result.created != nullptr );

    wl_surface *surface = wl_compositor_create_surface( test.compositor );
    Rc<WlSurface> surfObj = test.client.ServerObject<WlSurface>( surface );
    wl_surface_attach( surface, result.created, 0, 0 );
    wl_surface_commit( surface );
    REQUIRE( test.client.Roundtrip() >= 0 );

    DmabufAttributes attrs;
    test.server.Run( [&]
    {
        attrs = surfObj->GetCurrent().buffer->TextureRef().Get<DmabufAttributes>();
        surfObj = nullptr;
    } );
    REQUIRE( attrs.width == 64 );
    REQUIRE( attrs.format == DRM_FORMAT_XRGB8888 );
    REQUIRE( attrs.modifier == k_ulTiled );
    REQUIRE( attrs.plane[0].offset == 128 );
    REQUIRE( attrs.plane[0].stride == 256 );
    close( fd );
}

TEST_CASE( "linux-dmabuf v4 rejects unadvertised DRM_FORMAT_MOD_INVALID", "[wayland_dmabuf]" )
{
    const DrmFormatModifierSet linearOnly = { { DRM_FORMAT_ARGB8888, { DRM_FORMAT_MOD_LINEAR } } };
    constexpr uint64_t k_ulInvalid = DRM_FORMAT_MOD_INVALID;
    int fd = DmabufTest::CreateFile( 64 * 256 );

    SECTION( "v4 rejects create and create_immed" )
    {
        DmabufTest test{ 4, linearOnly };
        auto *params = zwp_linux_dmabuf_v1_create_params( test.dmabuf );
        zwp_linux_buffer_params_v1_add( params, fd, 0, 0, 256, k_ulInvalid >> 32, k_ulInvalid & 0xffffffff );
        zwp_linux_buffer_params_v1_create_immed( params, 64, 64, DRM_FORMAT_ARGB8888, 0 );
        REQUIRE( test.client.ProtocolError() == ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_INVALID_FORMAT );

        DmabufTest test2{ 4, linearOnly };
        auto *params2 = zwp_linux_dmabuf_v1_create_params( test2.dmabuf );
        zwp_linux_buffer_params_v1_add( params2, fd, 0, 0, 256, k_ulInvalid >> 32, k_ulInvalid & 0xffffffff );
        zwp_linux_buffer_params_v1_create( params2, 64, 64, DRM_FORMAT_ARGB8888, 0 );
        REQUIRE( test2.client.ProtocolError() == ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_INVALID_FORMAT );
    }

    SECTION( "v3 keeps accepting implicit modifier for advertised format" )
    {
        DmabufTest test{ 3, linearOnly };
        auto *params = zwp_linux_dmabuf_v1_create_params( test.dmabuf );
        zwp_linux_buffer_params_v1_add( params, fd, 0, 0, 256, k_ulInvalid >> 32, k_ulInvalid & 0xffffffff );
        zwp_linux_buffer_params_v1_create_immed( params, 64, 64, DRM_FORMAT_ARGB8888, 0 );
        REQUIRE( test.client.ProtocolError() == -1 );
    }

    close( fd );
}

TEST_CASE( "linux-dmabuf rejects invalid params and unimportable fds", "[wayland_dmabuf]" )
{
    int fd0 = DmabufTest::CreateFile( 64 * 256 );

    SECTION( "distinct plane files fail create and create_immed" )
    {
        int fd1 = DmabufTest::CreateFile( 64 * 256 );
        DmabufTest test;
        ParamsResult res;
        auto *p = zwp_linux_dmabuf_v1_create_params( test.dmabuf );
        zwp_linux_buffer_params_v1_add( p, fd0, 0, 0, 256, 0, 0 );
        zwp_linux_buffer_params_v1_add( p, fd1, 1, 0, 256, 0, 0 );
        zwp_linux_buffer_params_v1_add_listener( p, &s_ParamsListener, &res );
        zwp_linux_buffer_params_v1_create( p, 64, 64, DRM_FORMAT_XRGB8888, 0 );
        REQUIRE( test.client.Roundtrip() >= 0 );
        REQUIRE( res.failed );

        DmabufTest test2;
        auto *p2 = zwp_linux_dmabuf_v1_create_params( test2.dmabuf );
        zwp_linux_buffer_params_v1_add( p2, fd0, 0, 0, 256, 0, 0 );
        zwp_linux_buffer_params_v1_add( p2, fd1, 1, 0, 256, 0, 0 );
        zwp_linux_buffer_params_v1_create_immed( p2, 64, 64, DRM_FORMAT_XRGB8888, 0 );
        REQUIRE( test2.client.ProtocolError() == ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_INVALID_WL_BUFFER );
        close( fd1 );
    }

    SECTION( "PRIME import failure rejects buffer when drm render fd is linked" )
    {
        int drmFd = open( "/dev/null", O_RDONLY | O_CLOEXEC );
        REQUIRE( drmFd >= 0 );
        DmabufTest test{ 4, {}, drmFd };
        ParamsResult res;
        auto *p = zwp_linux_dmabuf_v1_create_params( test.dmabuf );
        zwp_linux_buffer_params_v1_add( p, fd0, 0, 0, 256, 0, 0 );
        zwp_linux_buffer_params_v1_add_listener( p, &s_ParamsListener, &res );
        zwp_linux_buffer_params_v1_create( p, 64, 64, DRM_FORMAT_XRGB8888, 0 );
        REQUIRE( test.client.Roundtrip() >= 0 );
        REQUIRE( res.failed );

        DmabufTest test2{ 4, {}, drmFd };
        auto *p2 = zwp_linux_dmabuf_v1_create_params( test2.dmabuf );
        zwp_linux_buffer_params_v1_add( p2, fd0, 0, 0, 256, 0, 0 );
        zwp_linux_buffer_params_v1_create_immed( p2, 64, 64, DRM_FORMAT_XRGB8888, 0 );
        REQUIRE( test2.client.ProtocolError() == ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_INVALID_WL_BUFFER );
        close( drmFd );
    }

    SECTION( "unadvertised format, unsupported flag, and out-of-bounds plane fail" )
    {
        DmabufTest test;
        auto *p = zwp_linux_dmabuf_v1_create_params( test.dmabuf );
        zwp_linux_buffer_params_v1_add( p, fd0, 0, 0, 256, 0, 0 );
        zwp_linux_buffer_params_v1_create_immed( p, 64, 64, DRM_FORMAT_RGB565, 0 );
        REQUIRE( test.client.ProtocolError() == ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_INVALID_FORMAT );

        DmabufTest test2;
        auto *p2 = zwp_linux_dmabuf_v1_create_params( test2.dmabuf );
        zwp_linux_buffer_params_v1_add( p2, fd0, 0, 0, 256, 0, 0 );
        zwp_linux_buffer_params_v1_create_immed( p2, 64, 64, DRM_FORMAT_XRGB8888, ZWP_LINUX_BUFFER_PARAMS_V1_FLAGS_Y_INVERT );
        REQUIRE( test2.client.ProtocolError() == ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_INVALID_WL_BUFFER );

        DmabufTest test3;
        auto *p3 = zwp_linux_dmabuf_v1_create_params( test3.dmabuf );
        zwp_linux_buffer_params_v1_add( p3, fd0, 0, 0, 256, 0, 0 );
        zwp_linux_buffer_params_v1_create_immed( p3, 64, 65, DRM_FORMAT_XRGB8888, 0 );
        REQUIRE( test3.client.ProtocolError() == ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_OUT_OF_BOUNDS );
    }

    close( fd0 );
}
