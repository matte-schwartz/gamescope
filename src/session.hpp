#pragma once

#include <wayland-server-core.h>

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <sys/types.h>
#include <vector>

struct libseat;
struct udev;
struct udev_monitor;

struct SessionDevice
{
	int fd = -1;
	int device_id = -1;
	dev_t dev = 0;
	std::function<void()> on_change;
};

class CSession
{
public:
	static std::unique_ptr<CSession> Create( wl_event_loop *loop );

	~CSession();

	CSession( const CSession & ) = delete;
	CSession &operator=( const CSession & ) = delete;

	bool IsActive() const { return m_bActive.load( std::memory_order_acquire ); }
	const char *GetSeatName() const { return m_strSeatName.c_str(); }
	void SetActiveCallback( std::function<void( bool active )> cb );

	SessionDevice *OpenDevice( const char *path );
	void CloseDevice( SessionDevice *device );
	void CloseDeviceByFd( int fd );

	SessionDevice *FindPrimaryGpu();
	bool ChangeVt( unsigned vt );

private:
	explicit CSession( wl_event_loop *loop );

	bool Init();
	void SetActive( bool active );
	int HandleLibseat( uint32_t mask );
	int HandleUdev();
	SessionDevice *OpenIfKms( const char *path );

	static void HandleEnableSeat( libseat *seat, void *data );
	static void HandleDisableSeat( libseat *seat, void *data );
	static int LibseatEventCallback( int fd, uint32_t mask, void *data );
	static int UdevEventCallback( int fd, uint32_t mask, void *data );

	wl_event_loop *m_pLoop = nullptr;
	libseat *m_pSeat = nullptr;
	wl_event_source *m_pLibseatEvent = nullptr;
	udev *m_pUdev = nullptr;
	udev_monitor *m_pMonitor = nullptr;
	wl_event_source *m_pUdevEvent = nullptr;

	std::string m_strSeatName;
	std::atomic<bool> m_bActive{ false };
	bool m_bGpuAdded = false;
	std::function<void( bool active )> m_OnActive;
	std::vector<std::unique_ptr<SessionDevice>> m_Devices;
};
