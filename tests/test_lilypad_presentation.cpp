#include <catch2/catch_test_macros.hpp>

#include "lilypad_test_display.hpp"

#include <Lilypad/Wayland/Core/wl_compositor.h>
#include <Lilypad/Wayland/Core/wl_subcompositor.h>
#include <Lilypad/Wayland/WP/wp_presentation.h>

#include "presentation-time-client-protocol.h"

using namespace lilypad;

namespace
{
    struct FeedbackState
    {
        bool presented = false;
        bool discarded = false;
        uint64_t tvSec = 0;
    };

    const wp_presentation_feedback_listener s_FeedbackListener =
    {
        .sync_output = []( void *, struct wp_presentation_feedback *, wl_output * ) {},
        .presented = []( void *data, struct wp_presentation_feedback *, uint32_t hi, uint32_t lo, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t )
        {
            auto *s = static_cast<FeedbackState *>( data );
            s->presented = true;
            s->tvSec = ( uint64_t( hi ) << 32 ) | lo;
        },
        .discarded = []( void *data, struct wp_presentation_feedback * ) { static_cast<FeedbackState *>( data )->discarded = true; },
    };

    struct PresentationTest
    {
        WaylandTestDisplay server;
        Rc<WaylandGlobal> compGlobal, subGlobal, presGlobal;
        WaylandTestClient client{ server };
        wl_compositor *compositor = nullptr;
        wl_subcompositor *subcompositor = nullptr;
        wp_presentation *presentation = nullptr;
        uint32_t clockId = 0xffffffffu;

        PresentationTest()
        {
            server.Run( [this]
            {
                compGlobal = WaylandGlobal::Create<WlCompositor>( server.display.GetWlDisplay() );
                subGlobal = WaylandGlobal::Create<WlSubcompositor>( server.display.GetWlDisplay() );
                presGlobal = WaylandGlobal::Create<WpPresentation>( server.display.GetWlDisplay() );
            } );
            compositor = client.Bind<wl_compositor>( &wl_compositor_interface, WlCompositor::Version );
            subcompositor = client.Bind<wl_subcompositor>( &wl_subcompositor_interface, WlSubcompositor::Version );
            presentation = client.Bind<wp_presentation>( &wp_presentation_interface, WpPresentation::Version );
            static const wp_presentation_listener s_Listener =
            {
                .clock_id = []( void *d, wp_presentation *, uint32_t id ) { *static_cast<uint32_t *>( d ) = id; },
            };
            wp_presentation_add_listener( presentation, &s_Listener, &clockId );
            REQUIRE( client.Roundtrip() >= 0 );
        }

        ~PresentationTest()
        {
            server.Run( [this] { compGlobal = nullptr; subGlobal = nullptr; presGlobal = nullptr; } );
        }
    };
}

TEST_CASE( "wp_presentation delivers presented/discarded once and discards on destroy", "[wayland_presentation]" )
{
    PresentationTest test;
    REQUIRE( test.clockId == uint32_t( CLOCK_MONOTONIC ) );

    wl_surface *surface = wl_compositor_create_surface( test.compositor );
    Rc<WlSurface> surfObj = test.client.ServerObject<WlSurface>( surface );
    FeedbackState s1, s2;
    wp_presentation_feedback_add_listener( wp_presentation_feedback( test.presentation, surface ), &s_FeedbackListener, &s1 );
    wl_surface_commit( surface );
    wp_presentation_feedback_add_listener( wp_presentation_feedback( test.presentation, surface ), &s_FeedbackListener, &s2 );
    wl_surface_commit( surface );
    REQUIRE( test.client.Roundtrip() >= 0 );

    std::vector<Rc<WpPresentationFeedback>> fbs;
    test.server.Run( [&]
    {
        fbs = surfObj->TakePresentationFeedbacks();
        fbs[0]->SendPresented( 0x100000042ull, 10, 16, 7, WP_PRESENTATION_FEEDBACK_KIND_VSYNC );
        fbs[0]->SendDiscarded();
        fbs[1]->SendDiscarded();
        fbs.clear();
        surfObj = nullptr;
    } );
    REQUIRE( test.client.Roundtrip() >= 0 );
    REQUIRE( s1.presented );
    REQUIRE( !s1.discarded );
    REQUIRE( s1.tvSec == 0x100000042ull );
    REQUIRE( s2.discarded );

    FeedbackState pending;
    wp_presentation_feedback_add_listener( wp_presentation_feedback( test.presentation, surface ), &s_FeedbackListener, &pending );
    wl_surface_destroy( surface );
    REQUIRE( test.client.Roundtrip() >= 0 );
    REQUIRE( pending.discarded );
}

TEST_CASE( "synchronized wl_subsurface carries wp_presentation_feedback with cached commits", "[wayland_presentation]" )
{
    PresentationTest test;
    wl_surface *parent = wl_compositor_create_surface( test.compositor );
    wl_surface *child = wl_compositor_create_surface( test.compositor );
    wl_subsurface *sub = wl_subcompositor_get_subsurface( test.subcompositor, child, parent );
    Rc<WlSurface> childObj = test.client.ServerObject<WlSurface>( child );

    FeedbackState state;
    wp_presentation_feedback_add_listener( wp_presentation_feedback( test.presentation, child ), &s_FeedbackListener, &state );
    wl_surface_commit( child );
    REQUIRE( test.client.Roundtrip() >= 0 );

    std::vector<Rc<WpPresentationFeedback>> taken;
    test.server.Run( [&] { taken = childObj->TakePresentationFeedbacks(); } );
    REQUIRE( taken.empty() );

    wl_surface_commit( parent );
    REQUIRE( test.client.Roundtrip() >= 0 );
    size_t takenCount = 0;
    test.server.Run( [&]
    {
        taken = childObj->TakePresentationFeedbacks();
        takenCount = taken.size();
        if ( takenCount == 1 )
            taken[0]->SendPresented( 10, 20, 30, 40, 0 );
        taken.clear();
    } );
    REQUIRE( takenCount == 1 );
    REQUIRE( test.client.Roundtrip() >= 0 );
    REQUIRE( state.presented );

    FeedbackState cached;
    wp_presentation_feedback_add_listener( wp_presentation_feedback( test.presentation, child ), &s_FeedbackListener, &cached );
    wl_surface_commit( child );
    REQUIRE( test.client.Roundtrip() >= 0 );
    wl_surface_destroy( parent );
    REQUIRE( test.client.Roundtrip() >= 0 );
    REQUIRE( !cached.discarded );

    size_t appliedCount = 0;
    test.server.Run( [&]
    {
        taken = childObj->TakePresentationFeedbacks();
        appliedCount = taken.size();
        for ( const Rc<WpPresentationFeedback> &fb : taken )
            fb->SendDiscarded();
        taken.clear();
    } );
    REQUIRE( appliedCount == 1 );
    REQUIRE( test.client.Roundtrip() >= 0 );
    REQUIRE( cached.discarded );

    wl_subsurface_destroy( sub );
    wl_surface_destroy( child );
    test.server.Run( [&] { childObj = nullptr; } );
}
