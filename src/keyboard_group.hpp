#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include <xkbcommon/xkbcommon.h>

enum KeyboardLedBit : uint32_t
{
	k_KeyboardLedNumLock = 1u << 0,
	k_KeyboardLedCapsLock = 1u << 1,
	k_KeyboardLedScrollLock = 1u << 2,
};

struct KeyboardModifiersState
{
	uint32_t depressed = 0;
	uint32_t latched = 0;
	uint32_t locked = 0;
	uint32_t group = 0;

	bool operator==( const KeyboardModifiersState & ) const = default;
};

struct KeyboardGroupCallbacks
{
	std::function<void( uint32_t time_msec, uint32_t keycode, bool pressed )> on_key;
	std::function<void( const KeyboardModifiersState &mods )> on_modifiers;
	std::function<void( uint32_t led_mask )> on_leds_changed;
};

class CKeyboardGroup
{
public:
	explicit CKeyboardGroup( KeyboardGroupCallbacks callbacks = {} );
	~CKeyboardGroup();

	CKeyboardGroup( const CKeyboardGroup & ) = delete;
	CKeyboardGroup &operator=( const CKeyboardGroup & ) = delete;

	bool SetKeymap( xkb_keymap *pKeymap );

	void AddDevice( uintptr_t device_id );
	void RemoveDevice( uintptr_t device_id, uint32_t time_msec );
	void HandleKey( uintptr_t device_id, uint32_t time_msec, uint32_t keycode, bool pressed );

	xkb_state *GetXkbState() const { return m_pState; }
	const KeyboardModifiersState &GetModifiers() const { return m_Mods; }
	uint32_t GetLedMask() const { return m_uLedMask; }

private:
	void UpdateXkbKey( uint32_t keycode, bool pressed );
	bool UpdateModifiers();
	bool UpdateLeds();
	void DispatchRelease( uint32_t time_msec, uint32_t keycode );

	KeyboardGroupCallbacks m_Callbacks;
	xkb_keymap *m_pKeymap = nullptr;
	xkb_state *m_pState = nullptr;
	std::string m_strKeymap;
	std::array<xkb_led_index_t, 3> m_LedIndexes = { XKB_LED_INVALID, XKB_LED_INVALID, XKB_LED_INVALID };
	KeyboardModifiersState m_Mods = {};
	uint32_t m_uLedMask = 0;

	std::unordered_map<uintptr_t, std::unordered_set<uint32_t>> m_DeviceKeys;
	std::unordered_map<uint32_t, uint32_t> m_KeyCounts;
};
