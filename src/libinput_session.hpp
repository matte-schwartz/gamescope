#pragma once

#include <libinput.h>
#include <libudev.h>
#include <wayland-server-core.h>
#include <wayland-server-protocol.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

struct LibinputSessionCallbacks
{
	std::function<int( const char *path, int flags )> open_restricted;
	std::function<void( int fd )> close_restricted;
	std::function<void( libinput_device *dev )> on_device_added;
	std::function<void( libinput_device *dev )> on_device_removed;
	std::function<void( libinput_device *dev, uint32_t time_msec, uint32_t key, bool pressed )> on_key;
	std::function<void( uint32_t time_msec, double unaccel_dx, double unaccel_dy )> on_pointer_motion;
	std::function<void( uint32_t time_msec, uint32_t button, bool pressed )> on_pointer_button;
	std::function<void(
		uint32_t time_msec,
		wl_pointer_axis orientation,
		double delta,
		int32_t delta_discrete,
		wl_pointer_axis_source source,
		wl_pointer_axis_relative_direction direction )> on_pointer_axis;
	std::function<void()> on_pointer_frame;
	std::function<void( libinput_device *dev, uint32_t time_msec, int32_t slot, double x, double y )> on_touch_down;
	std::function<void( libinput_device *dev, uint32_t time_msec, int32_t slot )> on_touch_up;
	std::function<void( libinput_device *dev, uint32_t time_msec, int32_t slot, double x, double y )> on_touch_motion;
	std::function<void()> on_touch_frame;
};

class CLibinputSession
{
public:
	static std::unique_ptr<CLibinputSession> Create(
		wl_event_loop *loop,
		const char *seat_name,
		LibinputSessionCallbacks callbacks );

	~CLibinputSession();

	CLibinputSession( const CLibinputSession & ) = delete;
	CLibinputSession &operator=( const CLibinputSession & ) = delete;

	void Suspend();
	void Resume();
	void UpdateKeyboardLeds( uint32_t led_mask );

private:
	explicit CLibinputSession( LibinputSessionCallbacks callbacks );

	bool Init( wl_event_loop *loop, const char *seat_name );
	int HandleReadable();
	void DispatchEvents();
	void HandleEvent( libinput_event *event );
	void HandleScrollEvent( libinput_event *event, wl_pointer_axis_source source );

	static int EventCallback( int fd, uint32_t mask, void *data );
	static int OpenRestrictedCallback( const char *path, int flags, void *user_data );
	static void CloseRestrictedCallback( int fd, void *user_data );
	static void LogCallback( libinput *ctx, libinput_log_priority priority, const char *fmt, va_list args );

	LibinputSessionCallbacks m_Callbacks;
	udev *m_pUdev = nullptr;
	libinput *m_pLibinput = nullptr;
	wl_event_source *m_pEventSource = nullptr;
	std::vector<libinput_device *> m_Keyboards;
	uint32_t m_uLedMask = 0;
};
