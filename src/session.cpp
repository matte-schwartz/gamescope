// Adapted from:
// https://gitlab.freedesktop.org/wlroots/wlroots/-/blob/master/backend/session/session.c
// License available in their repo and in our LICENSE file.

#include "session.hpp"
#include "log.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
extern "C" {
#include <libseat.h>
}
#include <libudev.h>
#include <sys/stat.h>
#include <unistd.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

static LogScope session_log( "session" );

namespace
{

constexpr int64_t k_WaitGpuTimeoutMsec = 10000;

int64_t MonotonicNowMsec()
{
	timespec ts = {};
	clock_gettime( CLOCK_MONOTONIC, &ts );
	return static_cast<int64_t>( ts.tv_sec ) * 1000 + ts.tv_nsec / 1000000;
}

bool IsDrmCardSysname( const char *sysname )
{
	if ( !sysname )
		return false;

	constexpr size_t prefix_len = sizeof( DRM_PRIMARY_MINOR_NAME ) - 1;
	if ( strncmp( sysname, DRM_PRIMARY_MINOR_NAME, prefix_len ) != 0 )
		return false;

	if ( sysname[prefix_len] == '\0' )
		return false;

	for ( size_t i = prefix_len; sysname[i] != '\0'; ++i )
	{
		if ( sysname[i] < '0' || sysname[i] > '9' )
			return false;
	}
	return true;
}

void LogLibseatCallback( enum libseat_log_level level, const char *fmt, va_list args )
{
	LogPriority prio = LOG_DEBUG;
	switch ( level )
	{
		case LIBSEAT_LOG_LEVEL_ERROR:
			prio = LOG_ERROR;
			break;
		case LIBSEAT_LOG_LEVEL_INFO:
			prio = LOG_INFO;
			break;
		default:
			prio = LOG_DEBUG;
			break;
	}
	session_log.vlogf( prio, fmt, args );
}

} // namespace

std::unique_ptr<CSession> CSession::Create( wl_event_loop *loop )
{
	if ( !loop )
		return nullptr;

	std::unique_ptr<CSession> session( new CSession( loop ) );
	if ( !session->Init() )
		return nullptr;

	return session;
}

CSession::CSession( wl_event_loop *loop )
	: m_pLoop( loop )
{
}

CSession::~CSession()
{
	m_OnActive = nullptr;

	if ( m_pLibseatEvent )
	{
		wl_event_source_remove( m_pLibseatEvent );
		m_pLibseatEvent = nullptr;
	}
	if ( m_pUdevEvent )
	{
		wl_event_source_remove( m_pUdevEvent );
		m_pUdevEvent = nullptr;
	}

	while ( !m_Devices.empty() )
		CloseDevice( m_Devices.back().get() );

	if ( m_pSeat )
	{
		libseat_close_seat( m_pSeat );
		m_pSeat = nullptr;
	}
	if ( m_pMonitor )
	{
		udev_monitor_unref( m_pMonitor );
		m_pMonitor = nullptr;
	}
	if ( m_pUdev )
	{
		udev_unref( m_pUdev );
		m_pUdev = nullptr;
	}
}

bool CSession::Init()
{
	libseat_set_log_handler( LogLibseatCallback );
	libseat_set_log_level( LIBSEAT_LOG_LEVEL_INFO );

	// Ensure logind/seatd recognize this session as Wayland
	setenv( "XDG_SESSION_TYPE", "wayland", 1 );

	static struct libseat_seat_listener s_Listener = {
		.enable_seat = HandleEnableSeat,
		.disable_seat = HandleDisableSeat,
	};

	m_pSeat = libseat_open_seat( &s_Listener, this );
	if ( !m_pSeat )
	{
		session_log.errorf_errno( "Unable to open libseat seat" );
		return false;
	}

	const char *seat_name = libseat_seat_name( m_pSeat );
	if ( !seat_name )
	{
		session_log.errorf_errno( "Unable to get libseat seat name" );
		return false;
	}
	m_strSeatName = seat_name;

	m_pLibseatEvent = wl_event_loop_add_fd( m_pLoop, libseat_get_fd( m_pSeat ), WL_EVENT_READABLE, LibseatEventCallback, this );
	if ( !m_pLibseatEvent )
	{
		session_log.errorf( "Failed to create libseat event source" );
		return false;
	}

	if ( libseat_dispatch( m_pSeat, 0 ) == -1 )
	{
		session_log.errorf_errno( "Initial libseat_dispatch failed" );
		return false;
	}

	m_pUdev = udev_new();
	if ( !m_pUdev )
	{
		session_log.errorf_errno( "Failed to create udev context" );
		return false;
	}

	m_pMonitor = udev_monitor_new_from_netlink( m_pUdev, "udev" );
	if ( !m_pMonitor )
	{
		session_log.errorf_errno( "Failed to create udev monitor" );
		return false;
	}

	udev_monitor_filter_add_match_subsystem_devtype( m_pMonitor, "drm", nullptr );
	udev_monitor_enable_receiving( m_pMonitor );

	m_pUdevEvent = wl_event_loop_add_fd( m_pLoop, udev_monitor_get_fd( m_pMonitor ), WL_EVENT_READABLE, UdevEventCallback, this );
	if ( !m_pUdevEvent )
	{
		session_log.errorf( "Failed to create udev event source" );
		return false;
	}

	session_log.infof( "Successfully initialized session on seat '%s'", m_strSeatName.c_str() );
	return true;
}

void CSession::SetActiveCallback( std::function<void( bool active )> cb )
{
	m_OnActive = std::move( cb );
}

void CSession::SetActive( bool active )
{
	m_bActive.store( active, std::memory_order_release );
	if ( m_OnActive )
		m_OnActive( active );
}

SessionDevice *CSession::OpenDevice( const char *path )
{
	if ( !m_pSeat || !path )
		return nullptr;

	int fd = -1;
	int device_id = libseat_open_device( m_pSeat, path, &fd );
	if ( device_id == -1 )
	{
		session_log.errorf_errno( "Failed to open device '%s'", path );
		return nullptr;
	}

	int flags = fcntl( fd, F_GETFD );
	if ( flags >= 0 && !( flags & FD_CLOEXEC ) )
		fcntl( fd, F_SETFD, flags | FD_CLOEXEC );

	struct stat st = {};
	if ( fstat( fd, &st ) < 0 )
	{
		session_log.errorf_errno( "fstat failed for '%s'", path );
		libseat_close_device( m_pSeat, device_id );
		close( fd );
		return nullptr;
	}

	auto device = std::make_unique<SessionDevice>();
	device->fd = fd;
	device->device_id = device_id;
	device->dev = st.st_rdev;
	SessionDevice *raw = device.get();
	m_Devices.push_back( std::move( device ) );
	return raw;
}

void CSession::CloseDevice( SessionDevice *device )
{
	if ( !device )
		return;

	auto it = std::find_if( m_Devices.begin(), m_Devices.end(), [device]( const auto &entry ) {
		return entry.get() == device;
	} );
	if ( it == m_Devices.end() )
		return;

	if ( m_pSeat && libseat_close_device( m_pSeat, device->device_id ) == -1 )
		session_log.errorf_errno( "Failed to close libseat device %d", device->device_id );

	if ( device->fd >= 0 )
		close( device->fd );

	m_Devices.erase( it );
}

void CSession::CloseDeviceByFd( int fd )
{
	auto it = std::find_if( m_Devices.begin(), m_Devices.end(), [fd]( const auto &entry ) {
		return entry->fd == fd;
	} );
	if ( it == m_Devices.end() )
		return;

	CloseDevice( it->get() );
}

SessionDevice *CSession::OpenIfKms( const char *path )
{
	if ( !path || !path[0] )
		return nullptr;

	SessionDevice *device = OpenDevice( path );
	if ( !device )
		return nullptr;

	if ( !drmIsKMS( device->fd ) )
	{
		session_log.debugf( "Ignoring '%s': not a KMS device", path );
		CloseDevice( device );
		return nullptr;
	}

	return device;
}

SessionDevice *CSession::FindPrimaryGpu()
{
	if ( const char *explicit_devs = getenv( "WLR_DRM_DEVICES" ); explicit_devs && explicit_devs[0] )
	{
		session_log.infof( "Opening KMS device from WLR_DRM_DEVICES: %s", explicit_devs );
		std::string copy( explicit_devs );
		char *save = nullptr;
		for ( char *ptr = strtok_r( copy.data(), ":", &save ); ptr; ptr = strtok_r( nullptr, ":", &save ) )
		{
			if ( SessionDevice *dev = OpenIfKms( ptr ) )
				return dev;
			session_log.errorf( "Unable to open %s as KMS device", ptr );
		}
		return nullptr;
	}

	auto enumerateCards = [this]() -> udev_enumerate *
	{
		udev_enumerate *en = udev_enumerate_new( m_pUdev );
		if ( !en )
		{
			session_log.errorf( "udev_enumerate_new failed" );
			return nullptr;
		}
		udev_enumerate_add_match_subsystem( en, "drm" );
		udev_enumerate_add_match_sysname( en, DRM_PRIMARY_MINOR_NAME "[0-9]*" );
		if ( udev_enumerate_scan_devices( en ) != 0 )
		{
			session_log.errorf( "udev_enumerate_scan_devices failed" );
			udev_enumerate_unref( en );
			return nullptr;
		}
		return en;
	};

	udev_enumerate *en = enumerateCards();
	if ( !en )
		return nullptr;

	if ( udev_enumerate_get_list_entry( en ) == nullptr )
	{
		udev_enumerate_unref( en );
		en = nullptr;
		session_log.infof( "Waiting for a KMS device" );

		m_bGpuAdded = false;
		int64_t deadline = MonotonicNowMsec() + k_WaitGpuTimeoutMsec;
		while ( !m_bGpuAdded )
		{
			int64_t remaining = deadline - MonotonicNowMsec();
			if ( remaining <= 0 )
				break;
			if ( wl_event_loop_dispatch( m_pLoop, static_cast<int>( remaining ) ) < 0 )
			{
				session_log.errorf_errno( "wl_event_loop_dispatch failed while waiting for KMS device" );
				return nullptr;
			}
		}

		en = enumerateCards();
		if ( !en )
			return nullptr;
	}

	struct GpuCandidate
	{
		std::string devnode;
		bool is_primary = false;
	};
	std::vector<GpuCandidate> candidates;

	udev_list_entry *entry = nullptr;
	udev_list_entry_foreach( entry, udev_enumerate_get_list_entry( en ) )
	{
		const char *syspath = udev_list_entry_get_name( entry );
		udev_device *dev = udev_device_new_from_syspath( m_pUdev, syspath );
		if ( !dev )
			continue;

		const char *seat = udev_device_get_property_value( dev, "ID_SEAT" );
		if ( !seat )
			seat = "seat0";

		if ( !m_strSeatName.empty() && m_strSeatName != seat )
		{
			udev_device_unref( dev );
			continue;
		}

		const char *devnode = udev_device_get_devnode( dev );
		if ( !devnode )
		{
			udev_device_unref( dev );
			continue;
		}

		bool is_primary = false;
		const char *boot_display = udev_device_get_sysattr_value( dev, "boot_display" );
		if ( boot_display && strcmp( boot_display, "1" ) == 0 )
		{
			is_primary = true;
		}
		else if ( udev_device *pci = udev_device_get_parent_with_subsystem_devtype( dev, "pci", nullptr ) )
		{
			const char *boot_vga = udev_device_get_sysattr_value( pci, "boot_vga" );
			if ( boot_vga && strcmp( boot_vga, "1" ) == 0 )
				is_primary = true;
		}

		candidates.push_back( GpuCandidate{ devnode, is_primary } );
		udev_device_unref( dev );
	}
	udev_enumerate_unref( en );

	std::stable_sort( candidates.begin(), candidates.end(), []( const GpuCandidate &a, const GpuCandidate &b ) {
		return a.is_primary && !b.is_primary;
	} );

	for ( const GpuCandidate &candidate : candidates )
	{
		if ( SessionDevice *dev = OpenIfKms( candidate.devnode.c_str() ) )
			return dev;
	}

	return nullptr;
}

bool CSession::ChangeVt( unsigned vt )
{
	if ( !m_pSeat )
		return false;
	return libseat_switch_session( m_pSeat, static_cast<int>( vt ) ) == 0;
}

int CSession::HandleLibseat( uint32_t mask )
{
	if ( mask & ( WL_EVENT_HANGUP | WL_EVENT_ERROR ) )
	{
		session_log.errorf( "libseat event source closed or errored" );
		if ( m_pLibseatEvent )
		{
			wl_event_source_remove( m_pLibseatEvent );
			m_pLibseatEvent = nullptr;
		}
		SetActive( false );
		return 0;
	}

	if ( libseat_dispatch( m_pSeat, 0 ) == -1 )
	{
		session_log.errorf_errno( "Failed to dispatch libseat" );
		if ( m_pLibseatEvent )
		{
			wl_event_source_remove( m_pLibseatEvent );
			m_pLibseatEvent = nullptr;
		}
		SetActive( false );
	}

	return 0;
}

int CSession::HandleUdev()
{
	while ( udev_device *udev_dev = udev_monitor_receive_device( m_pMonitor ) )
	{
		const char *sysname = udev_device_get_sysname( udev_dev );
		const char *devnode = udev_device_get_devnode( udev_dev );
		const char *action = udev_device_get_action( udev_dev );

		if ( IsDrmCardSysname( sysname ) && action && devnode )
		{
			const char *seat = udev_device_get_property_value( udev_dev, "ID_SEAT" );
			if ( !seat )
				seat = "seat0";

			if ( m_strSeatName.empty() || m_strSeatName == seat )
			{
				dev_t devnum = udev_device_get_devnum( udev_dev );
				if ( strcmp( action, "add" ) == 0 )
				{
					session_log.debugf( "DRM device %s added", sysname );
					m_bGpuAdded = true;
				}
				else if ( strcmp( action, "change" ) == 0 )
				{
					for ( auto &dev : m_Devices )
					{
						if ( dev->dev == devnum )
						{
							session_log.debugf( "DRM device %s changed", sysname );
							if ( dev->on_change )
								dev->on_change();
							break;
						}
					}
				}
			}
		}

		udev_device_unref( udev_dev );
	}

	return 0;
}

void CSession::HandleEnableSeat( libseat *, void *data )
{
	static_cast<CSession *>( data )->SetActive( true );
}

void CSession::HandleDisableSeat( libseat *seat, void *data )
{
	auto *self = static_cast<CSession *>( data );
	self->SetActive( false );
	libseat_disable_seat( seat );
}

int CSession::LibseatEventCallback( int, uint32_t mask, void *data )
{
	return static_cast<CSession *>( data )->HandleLibseat( mask );
}

int CSession::UdevEventCallback( int, uint32_t, void *data )
{
	return static_cast<CSession *>( data )->HandleUdev();
}
