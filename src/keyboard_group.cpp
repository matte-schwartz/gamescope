#include "keyboard_group.hpp"

#include <cstdlib>
#include <vector>

namespace
{

constexpr const char *k_szLedNames[3] = {
	XKB_LED_NAME_NUM,
	XKB_LED_NAME_CAPS,
	XKB_LED_NAME_SCROLL,
};

} // namespace

CKeyboardGroup::CKeyboardGroup( KeyboardGroupCallbacks callbacks )
	: m_Callbacks( std::move( callbacks ) )
{
}

CKeyboardGroup::~CKeyboardGroup()
{
	if ( m_pState )
	{
		xkb_state_unref( m_pState );
		m_pState = nullptr;
	}
	if ( m_pKeymap )
	{
		xkb_keymap_unref( m_pKeymap );
		m_pKeymap = nullptr;
	}
}

bool CKeyboardGroup::SetKeymap( xkb_keymap *pKeymap )
{
	if ( !pKeymap )
		return false;

	char *keymap_str = xkb_keymap_get_as_string( pKeymap, XKB_KEYMAP_FORMAT_TEXT_V1 );
	if ( !keymap_str )
		return false;

	std::string new_keymap_str( keymap_str );
	free( keymap_str );

	if ( m_pKeymap && m_pState && m_strKeymap == new_keymap_str )
		return true;

	xkb_state *new_state = xkb_state_new( pKeymap );
	if ( !new_state )
		return false;

	if ( m_pState )
		xkb_state_unref( m_pState );
	if ( m_pKeymap )
		xkb_keymap_unref( m_pKeymap );

	m_pKeymap = xkb_keymap_ref( pKeymap );
	m_pState = new_state;
	m_strKeymap = std::move( new_keymap_str );

	for ( size_t i = 0; i < m_LedIndexes.size(); ++i )
		m_LedIndexes[i] = xkb_keymap_led_get_index( m_pKeymap, k_szLedNames[i] );

	if ( m_Mods.group >= xkb_keymap_num_layouts( m_pKeymap ) )
		m_Mods.group = 0;

	xkb_state_update_mask(
		m_pState,
		m_Mods.depressed,
		m_Mods.latched,
		m_Mods.locked,
		0,
		0,
		m_Mods.group );

	bool mods_changed = UpdateModifiers();
	bool leds_changed = UpdateLeds();

	if ( leds_changed && m_Callbacks.on_leds_changed )
		m_Callbacks.on_leds_changed( m_uLedMask );
	if ( mods_changed && m_Callbacks.on_modifiers )
		m_Callbacks.on_modifiers( m_Mods );

	return true;
}

void CKeyboardGroup::AddDevice( uintptr_t device_id )
{
	m_DeviceKeys.try_emplace( device_id );
}

void CKeyboardGroup::RemoveDevice( uintptr_t device_id, uint32_t time_msec )
{
	auto it = m_DeviceKeys.find( device_id );
	if ( it == m_DeviceKeys.end() )
		return;

	std::vector<uint32_t> held( it->second.begin(), it->second.end() );
	m_DeviceKeys.erase( it );

	for ( uint32_t keycode : held )
		DispatchRelease( time_msec, keycode );
}

void CKeyboardGroup::DispatchRelease( uint32_t time_msec, uint32_t keycode )
{
	auto count_it = m_KeyCounts.find( keycode );
	if ( count_it == m_KeyCounts.end() )
		return;

	if ( --count_it->second > 0 )
		return;

	m_KeyCounts.erase( count_it );

	if ( m_Callbacks.on_key )
		m_Callbacks.on_key( time_msec, keycode, false );

	UpdateXkbKey( keycode, false );
}

void CKeyboardGroup::HandleKey( uintptr_t device_id, uint32_t time_msec, uint32_t keycode, bool pressed )
{
	if ( pressed )
	{
		if ( !m_DeviceKeys[device_id].insert( keycode ).second )
			return;

		uint32_t &count = m_KeyCounts[keycode];
		if ( ++count > 1 )
			return;

		// Dispatch before updating xkb_state so callbacks see pre-key modifier state
		if ( m_Callbacks.on_key )
			m_Callbacks.on_key( time_msec, keycode, true );

		UpdateXkbKey( keycode, true );
		return;
	}

	auto dev_it = m_DeviceKeys.find( device_id );
	if ( dev_it == m_DeviceKeys.end() || dev_it->second.erase( keycode ) == 0 )
		return;

	DispatchRelease( time_msec, keycode );
}

void CKeyboardGroup::UpdateXkbKey( uint32_t keycode, bool pressed )
{
	if ( !m_pState )
		return;

	xkb_state_update_key( m_pState, keycode + 8, pressed ? XKB_KEY_DOWN : XKB_KEY_UP );

	bool mods_changed = UpdateModifiers();
	bool leds_changed = UpdateLeds();

	if ( mods_changed && m_Callbacks.on_modifiers )
		m_Callbacks.on_modifiers( m_Mods );
	if ( leds_changed && m_Callbacks.on_leds_changed )
		m_Callbacks.on_leds_changed( m_uLedMask );
}

bool CKeyboardGroup::UpdateModifiers()
{
	if ( !m_pState )
		return false;

	KeyboardModifiersState next = {
		.depressed = xkb_state_serialize_mods( m_pState, XKB_STATE_MODS_DEPRESSED ),
		.latched = xkb_state_serialize_mods( m_pState, XKB_STATE_MODS_LATCHED ),
		.locked = xkb_state_serialize_mods( m_pState, XKB_STATE_MODS_LOCKED ),
		.group = xkb_state_serialize_layout( m_pState, XKB_STATE_LAYOUT_EFFECTIVE ),
	};

	if ( next == m_Mods )
		return false;

	m_Mods = next;
	return true;
}

bool CKeyboardGroup::UpdateLeds()
{
	if ( !m_pState )
		return false;

	uint32_t next_mask = 0;
	for ( size_t i = 0; i < m_LedIndexes.size(); ++i )
	{
		if ( m_LedIndexes[i] != XKB_LED_INVALID && xkb_state_led_index_is_active( m_pState, m_LedIndexes[i] ) > 0 )
			next_mask |= ( 1u << i );
	}

	if ( next_mask == m_uLedMask )
		return false;

	m_uLedMask = next_mask;
	return true;
}
