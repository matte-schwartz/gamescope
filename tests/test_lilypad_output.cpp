#include <catch2/catch_test_macros.hpp>

#include "lilypad_test_display.hpp"

#include <Lilypad/Wayland/Core/wl_output.h>

using namespace lilypad;

namespace
{
    struct OutputEvents
    {
        int geometryCount = 0;
        int modeCount = 0;
        int scaleCount = 0;
        int nameCount = 0;
        int descriptionCount = 0;
        int doneCount = 0;

        int32_t physWidth = 0;
        int32_t physHeight = 0;
        uint32_t modeFlags = 0;
        int32_t width = 0;
        int32_t height = 0;
        int32_t refresh = 0;
        int32_t scale = 0;
        std::string name;
        std::string description;
    };

    const wl_output_listener s_OutputListener =
    {
        .geometry = []( void *data, wl_output *, int32_t, int32_t, int32_t physWidth, int32_t physHeight,
                        int32_t, const char *, const char *, int32_t )
        {
            OutputEvents *events = static_cast<OutputEvents *>( data );
            ++events->geometryCount;
            events->physWidth = physWidth;
            events->physHeight = physHeight;
        },
        .mode = []( void *data, wl_output *, uint32_t flags, int32_t width, int32_t height, int32_t refresh )
        {
            OutputEvents *events = static_cast<OutputEvents *>( data );
            ++events->modeCount;
            events->modeFlags = flags;
            events->width = width;
            events->height = height;
            events->refresh = refresh;
        },
        .done = []( void *data, wl_output * )
        {
            ++static_cast<OutputEvents *>( data )->doneCount;
        },
        .scale = []( void *data, wl_output *, int32_t factor )
        {
            OutputEvents *events = static_cast<OutputEvents *>( data );
            ++events->scaleCount;
            events->scale = factor;
        },
        .name = []( void *data, wl_output *, const char *name )
        {
            OutputEvents *events = static_cast<OutputEvents *>( data );
            ++events->nameCount;
            events->name = name;
        },
        .description = []( void *data, wl_output *, const char *description )
        {
            OutputEvents *events = static_cast<OutputEvents *>( data );
            ++events->descriptionCount;
            events->description = description;
        },
    };
}

TEST_CASE( "wl_output sends versioned initial events and coalesces updates", "[wayland_output]" )
{
    WaylandTestDisplay server;
    std::unique_ptr<WaylandOutput> output;
    server.Run( [&]
    {
        output = std::make_unique<WaylandOutput>(
            &server.display,
            "HDMI-A-1",
            WaylandOutputMode{ 1920, 1080, 60000 } );
        output->SetInfo( "Primary Panel", 520, 290 );
    } );

    WaylandTestClient v4Client{ server };
    wl_output *v4Proxy = v4Client.Bind<wl_output>( &wl_output_interface, 4 );
    OutputEvents v4;
    wl_output_add_listener( v4Proxy, &s_OutputListener, &v4 );
    REQUIRE( v4Client.Roundtrip() >= 0 );

    REQUIRE( v4.geometryCount == 1 );
    REQUIRE( v4.physWidth == 520 );
    REQUIRE( v4.physHeight == 290 );
    REQUIRE( v4.modeCount == 1 );
    REQUIRE( v4.modeFlags == WL_OUTPUT_MODE_CURRENT );
    REQUIRE( v4.width == 1920 );
    REQUIRE( v4.height == 1080 );
    REQUIRE( v4.refresh == 60000 );
    REQUIRE( v4.scaleCount == 1 );
    REQUIRE( v4.scale == 1 );
    REQUIRE( v4.nameCount == 1 );
    REQUIRE( v4.name == "HDMI-A-1" );
    REQUIRE( v4.descriptionCount == 1 );
    REQUIRE( v4.description == "Primary Panel" );
    REQUIRE( v4.doneCount == 1 );

    WaylandTestClient v1Client{ server };
    wl_output *v1Proxy = v1Client.Bind<wl_output>( &wl_output_interface, 1 );
    OutputEvents v1;
    wl_output_add_listener( v1Proxy, &s_OutputListener, &v1 );
    REQUIRE( v1Client.Roundtrip() >= 0 );
    REQUIRE( v1.geometryCount == 1 );
    REQUIRE( v1.modeCount == 1 );
    REQUIRE( v1.scaleCount == 0 );
    REQUIRE( v1.nameCount == 0 );
    REQUIRE( v1.descriptionCount == 0 );
    REQUIRE( v1.doneCount == 0 );

    server.Run( [&]
    {
        output->SetMode( WaylandOutputMode{ 1920, 1080, 60000 } );
        output->SetMode( WaylandOutputMode{ 2560, 1440, 120000 } );
        output->SetInfo( "Primary Panel", 520, 290 );
        output->SetInfo( "Desk Display", 600, 340 );
    } );
    REQUIRE( v4Client.Roundtrip() >= 0 );
    REQUIRE( v1Client.Roundtrip() >= 0 );
    REQUIRE( v4.modeCount == 2 );
    REQUIRE( v4.width == 2560 );
    REQUIRE( v4.height == 1440 );
    REQUIRE( v4.refresh == 120000 );
    REQUIRE( v4.geometryCount == 2 );
    REQUIRE( v4.physWidth == 600 );
    REQUIRE( v4.physHeight == 340 );
    REQUIRE( v4.descriptionCount == 2 );
    REQUIRE( v4.description == "Desk Display" );
    REQUIRE( v4.doneCount == 3 );
    REQUIRE( v1.modeCount == 2 );
    REQUIRE( v1.descriptionCount == 0 );
    REQUIRE( v1.doneCount == 0 );

    wl_output_release( v4Proxy );
    REQUIRE( v4Client.Roundtrip() >= 0 );

    server.Run( [&] { output->SetMode( WaylandOutputMode{ 1920, 1200, 90000 } ); } );
    REQUIRE( v1Client.Roundtrip() >= 0 );
    REQUIRE( v1.width == 1920 );

    wl_output_destroy( v1Proxy );
    REQUIRE( v1Client.Roundtrip() >= 0 );
    server.Run( [&] { output.reset(); } );
}

TEST_CASE( "wl_output handles WaylandOutput destruction while bound", "[wayland_output]" )
{
    WaylandTestDisplay server;
    std::unique_ptr<WaylandOutput> output;
    server.Run( [&]
    {
        output = std::make_unique<WaylandOutput>(
            &server.display,
            "eDP-1",
            WaylandOutputMode{ 1280, 800, 90000 } );
    } );

    WaylandTestClient client{ server };
    wl_output *proxy = client.Bind<wl_output>( &wl_output_interface, 4 );
    OutputEvents events;
    wl_output_add_listener( proxy, &s_OutputListener, &events );
    REQUIRE( client.Roundtrip() >= 0 );

    Rc<WlOutput> serverObj = client.ServerObject<WlOutput>( proxy );
    WaylandOutput *ptrBefore = nullptr;
    WaylandOutput *ptrAfter = nullptr;
    server.Run( [&]
    {
        ptrBefore = serverObj->GetOutput();
        output.reset();
        ptrAfter = serverObj->GetOutput();
        serverObj = nullptr;
    } );
    REQUIRE( ptrBefore != nullptr );
    REQUIRE( ptrAfter == nullptr );

    wl_output_release( proxy );
    REQUIRE( client.Roundtrip() >= 0 );
}
