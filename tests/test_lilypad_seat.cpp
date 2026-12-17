#include <catch2/catch_test_macros.hpp>

#include "lilypad_test_display.hpp"

#include <Lilypad/Wayland/Core/wl_compositor.h>
#include <Lilypad/Wayland/Core/wl_seat.h>
#include <Lilypad/Wayland/Core/wl_subcompositor.h>

#include <cstdarg>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <string>

using namespace lilypad;

namespace
{
    using EventLog = std::vector<std::string>;

    [[gnu::format( printf, 2, 3 )]]
    void Log( void *data, const char *format, ... )
    {
        char buf[128];
        va_list args;
        va_start( args, format );
        vsnprintf( buf, sizeof( buf ), format, args );
        va_end( args );
        static_cast<EventLog *>( data )->emplace_back( buf );
    }

    const wl_pointer_listener s_PointerListener =
    {
        .enter = []( void *d, wl_pointer *, uint32_t, wl_surface *s, wl_fixed_t x, wl_fixed_t y )
        {
            Log( d, "enter %s %g %g", s ? "surface" : "null", wl_fixed_to_double( x ), wl_fixed_to_double( y ) );
        },
        .leave = []( void *d, wl_pointer *, uint32_t, wl_surface * ) { Log( d, "leave" ); },
        .motion = []( void *d, wl_pointer *, uint32_t t, wl_fixed_t x, wl_fixed_t y )
        {
            Log( d, "motion %u %g %g", t, wl_fixed_to_double( x ), wl_fixed_to_double( y ) );
        },
        .button = []( void *d, wl_pointer *, uint32_t, uint32_t t, uint32_t b, uint32_t st ) { Log( d, "button %u %u %u", t, b, st ); },
        .axis = []( void *d, wl_pointer *, uint32_t, uint32_t a, wl_fixed_t v ) { Log( d, "axis %u %g", a, wl_fixed_to_double( v ) ); },
        .frame = []( void *d, wl_pointer * ) { Log( d, "frame" ); },
        .axis_source = []( void *, wl_pointer *, uint32_t ) {},
        .axis_stop = []( void *, wl_pointer *, uint32_t, uint32_t ) {},
        .axis_discrete = []( void *d, wl_pointer *, uint32_t a, int32_t disc ) { Log( d, "discrete %u %d", a, disc ); },
        .axis_value120 = []( void *d, wl_pointer *, uint32_t a, int32_t v ) { Log( d, "v120 %u %d", a, v ); },
        .axis_relative_direction = []( void *, wl_pointer *, uint32_t, uint32_t ) {},
    };

    const wl_pointer_listener s_EnterSerialListener =
    {
        .enter = []( void *d, wl_pointer *, uint32_t serial, wl_surface *, wl_fixed_t, wl_fixed_t ) { *static_cast<uint32_t *>( d ) = serial; },
        .leave = []( void *, wl_pointer *, uint32_t, wl_surface * ) {},
        .motion = []( void *, wl_pointer *, uint32_t, wl_fixed_t, wl_fixed_t ) {},
        .button = []( void *, wl_pointer *, uint32_t, uint32_t, uint32_t, uint32_t ) {},
        .axis = []( void *, wl_pointer *, uint32_t, uint32_t, wl_fixed_t ) {},
        .frame = []( void *, wl_pointer * ) {},
        .axis_source = []( void *, wl_pointer *, uint32_t ) {},
        .axis_stop = []( void *, wl_pointer *, uint32_t, uint32_t ) {},
        .axis_discrete = []( void *, wl_pointer *, uint32_t, int32_t ) {},
        .axis_value120 = []( void *, wl_pointer *, uint32_t, int32_t ) {},
        .axis_relative_direction = []( void *, wl_pointer *, uint32_t, uint32_t ) {},
    };

    const wl_keyboard_listener s_KeyboardListener =
    {
        .keymap = []( void *d, wl_keyboard *, uint32_t format, int32_t fd, uint32_t size )
        {
            if ( format == WL_KEYBOARD_KEYMAP_FORMAT_NO_KEYMAP )
            {
                Log( d, "keymap none" );
                close( fd );
                return;
            }

            void *shared = mmap( nullptr, size, PROT_READ, MAP_SHARED, fd, 0 );
            bool shareable = shared != MAP_FAILED;
            if ( shareable )
                munmap( shared, size );
            bool writable = mmap( nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0 ) != MAP_FAILED || write( fd, "x", 1 ) == 1;
            Log( d, "keymap %s%s", shareable ? "ok" : "unshareable", writable ? " writable" : "" );
            close( fd );
        },
        .enter = []( void *d, wl_keyboard *, uint32_t, wl_surface *, wl_array *keys )
        {
            std::string held;
            auto *begin = static_cast<const uint32_t *>( keys->data );
            for ( size_t i = 0; i < keys->size / sizeof( uint32_t ); ++i )
                held += " " + std::to_string( begin[i] );
            Log( d, "enter [%s ]", held.c_str() );
        },
        .leave = []( void *d, wl_keyboard *, uint32_t, wl_surface * ) { Log( d, "leave" ); },
        .key = []( void *d, wl_keyboard *, uint32_t, uint32_t, uint32_t k, uint32_t st ) { Log( d, "key %u %u", k, st ); },
        .modifiers = []( void *d, wl_keyboard *, uint32_t, uint32_t dep, uint32_t lat, uint32_t lock, uint32_t grp )
        {
            Log( d, "mods %u %u %u %u", dep, lat, lock, grp );
        },
        .repeat_info = []( void *, wl_keyboard *, int32_t, int32_t ) {},
    };

    const wl_touch_listener s_TouchListener =
    {
        .down = []( void *d, wl_touch *, uint32_t, uint32_t, wl_surface *, int32_t id, wl_fixed_t, wl_fixed_t ) { Log( d, "down %d", id ); },
        .up = []( void *d, wl_touch *, uint32_t, uint32_t, int32_t id ) { Log( d, "up %d", id ); },
        .motion = []( void *d, wl_touch *, uint32_t, int32_t id, wl_fixed_t, wl_fixed_t ) { Log( d, "motion %d", id ); },
        .frame = []( void *d, wl_touch * ) { Log( d, "frame" ); },
        .cancel = []( void *, wl_touch * ) {},
        .shape = []( void *, wl_touch *, int32_t, wl_fixed_t, wl_fixed_t ) {},
        .orientation = []( void *, wl_touch *, int32_t, wl_fixed_t ) {},
    };

    xkb_keymap *MakeKeymap( const char *name )
    {
        char text[1024];
        snprintf( text, sizeof( text ),
            "xkb_keymap {\n"
            "xkb_keycodes \"test\" { minimum = 8; maximum = 255; <A> = 38; <LFSH> = 50; };\n"
            "xkb_types \"test\" { virtual_modifiers NumLock; type \"ONE_LEVEL\" { modifiers = none; map[None] = Level1; level_name[Level1] = \"Any\"; }; };\n"
            "xkb_compatibility \"test\" { interpret Shift_L { action = SetMods(modifiers=Shift); }; };\n"
            "xkb_symbols \"%s\" { key <A> { [ a ] }; key <LFSH> { [ Shift_L ] }; modifier_map Shift { <LFSH> }; };\n"
            "};\n", name );
        xkb_context *ctx = xkb_context_new( XKB_CONTEXT_NO_FLAGS );
        xkb_keymap *km = xkb_keymap_new_from_string( ctx, text, XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS );
        xkb_context_unref( ctx );
        return km;
    }

    struct SeatTest
    {
        WaylandTestDisplay server;
        std::unique_ptr<Seat> seat;
        Rc<WaylandGlobal> compositor;

        SeatTest()
        {
            server.Run( [this]
            {
                compositor = WaylandGlobal::Create<WlCompositor>( server.display.GetWlDisplay() );
                seat = std::make_unique<Seat>( &server.display, "seat0" );
            } );
        }

        ~SeatTest()
        {
            server.Run( [this]
            {
                seat = nullptr;
                compositor = nullptr;
            } );
        }
    };

    struct SeatTestClient
    {
        WaylandTestClient client;
        wl_compositor *compositor = nullptr;
        wl_seat *seat = nullptr;
        wl_surface *surface = nullptr;
        Rc<WlSurface> serverSurface;
        wl_pointer *pointer = nullptr;
        wl_keyboard *keyboard = nullptr;
        wl_touch *touch = nullptr;
        EventLog pointerEvents, keyboardEvents, touchEvents;

        SeatTestClient( SeatTest &test, uint32_t seatVersion = WlSeat::Version, bool withPointer = true )
            : client{ test.server }
        {
            compositor = client.Bind<wl_compositor>( &wl_compositor_interface, WlCompositor::Version );
            seat = client.Bind<wl_seat>( &wl_seat_interface, seatVersion );
            surface = wl_compositor_create_surface( compositor );
            serverSurface = client.ServerObject<WlSurface>( surface );
            if ( withPointer )
            {
                pointer = wl_seat_get_pointer( seat );
                wl_pointer_add_listener( pointer, &s_PointerListener, &pointerEvents );
                REQUIRE( client.Roundtrip() >= 0 );
            }
        }

        void AddKeyboard()
        {
            keyboard = wl_seat_get_keyboard( seat );
            wl_keyboard_add_listener( keyboard, &s_KeyboardListener, &keyboardEvents );
            REQUIRE( client.Roundtrip() >= 0 );
        }

        void AddTouch()
        {
            touch = wl_seat_get_touch( seat );
            wl_touch_add_listener( touch, &s_TouchListener, &touchEvents );
            REQUIRE( client.Roundtrip() >= 0 );
        }
    };
}

TEST_CASE( "Seat pointer routing, button refcounting, and scroll versions", "[wayland_seat]" )
{
    SeatTest test;
    SeatTestClient v9{ test, 9 };
    SeatTestClient v7{ test, 7 };
    SeatTestClient v4{ test, 4 };

    test.server.Run( [&]
    {
        test.seat->PointerEnter( v9.serverSurface.get(), 1.5, 2.5 );
        test.seat->PointerMotion( 10, 4.0, 5.0 );
        // Same button pressed twice emits one press and one release.
        test.seat->PointerButton( 11, BTN_LEFT, true );
        test.seat->PointerButton( 12, BTN_LEFT, true );
        test.seat->PointerButton( 13, BTN_LEFT, false );
        test.seat->PointerButton( 14, BTN_LEFT, false );
        test.seat->PointerAxis( 15, WL_POINTER_AXIS_VERTICAL_SCROLL, 7.5, 60, WL_POINTER_AXIS_SOURCE_WHEEL, WL_POINTER_AXIS_RELATIVE_DIRECTION_IDENTICAL );
        test.seat->PointerFrame();
    } );
    REQUIRE( v9.client.Roundtrip() >= 0 );
    REQUIRE( std::ranges::contains( v9.pointerEvents, "enter surface 1.5 2.5" ) );
    REQUIRE( std::ranges::contains( v9.pointerEvents, "motion 10 4 5" ) );
    REQUIRE( std::ranges::count( v9.pointerEvents, "button 11 272 1" ) == 1 );
    REQUIRE( std::ranges::count( v9.pointerEvents, "button 14 272 0" ) == 1 );
    REQUIRE( std::ranges::count_if( v9.pointerEvents, []( const std::string &e ) { return e.starts_with( "button " ); } ) == 2 );
    REQUIRE( std::ranges::contains( v9.pointerEvents, "v120 0 60" ) );
    REQUIRE( std::ranges::contains( v9.pointerEvents, "frame" ) );

    // Version 7 accumulates fractional wheel ticks into whole discrete steps.
    test.server.Run( [&]
    {
        test.seat->PointerEnter( v7.serverSurface.get(), 0, 0 );
        test.seat->PointerAxis( 1, WL_POINTER_AXIS_VERTICAL_SCROLL, 7.5, 60, WL_POINTER_AXIS_SOURCE_WHEEL, WL_POINTER_AXIS_RELATIVE_DIRECTION_IDENTICAL );
        test.seat->PointerAxis( 2, WL_POINTER_AXIS_VERTICAL_SCROLL, 7.5, 60, WL_POINTER_AXIS_SOURCE_WHEEL, WL_POINTER_AXIS_RELATIVE_DIRECTION_IDENTICAL );
        test.seat->PointerFrame();
    } );
    REQUIRE( v7.client.Roundtrip() >= 0 );
    REQUIRE( std::ranges::contains( v7.pointerEvents, "discrete 0 1" ) );
    REQUIRE( std::ranges::contains( v7.pointerEvents, "axis 0 15" ) );

    // Version 4 gets no frame events.
    test.server.Run( [&]
    {
        test.seat->PointerEnter( v4.serverSurface.get(), 0, 0 );
        test.seat->PointerFrame();
    } );
    REQUIRE( v4.client.Roundtrip() >= 0 );
    REQUIRE( !std::ranges::contains( v4.pointerEvents, "frame" ) );

    // Destroying the focused surface clears pointer focus.
    wl_surface_destroy( v4.surface );
    REQUIRE( v4.client.Roundtrip() >= 0 );
    WlSurface *focus = nullptr;
    test.server.Run( [&] { focus = test.seat->GetPointerFocus(); } );
    REQUIRE( focus == nullptr );
}

TEST_CASE( "SeatKeyboard keymap, modifiers, and held keys", "[wayland_seat]" )
{
    SeatTest test;
    SeatKeyboard keyboard;
    SeatTestClient a{ test, WlSeat::Version, false };
    a.AddKeyboard();

    xkb_keymap *km1 = MakeKeymap( "one" );
    xkb_keymap *km2 = MakeKeymap( "two" );
    REQUIRE( keyboard.SetKeymap( km1 ) );
    REQUIRE( keyboard.SetKeyPressed( KEY_LEFTSHIFT, true ) );
    keyboard.SetModifiers( KeyboardModifiers{ .locked = 2, .group = 0 } );

    test.server.Run( [&]
    {
        test.seat->SetKeyboard( &keyboard );
        test.seat->KeyboardEnter( a.serverSurface.get() );
    } );
    REQUIRE( a.client.Roundtrip() >= 0 );
    REQUIRE( std::ranges::contains( a.keyboardEvents, "keymap ok" ) );
    REQUIRE( std::ranges::contains( a.keyboardEvents, "enter [ " + std::to_string( KEY_LEFTSHIFT ) + " ]" ) );

    // Replacing keymap while a key is held preserves modifiers and skips duplicate identical keymaps.
    a.keyboardEvents.clear();
    bool setKm1 = false;
    bool setKm2 = false;
    test.server.Run( [&]
    {
        setKm1 = keyboard.SetKeymap( km1 );
        setKm2 = keyboard.SetKeymap( km2 );
    } );
    REQUIRE( setKm1 );
    REQUIRE( setKm2 );
    REQUIRE( a.client.Roundtrip() >= 0 );
    REQUIRE( std::ranges::count( a.keyboardEvents, "keymap ok" ) == 1 );
    REQUIRE( keyboard.GetModifiers().depressed == 0 );
    REQUIRE( keyboard.GetModifiers().locked == 2 );

    // KeyboardKey updates held-key array seen by subsequent wl_keyboard.enter without leaving depressed stuck.
    a.keyboardEvents.clear();
    test.server.Run( [&]
    {
        test.seat->KeyboardKey( 1, KEY_A, true );
        test.seat->KeyboardKey( 2, KEY_LEFTSHIFT, false );
        test.seat->KeyboardClearFocus();
        test.seat->KeyboardEnter( a.serverSurface.get() );
    } );
    REQUIRE( a.client.Roundtrip() >= 0 );
    REQUIRE( std::ranges::contains( a.keyboardEvents, "enter [ " + std::to_string( KEY_A ) + " ]" ) );
    REQUIRE( keyboard.GetModifiers().depressed == 0 );
    REQUIRE( keyboard.GetModifiers().locked == 2 );

    xkb_keymap_unref( km2 );
    xkb_keymap_unref( km1 );
}

TEST_CASE( "Seat routes touch per client and survives surface destroy until TouchUp", "[wayland_seat]" )
{
    SeatTest test;
    SeatTestClient a{ test, WlSeat::Version, false };
    SeatTestClient b{ test, WlSeat::Version, false };
    a.AddTouch();
    b.AddTouch();

    test.server.Run( [&]
    {
        test.seat->TouchDown( a.serverSurface.get(), 1, 0, 5, 5 );
        test.seat->TouchFrame();
    } );
    REQUIRE( a.client.Roundtrip() >= 0 );
    REQUIRE( b.client.Roundtrip() >= 0 );
    REQUIRE( std::ranges::contains( a.touchEvents, "down 0" ) );
    REQUIRE( b.touchEvents.empty() );

    wl_surface_destroy( a.surface );
    REQUIRE( a.client.Roundtrip() >= 0 );
    test.server.Run( [&]
    {
        test.seat->TouchMotion( 2, 0, 8, 8 );
        test.seat->TouchUp( 3, 0 );
        test.seat->TouchFrame();
    } );
    REQUIRE( a.client.Roundtrip() >= 0 );
    REQUIRE( std::ranges::contains( a.touchEvents, "up 0" ) );
}

TEST_CASE( "Seat SerialRing validation", "[wayland_seat]" )
{
    SeatTest test;
    SeatTestClient a{ test };
    SeatTestClient b{ test };
    a.AddKeyboard();
    b.AddKeyboard();

    bool aValidBtn = false, bValidBtn = false, bogusRejected = false;
    bool evictedAccepted = false, gapRejected = false;
    test.server.Run( [&]
    {
        test.seat->PointerEnter( a.serverSurface.get(), 0, 0 );
        uint32_t btnSerial = test.seat->PointerButton( 1, BTN_LEFT, true );
        aValidBtn = test.seat->ValidateEventSerial( a.client.serverClient, btnSerial );
        bValidBtn = test.seat->ValidateEventSerial( b.client.serverClient, btnSerial );
        bogusRejected = !test.seat->ValidateEventSerial( a.client.serverClient, 0 ) &&
                        !test.seat->ValidateEventSerial( a.client.serverClient, btnSerial + 50000 );

        test.seat->KeyboardEnter( a.serverSurface.get() );
        uint32_t oldSerial = wl_display_get_serial( test.server.display.GetWlDisplay() );
        uint32_t recentGapSerial = 0;
        for ( int i = 0; i < 130; ++i )
        {
            test.seat->KeyboardEnter( b.serverSurface.get() );
            recentGapSerial = wl_display_get_serial( test.server.display.GetWlDisplay() );
            test.seat->KeyboardEnter( a.serverSurface.get() );
        }
        evictedAccepted = test.seat->ValidateEventSerial( a.client.serverClient, oldSerial );
        gapRejected = !test.seat->ValidateEventSerial( a.client.serverClient, recentGapSerial );
    } );
    REQUIRE( aValidBtn );
    REQUIRE( !bValidBtn );
    REQUIRE( bogusRejected );
    REQUIRE( evictedAccepted );
    REQUIRE( gapRejected );
}

TEST_CASE( "wl_pointer set_cursor enforces cursor role and accepts client enter serial across pointers", "[wayland_seat]" )
{
    SeatTest test;
    Rc<WaylandGlobal> subGlobal;
    test.server.Run( [&] { subGlobal = WaylandGlobal::Create<WlSubcompositor>( test.server.display.GetWlDisplay() ); } );

    SECTION( "reuse succeeds, invalid serial does not poison role, and cross-pointer serial works" )
    {
        SeatTestClient a{ test, WlSeat::Version, false };
        uint32_t serial1 = 0, serial2 = 0;
        a.pointer = wl_seat_get_pointer( a.seat );
        wl_pointer_add_listener( a.pointer, &s_EnterSerialListener, &serial1 );
        wl_subcompositor *subcomp = a.client.Bind<wl_subcompositor>( &wl_subcompositor_interface, 1 );
        wl_surface *cursor = wl_compositor_create_surface( a.compositor );
        wl_surface *unused = wl_compositor_create_surface( a.compositor );

        int requests = 0;
        test.server.Run( [&]
        {
            test.seat->SetCursorRequestHandler( [&]( const SeatCursorRequest & ) { ++requests; } );
            test.seat->PointerEnter( a.serverSurface.get(), 0, 0 );
        } );
        REQUIRE( a.client.Roundtrip() >= 0 );

        wl_pointer_set_cursor( a.pointer, 99999, unused, 0, 0 );
        wl_pointer_set_cursor( a.pointer, serial1, cursor, 2, 3 );
        wl_pointer_set_cursor( a.pointer, serial1, cursor, 4, 5 );
        REQUIRE( a.client.Roundtrip() >= 0 );
        REQUIRE( requests == 2 );

        // Invalid serial did not consume unused's role.
        wl_subsurface *sub = wl_subcompositor_get_subsurface( subcomp, unused, a.surface );
        REQUIRE( a.client.Roundtrip() >= 0 );
        wl_subsurface_destroy( sub );

        // A second wl_pointer's enter serial is accepted on the first pointer.
        wl_pointer *ptr2 = wl_seat_get_pointer( a.seat );
        wl_pointer_add_listener( ptr2, &s_EnterSerialListener, &serial2 );
        REQUIRE( a.client.Roundtrip() >= 0 );
        REQUIRE( serial2 != 0 );
        wl_pointer_set_cursor( a.pointer, serial2, cursor, 1, 2 );
        REQUIRE( a.client.Roundtrip() >= 0 );
        REQUIRE( requests == 3 );

        wl_pointer_destroy( ptr2 );
        wl_surface_destroy( unused );
        wl_surface_destroy( cursor );
        wl_subcompositor_destroy( subcomp );
    }

    SECTION( "set_cursor rejects surface with another role" )
    {
        SeatTestClient a{ test, WlSeat::Version, false };
        uint32_t enterSerial = 0;
        a.pointer = wl_seat_get_pointer( a.seat );
        wl_pointer_add_listener( a.pointer, &s_EnterSerialListener, &enterSerial );
        wl_subcompositor *subcomp = a.client.Bind<wl_subcompositor>( &wl_subcompositor_interface, 1 );
        wl_surface *child = wl_compositor_create_surface( a.compositor );
        wl_subcompositor_get_subsurface( subcomp, child, a.surface );
        test.server.Run( [&] { test.seat->PointerEnter( a.serverSurface.get(), 0, 0 ); } );
        REQUIRE( a.client.Roundtrip() >= 0 );

        wl_pointer_set_cursor( a.pointer, enterSerial, child, 0, 0 );
        REQUIRE( a.client.ProtocolError() == WL_POINTER_ERROR_ROLE );
        wl_subcompositor_destroy( subcomp );
    }

    test.server.Run( [&] { subGlobal = nullptr; } );
}
