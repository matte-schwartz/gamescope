#include "libinput_session.hpp"
#include "keyboard_group.hpp"
#include "log.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <cstring>

static LogScope libinput_log( "libinput" );

namespace
{

uint32_t UsecToMsec( uint64_t usec )
{
	return static_cast<uint32_t>( usec / 1000 );
}

libinput_led MapLedMask( uint32_t led_mask )
{
	uint32_t leds = 0;
	if ( led_mask & k_KeyboardLedNumLock )
		leds |= LIBINPUT_LED_NUM_LOCK;
	if ( led_mask & k_KeyboardLedCapsLock )
		leds |= LIBINPUT_LED_CAPS_LOCK;
	if ( led_mask & k_KeyboardLedScrollLock )
		leds |= LIBINPUT_LED_SCROLL_LOCK;
	return static_cast<libinput_led>( leds );
}

} // namespace

std::unique_ptr<CLibinputSession> CLibinputSession::Create(
	wl_event_loop *loop,
	const char *seat_name,
	LibinputSessionCallbacks callbacks )
{
	if ( !loop || !seat_name || !callbacks.open_restricted || !callbacks.close_restricted )
		return nullptr;

	std::unique_ptr<CLibinputSession> session( new CLibinputSession( std::move( callbacks ) ) );
	if ( !session->Init( loop, seat_name ) )
		return nullptr;

	return session;
}

CLibinputSession::CLibinputSession( LibinputSessionCallbacks callbacks )
	: m_Callbacks( std::move( callbacks ) )
{
}

CLibinputSession::~CLibinputSession()
{
	if ( m_pEventSource )
	{
		wl_event_source_remove( m_pEventSource );
		m_pEventSource = nullptr;
	}

	for ( libinput_device *dev : m_Keyboards )
		libinput_device_unref( dev );
	m_Keyboards.clear();

	if ( m_pLibinput )
	{
		libinput_unref( m_pLibinput );
		m_pLibinput = nullptr;
	}

	if ( m_pUdev )
	{
		udev_unref( m_pUdev );
		m_pUdev = nullptr;
	}
}

bool CLibinputSession::Init( wl_event_loop *loop, const char *seat_name )
{
	m_pUdev = udev_new();
	if ( !m_pUdev )
	{
		libinput_log.errorf_errno( "udev_new failed" );
		return false;
	}

	static constexpr libinput_interface s_Interface = {
		.open_restricted = OpenRestrictedCallback,
		.close_restricted = CloseRestrictedCallback,
	};

	m_pLibinput = libinput_udev_create_context( &s_Interface, this, m_pUdev );
	if ( !m_pLibinput )
	{
		libinput_log.errorf( "Failed to create libinput context" );
		return false;
	}

	libinput_log_set_handler( m_pLibinput, LogCallback );
	libinput_log_set_priority( m_pLibinput, LIBINPUT_LOG_PRIORITY_ERROR );

	if ( libinput_udev_assign_seat( m_pLibinput, seat_name ) != 0 )
	{
		libinput_log.errorf( "Failed to assign seat '%s' to libinput", seat_name );
		return false;
	}

	int fd = libinput_get_fd( m_pLibinput );
	m_pEventSource = wl_event_loop_add_fd( loop, fd, WL_EVENT_READABLE, EventCallback, this );
	if ( !m_pEventSource )
	{
		libinput_log.errorf( "Failed to add libinput FD to event loop" );
		return false;
	}

	DispatchEvents();
	return true;
}

void CLibinputSession::Suspend()
{
	if ( !m_pLibinput )
		return;

	libinput_suspend( m_pLibinput );
	DispatchEvents();
}

void CLibinputSession::Resume()
{
	if ( !m_pLibinput )
		return;

	if ( libinput_resume( m_pLibinput ) != 0 )
	{
		libinput_log.errorf( "Failed to resume libinput" );
		return;
	}
	DispatchEvents();
}

void CLibinputSession::UpdateKeyboardLeds( uint32_t led_mask )
{
	m_uLedMask = led_mask;
	libinput_led leds = MapLedMask( m_uLedMask );
	for ( libinput_device *dev : m_Keyboards )
		libinput_device_led_update( dev, leds );
}

int CLibinputSession::HandleReadable()
{
	DispatchEvents();
	return 0;
}

void CLibinputSession::DispatchEvents()
{
	int ret = libinput_dispatch( m_pLibinput );
	if ( ret != 0 )
	{
		libinput_log.errorf( "Failed to dispatch libinput: %s", strerror( -ret ) );
		return;
	}

	while ( libinput_event *event = libinput_get_event( m_pLibinput ) )
	{
		HandleEvent( event );
		libinput_event_destroy( event );
	}
}

void CLibinputSession::HandleEvent( libinput_event *event )
{
	libinput_device *dev = libinput_event_get_device( event );
	enum libinput_event_type type = libinput_event_get_type( event );

	switch ( type )
	{
		case LIBINPUT_EVENT_DEVICE_ADDED:
			if ( libinput_device_has_capability( dev, LIBINPUT_DEVICE_CAP_KEYBOARD ) )
			{
				libinput_device_ref( dev );
				m_Keyboards.push_back( dev );
				libinput_device_led_update( dev, MapLedMask( m_uLedMask ) );
			}
			if ( m_Callbacks.on_device_added )
				m_Callbacks.on_device_added( dev );
			break;

		case LIBINPUT_EVENT_DEVICE_REMOVED:
		{
			auto it = std::find( m_Keyboards.begin(), m_Keyboards.end(), dev );
			if ( it != m_Keyboards.end() )
			{
				libinput_device_unref( *it );
				m_Keyboards.erase( it );
			}
			if ( m_Callbacks.on_device_removed )
				m_Callbacks.on_device_removed( dev );
			break;
		}

		case LIBINPUT_EVENT_KEYBOARD_KEY:
		{
			if ( !m_Callbacks.on_key )
				break;
			libinput_event_keyboard *kbevent = libinput_event_get_keyboard_event( event );
			uint32_t time_msec = UsecToMsec( libinput_event_keyboard_get_time_usec( kbevent ) );
			uint32_t key = libinput_event_keyboard_get_key( kbevent );
			bool pressed = libinput_event_keyboard_get_key_state( kbevent ) == LIBINPUT_KEY_STATE_PRESSED;
			m_Callbacks.on_key( dev, time_msec, key, pressed );
			break;
		}

		case LIBINPUT_EVENT_POINTER_MOTION:
		{
			libinput_event_pointer *pevent = libinput_event_get_pointer_event( event );
			uint32_t time_msec = UsecToMsec( libinput_event_pointer_get_time_usec( pevent ) );
			double unaccel_dx = libinput_event_pointer_get_dx_unaccelerated( pevent );
			double unaccel_dy = libinput_event_pointer_get_dy_unaccelerated( pevent );
			if ( m_Callbacks.on_pointer_motion )
				m_Callbacks.on_pointer_motion( time_msec, unaccel_dx, unaccel_dy );
			if ( m_Callbacks.on_pointer_frame )
				m_Callbacks.on_pointer_frame();
			break;
		}

		case LIBINPUT_EVENT_POINTER_BUTTON:
		{
			libinput_event_pointer *pevent = libinput_event_get_pointer_event( event );
			uint32_t time_msec = UsecToMsec( libinput_event_pointer_get_time_usec( pevent ) );
			uint32_t button = libinput_event_pointer_get_button( pevent );
			bool pressed = libinput_event_pointer_get_button_state( pevent ) == LIBINPUT_BUTTON_STATE_PRESSED;
			if ( m_Callbacks.on_pointer_button )
				m_Callbacks.on_pointer_button( time_msec, button, pressed );
			if ( m_Callbacks.on_pointer_frame )
				m_Callbacks.on_pointer_frame();
			break;
		}

		case LIBINPUT_EVENT_POINTER_AXIS:
			// Ignored in favor of POINTER_SCROLL_WHEEL, FINGER, and CONTINUOUS
			break;

		case LIBINPUT_EVENT_POINTER_SCROLL_WHEEL:
			HandleScrollEvent( event, WL_POINTER_AXIS_SOURCE_WHEEL );
			break;

		case LIBINPUT_EVENT_POINTER_SCROLL_FINGER:
			HandleScrollEvent( event, WL_POINTER_AXIS_SOURCE_FINGER );
			break;

		case LIBINPUT_EVENT_POINTER_SCROLL_CONTINUOUS:
			HandleScrollEvent( event, WL_POINTER_AXIS_SOURCE_CONTINUOUS );
			break;

		case LIBINPUT_EVENT_TOUCH_DOWN:
		{
			if ( !m_Callbacks.on_touch_down )
				break;
			libinput_event_touch *tevent = libinput_event_get_touch_event( event );
			uint32_t time_msec = UsecToMsec( libinput_event_touch_get_time_usec( tevent ) );
			int32_t slot = libinput_event_touch_get_seat_slot( tevent );
			double x = libinput_event_touch_get_x_transformed( tevent, 1 );
			double y = libinput_event_touch_get_y_transformed( tevent, 1 );
			m_Callbacks.on_touch_down( dev, time_msec, slot, x, y );
			break;
		}

		case LIBINPUT_EVENT_TOUCH_UP:
		{
			if ( !m_Callbacks.on_touch_up )
				break;
			libinput_event_touch *tevent = libinput_event_get_touch_event( event );
			uint32_t time_msec = UsecToMsec( libinput_event_touch_get_time_usec( tevent ) );
			int32_t slot = libinput_event_touch_get_seat_slot( tevent );
			m_Callbacks.on_touch_up( dev, time_msec, slot );
			break;
		}

		case LIBINPUT_EVENT_TOUCH_MOTION:
		{
			if ( !m_Callbacks.on_touch_motion )
				break;
			libinput_event_touch *tevent = libinput_event_get_touch_event( event );
			uint32_t time_msec = UsecToMsec( libinput_event_touch_get_time_usec( tevent ) );
			int32_t slot = libinput_event_touch_get_seat_slot( tevent );
			double x = libinput_event_touch_get_x_transformed( tevent, 1 );
			double y = libinput_event_touch_get_y_transformed( tevent, 1 );
			m_Callbacks.on_touch_motion( dev, time_msec, slot, x, y );
			break;
		}

		case LIBINPUT_EVENT_TOUCH_FRAME:
			if ( m_Callbacks.on_touch_frame )
				m_Callbacks.on_touch_frame();
			break;

		default:
			break;
	}
}

void CLibinputSession::HandleScrollEvent( libinput_event *event, wl_pointer_axis_source source )
{
	libinput_event_pointer *pevent = libinput_event_get_pointer_event( event );
	uint32_t time_msec = UsecToMsec( libinput_event_pointer_get_time_usec( pevent ) );
	libinput_device *dev = libinput_event_get_device( event );

	wl_pointer_axis_relative_direction direction =
		libinput_device_config_scroll_get_natural_scroll_enabled( dev )
			? WL_POINTER_AXIS_RELATIVE_DIRECTION_INVERTED
			: WL_POINTER_AXIS_RELATIVE_DIRECTION_IDENTICAL;

	static constexpr libinput_pointer_axis k_Axes[2] = {
		LIBINPUT_POINTER_AXIS_SCROLL_VERTICAL,
		LIBINPUT_POINTER_AXIS_SCROLL_HORIZONTAL,
	};

	bool emitted = false;
	for ( libinput_pointer_axis axis : k_Axes )
	{
		if ( !libinput_event_pointer_has_axis( pevent, axis ) )
			continue;

		wl_pointer_axis orientation =
			( axis == LIBINPUT_POINTER_AXIS_SCROLL_VERTICAL )
				? WL_POINTER_AXIS_VERTICAL_SCROLL
				: WL_POINTER_AXIS_HORIZONTAL_SCROLL;
		double delta = libinput_event_pointer_get_scroll_value( pevent, axis );
		int32_t delta_discrete =
			( source == WL_POINTER_AXIS_SOURCE_WHEEL )
				? static_cast<int32_t>( libinput_event_pointer_get_scroll_value_v120( pevent, axis ) )
				: 0;

		if ( m_Callbacks.on_pointer_axis )
			m_Callbacks.on_pointer_axis( time_msec, orientation, delta, delta_discrete, source, direction );
		emitted = true;
	}

	if ( emitted && m_Callbacks.on_pointer_frame )
		m_Callbacks.on_pointer_frame();
}

int CLibinputSession::EventCallback( int fd, uint32_t mask, void *data )
{
	return static_cast<CLibinputSession *>( data )->HandleReadable();
}

int CLibinputSession::OpenRestrictedCallback( const char *path, int flags, void *user_data )
{
	auto *self = static_cast<CLibinputSession *>( user_data );
	return self->m_Callbacks.open_restricted( path, flags );
}

void CLibinputSession::CloseRestrictedCallback( int fd, void *user_data )
{
	auto *self = static_cast<CLibinputSession *>( user_data );
	self->m_Callbacks.close_restricted( fd );
}

void CLibinputSession::LogCallback( libinput *ctx, libinput_log_priority priority, const char *fmt, va_list args )
{
	LogPriority prio = LOG_DEBUG;
	switch ( priority )
	{
		case LIBINPUT_LOG_PRIORITY_ERROR:
			prio = LOG_ERROR;
			break;
		case LIBINPUT_LOG_PRIORITY_INFO:
			prio = LOG_INFO;
			break;
		default:
			prio = LOG_DEBUG;
			break;
	}
	libinput_log.vlogf( prio, fmt, args );
}
