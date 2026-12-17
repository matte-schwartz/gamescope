#include <catch2/catch_test_macros.hpp>

#include "keyboard_group.hpp"

#include <linux/input-event-codes.h>
#include <vector>

namespace
{

xkb_keymap *CompileKeymap( const char *layout )
{
	xkb_context *ctx = xkb_context_new( XKB_CONTEXT_NO_FLAGS );
	REQUIRE( ctx != nullptr );

	xkb_rule_names rules = {};
	rules.layout = layout;
	xkb_keymap *keymap = xkb_keymap_new_from_names( ctx, &rules, XKB_KEYMAP_COMPILE_NO_FLAGS );
	xkb_context_unref( ctx );
	REQUIRE( keymap != nullptr );
	return keymap;
}

} // namespace

TEST_CASE( "CKeyboardGroup notifies key before updating xkb_state and tracks modifiers", "[keyboard_group]" )
{
	struct EventRecord
	{
		uint32_t time_msec;
		uint32_t keycode;
		bool pressed;
		uint32_t mods_depressed_during_cb;
	};

	std::vector<EventRecord> keys;
	std::vector<KeyboardModifiersState> mods;
	std::vector<uint32_t> leds;

	CKeyboardGroup *group_ptr = nullptr;
	CKeyboardGroup group( KeyboardGroupCallbacks{
		.on_key = [&]( uint32_t time_msec, uint32_t keycode, bool pressed )
		{
			uint32_t depressed = xkb_state_serialize_mods( group_ptr->GetXkbState(), XKB_STATE_MODS_DEPRESSED );
			keys.push_back( { time_msec, keycode, pressed, depressed } );
		},
		.on_modifiers = [&]( const KeyboardModifiersState &state )
		{
			mods.push_back( state );
		},
		.on_leds_changed = [&]( uint32_t mask )
		{
			leds.push_back( mask );
		},
	} );
	group_ptr = &group;

	xkb_keymap *us = CompileKeymap( "us" );
	REQUIRE( group.SetKeymap( us ) );
	xkb_keymap_unref( us );

	group.AddDevice( 1 );
	// Left Shift press should deliver on_key before depressed Shift mod becomes active
	group.HandleKey( 1, 10, KEY_LEFTSHIFT, true );
	REQUIRE( keys.size() == 1 );
	CHECK( keys[0].keycode == KEY_LEFTSHIFT );
	CHECK( keys[0].pressed );
	CHECK( keys[0].mods_depressed_during_cb == 0 );
	REQUIRE( mods.size() == 1 );
	CHECK( mods[0].depressed != 0 );

	// Subsequent key sees Shift depressed in xkb_state
	group.HandleKey( 1, 20, KEY_A, true );
	REQUIRE( keys.size() == 2 );
	CHECK( keys[1].mods_depressed_during_cb != 0 );

	// Caps Lock updates locked modifiers and LED mask
	group.HandleKey( 1, 30, KEY_CAPSLOCK, true );
	group.HandleKey( 1, 40, KEY_CAPSLOCK, false );
	CHECK( ( group.GetLedMask() & k_KeyboardLedCapsLock ) != 0 );
	REQUIRE_FALSE( leds.empty() );
	CHECK( ( leds.back() & k_KeyboardLedCapsLock ) != 0 );

	group.HandleKey( 1, 50, KEY_A, false );
	group.HandleKey( 1, 60, KEY_LEFTSHIFT, false );
	CHECK( group.GetModifiers().depressed == 0 );
}

TEST_CASE( "CKeyboardGroup refcounts shared keys across keyboards and releases on remove", "[keyboard_group]" )
{
	std::vector<std::pair<uint32_t, bool>> events;
	CKeyboardGroup group( KeyboardGroupCallbacks{
		.on_key = [&]( uint32_t, uint32_t keycode, bool pressed )
		{
			events.emplace_back( keycode, pressed );
		},
	} );

	xkb_keymap *us = CompileKeymap( "us" );
	REQUIRE( group.SetKeymap( us ) );
	xkb_keymap_unref( us );

	group.AddDevice( 1 );
	group.AddDevice( 2 );

	// Pressing Shift on both keyboards only emits one press, and releasing one keeps it held
	group.HandleKey( 1, 10, KEY_LEFTSHIFT, true );
	group.HandleKey( 2, 11, KEY_LEFTSHIFT, true );
	group.HandleKey( 1, 12, KEY_B, true );
	REQUIRE( events.size() == 2 );
	CHECK( events[0] == std::pair<uint32_t, bool>{ KEY_LEFTSHIFT, true } );
	CHECK( events[1] == std::pair<uint32_t, bool>{ KEY_B, true } );

	// Unplugging keyboard 1 releases KEY_B immediately while KEY_LEFTSHIFT stays held by keyboard 2
	group.RemoveDevice( 1, 20 );
	REQUIRE( events.size() == 3 );
	CHECK( events[2] == std::pair<uint32_t, bool>{ KEY_B, false } );
	CHECK( group.GetModifiers().depressed != 0 );

	group.RemoveDevice( 2, 30 );
	REQUIRE( events.size() == 4 );
	CHECK( events[3] == std::pair<uint32_t, bool>{ KEY_LEFTSHIFT, false } );
	CHECK( group.GetModifiers().depressed == 0 );
}

TEST_CASE( "CKeyboardGroup SetKeymap deduplicates identical maps and updates layout changes", "[keyboard_group]" )
{
	int mod_events = 0;
	CKeyboardGroup group( KeyboardGroupCallbacks{
		.on_modifiers = [&]( const KeyboardModifiersState & ) { mod_events++; },
	} );

	xkb_keymap *us1 = CompileKeymap( "us" );
	xkb_keymap *us2 = CompileKeymap( "us" );
	xkb_keymap *de = CompileKeymap( "de" );

	REQUIRE( group.SetKeymap( us1 ) );
	xkb_state *state_after_first = group.GetXkbState();
	// Identical keymap content does not recreate xkb_state
	REQUIRE( group.SetKeymap( us2 ) );
	CHECK( group.GetXkbState() == state_after_first );

	// Different layout switches xkb_state cleanly
	REQUIRE( group.SetKeymap( de ) );
	CHECK( group.GetXkbState() != state_after_first );
	CHECK( mod_events == 0 );

	xkb_keymap_unref( us1 );
	xkb_keymap_unref( us2 );
	xkb_keymap_unref( de );
}
