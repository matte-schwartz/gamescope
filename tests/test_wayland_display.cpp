#include <catch2/catch_test_macros.hpp>

#include "WaylandServer/WaylandDisplay.h"
#include "WaylandServer/WaylandResource.h"

#include <sys/socket.h>
#include <unistd.h>
#include <wayland-server-protocol.h>

using namespace gamescope::WaylandServer;

// steamcompmgr.cpp defines this for gamescope itself.
LogScope g_WaitableLog( "waitable" );

namespace
{
    class TestCallback final : public WaylandResource
    {
    public:
        static constexpr uint32_t Version = 1;
        static constexpr const struct wl_interface *Interface = &wl_callback_interface;
        // wl_callback has no requests.
        static constexpr void *Implementation = nullptr;

        WL_PROTO_DEFAULT_CONSTRUCTOR();
    };
}

TEST_CASE( "WaylandDisplay runs commands on its thread", "[wayland_display]" )
{
    WaylandDisplay display;
    REQUIRE( !display.IsCommandThread() );

    bool bOnThread = false;
    bool bNested = false;
    display.EmitAndWait( [&]
    {
        bOnThread = display.IsCommandThread();
        // Queued behind this command it would never run.
        display.EmitAndWait( [&] { bNested = true; } );
    } );

    REQUIRE( bOnThread );
    REQUIRE( bNested );

    display.EmitAndWait( [&] { display.Destroy(); } );
}

TEST_CASE( "WaylandDisplay hands its clients and their resources back to it", "[wayland_display]" )
{
    WaylandDisplay display;

    int nFds[2];
    REQUIRE( socketpair( AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, nFds ) == 0 );

    WaylandClient *pClient = nullptr;
    gamescope::Rc<TestCallback> pCallback;
    display.EmitAndWait( [&]
    {
        wl_client *client = wl_client_create( display.GetWlDisplay(), nFds[0] );
        pClient = WaylandClient::FromWlClient( client );
        pCallback = WaylandResource::Create<TestCallback>( client, 1, 0 );
    } );

    REQUIRE( pClient != nullptr );
    REQUIRE( pClient->GetDisplay() == &display );
    REQUIRE( pCallback != nullptr );
    REQUIRE( pCallback->GetDisplay() == &display );
    REQUIRE( pCallback->IsAlive() );

    display.EmitAndWait( [&] { wl_client_destroy( pClient->GetWlClient() ); } );

    REQUIRE( !pCallback->IsAlive() );
    REQUIRE( pCallback->GetDisplay() == &display );

    pCallback = nullptr;
    display.EmitAndWait( [&] { display.Destroy(); } );
    close( nFds[1] );
}
