// Adapted from:
// https://gitlab.freedesktop.org/wlroots/wlroots/-/blob/master/xwayland/server.c
// License available in their repo and in our LICENSE file.

#include "xwayland_server.hpp"
#include "log.hpp"

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

static LogScope xwm_log( "xwayland_server" );

namespace
{

constexpr const char k_szLockFmt[] = "/tmp/.X%d-lock";
constexpr const char k_szSocketDir[] = "/tmp/.X11-unix";
constexpr const char k_szSocketFmt[] = "/tmp/.X11-unix/X%d";
#ifndef __linux__
constexpr const char k_szSocketFmt2[] = "/tmp/.X11-unix/X%d_";
#endif

void SafeClose( int &fd )
{
	if ( fd >= 0 )
	{
		close( fd );
		fd = -1;
	}
}

bool SetCloexec( int fd, bool cloexec )
{
	int flags = fcntl( fd, F_GETFD );
	if ( flags == -1 )
		return false;

	if ( cloexec )
		flags |= FD_CLOEXEC;
	else
		flags &= ~FD_CLOEXEC;

	return fcntl( fd, F_SETFD, flags ) != -1;
}

int OpenUnixSocket( sockaddr_un *addr, size_t path_size )
{
	socklen_t size = static_cast<socklen_t>( offsetof( sockaddr_un, sun_path ) + path_size + 1 );

	int fd = socket( AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0 );
	if ( fd < 0 )
	{
		xwm_log.errorf_errno( "Failed to create socket %c%s",
			addr->sun_path[0] ? addr->sun_path[0] : '@',
			addr->sun_path + 1 );
		return -1;
	}

	if ( addr->sun_path[0] )
		unlink( addr->sun_path );

	if ( bind( fd, reinterpret_cast<sockaddr *>( addr ), size ) < 0 )
	{
		int err = errno;
		xwm_log.errorf_errno( "Failed to bind socket %c%s",
			addr->sun_path[0] ? addr->sun_path[0] : '@',
			addr->sun_path + 1 );
		close( fd );
		if ( addr->sun_path[0] )
			unlink( addr->sun_path );
		errno = err;
		return -1;
	}

	if ( listen( fd, 1 ) < 0 )
	{
		int err = errno;
		xwm_log.errorf_errno( "Failed to listen on socket %c%s",
			addr->sun_path[0] ? addr->sun_path[0] : '@',
			addr->sun_path + 1 );
		close( fd );
		if ( addr->sun_path[0] )
			unlink( addr->sun_path );
		errno = err;
		return -1;
	}

	return fd;
}

bool CheckSocketDir()
{
	struct stat buf = {};
	if ( lstat( k_szSocketDir, &buf ) != 0 )
	{
		xwm_log.errorf_errno( "Failed to stat %s", k_szSocketDir );
		return false;
	}
	if ( !S_ISDIR( buf.st_mode ) )
	{
		xwm_log.errorf( "%s is not a directory", k_szSocketDir );
		return false;
	}
	if ( buf.st_uid != 0 && buf.st_uid != getuid() )
	{
		xwm_log.errorf( "%s not owned by root or us", k_szSocketDir );
		return false;
	}
	if ( !( buf.st_mode & S_ISVTX ) && ( buf.st_mode & ( S_IWGRP | S_IWOTH ) ) )
	{
		xwm_log.errorf( "sticky bit not set on %s", k_szSocketDir );
		return false;
	}
	return true;
}

bool OpenSocketsForDisplay( int socks[2], int display )
{
	sockaddr_un addr = {};
	addr.sun_family = AF_UNIX;

	if ( mkdir( k_szSocketDir, 0755 ) == 0 )
	{
		xwm_log.infof( "Created %s ourselves -- other users will be unable to create X11 UNIX sockets of their own", k_szSocketDir );
	}
	else if ( errno != EEXIST )
	{
		xwm_log.errorf_errno( "Unable to mkdir %s", k_szSocketDir );
		return false;
	}
	else if ( !CheckSocketDir() )
	{
		return false;
	}

	size_t path_size = 0;
#ifdef __linux__
	addr.sun_path[0] = '\0';
	path_size = static_cast<size_t>( snprintf( addr.sun_path + 1, sizeof( addr.sun_path ) - 1, k_szSocketFmt, display ) );
#else
	path_size = static_cast<size_t>( snprintf( addr.sun_path, sizeof( addr.sun_path ), k_szSocketFmt2, display ) );
#endif
	socks[0] = OpenUnixSocket( &addr, path_size );
	if ( socks[0] < 0 )
		return false;

	path_size = static_cast<size_t>( snprintf( addr.sun_path, sizeof( addr.sun_path ), k_szSocketFmt, display ) );
	socks[1] = OpenUnixSocket( &addr, path_size );
	if ( socks[1] < 0 )
	{
		close( socks[0] );
		socks[0] = -1;
		return false;
	}

	return true;
}

} // namespace

std::unique_ptr<CXWaylandServer> CXWaylandServer::Create(
	wl_display *display,
	const XWaylandServerOptions &options,
	std::function<void()> on_ready )
{
	if ( !display )
		return nullptr;

	XWaylandServerOptions resolved = options;
#if !HAVE_XWAYLAND_NO_TOUCH_POINTER_EMULATION
	resolved.no_touch_pointer_emulation = false;
#endif
#if !HAVE_XWAYLAND_FORCE_XRANDR_EMULATION
	resolved.force_xrandr_emulation = false;
#endif

	std::unique_ptr<CXWaylandServer> server( new CXWaylandServer( display, resolved, std::move( on_ready ) ) );
	if ( !server->OpenDisplaySockets() )
		return nullptr;

	if ( !server->Start() )
		return nullptr;

	return server;
}

CXWaylandServer::CXWaylandServer(
	wl_display *display,
	XWaylandServerOptions options,
	std::function<void()> on_ready )
	: m_pDisplay( display )
	, m_Options( options )
	, m_OnReady( std::move( on_ready ) )
{
	wl_list_init( &m_ClientDestroyListener.link );
	m_ClientDestroyListener.notify = ClientDestroyCallback;

	wl_list_init( &m_DisplayDestroyListener.link );
	m_DisplayDestroyListener.notify = DisplayDestroyCallback;
	wl_display_add_destroy_listener( m_pDisplay, &m_DisplayDestroyListener );
}

CXWaylandServer::~CXWaylandServer()
{
	FinishProcess();
	FinishDisplay();
}

void CXWaylandServer::UnlinkDisplaySockets()
{
	if ( m_nDisplay < 0 )
		return;

	char sun_path[64];
	snprintf( sun_path, sizeof( sun_path ), k_szSocketFmt, m_nDisplay );
	unlink( sun_path );

#ifndef __linux__
	snprintf( sun_path, sizeof( sun_path ), k_szSocketFmt2, m_nDisplay );
	unlink( sun_path );
#endif

	snprintf( sun_path, sizeof( sun_path ), k_szLockFmt, m_nDisplay );
	unlink( sun_path );
}

bool CXWaylandServer::OpenDisplaySockets()
{
	char lock_name[64];

	for ( int display = 0; display <= 32; display++ )
	{
		snprintf( lock_name, sizeof( lock_name ), k_szLockFmt, display );
		int lock_fd = open( lock_name, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0444 );
		if ( lock_fd >= 0 )
		{
			if ( !OpenSocketsForDisplay( m_XFd, display ) )
			{
				unlink( lock_name );
				close( lock_fd );
				continue;
			}
			char pid[12];
			int nWritten = snprintf( pid, sizeof( pid ), "%10d\n", getpid() );
			ssize_t expected = std::min<ssize_t>( nWritten, static_cast<ssize_t>( sizeof( pid ) - 1 ) );
			if ( write( lock_fd, pid, static_cast<size_t>( expected ) ) != expected )
			{
				SafeClose( m_XFd[0] );
				SafeClose( m_XFd[1] );
				unlink( lock_name );
				close( lock_fd );
				continue;
			}
			close( lock_fd );

			m_nDisplay = display;
			snprintf( m_szDisplayName, sizeof( m_szDisplayName ), ":%d", m_nDisplay );
			return true;
		}

		if ( ( lock_fd = open( lock_name, O_RDONLY | O_CLOEXEC ) ) < 0 )
			continue;

		char pid[12] = {};
		ssize_t bytes = read( lock_fd, pid, sizeof( pid ) - 1 );
		close( lock_fd );

		if ( bytes != static_cast<ssize_t>( sizeof( pid ) - 1 ) )
			continue;

		char *end_pid = nullptr;
		long read_pid = strtol( pid, &end_pid, 10 );
		if ( read_pid < 0 || read_pid > INT32_MAX || end_pid != pid + sizeof( pid ) - 2 )
			continue;

		errno = 0;
		if ( kill( static_cast<pid_t>( read_pid ), 0 ) != 0 && errno == ESRCH )
		{
			if ( unlink( lock_name ) != 0 )
				continue;
			display--;
		}
	}

	xwm_log.errorf( "No display available in the first 33" );
	return false;
}

void CXWaylandServer::ReapIntermediateChild()
{
	if ( m_nIntermediatePid <= 0 )
		return;

	while ( waitpid( m_nIntermediatePid, nullptr, 0 ) < 0 )
	{
		if ( errno == EINTR )
			continue;
		if ( errno == ECHILD )
			break;
		xwm_log.errorf_errno( "waitpid for Xwayland fork failed" );
		break;
	}
	m_nIntermediatePid = -1;
}

[[noreturn]] void CXWaylandServer::ExecXwayland( int notify_fd, const char *xwayland_path )
{
	if ( !SetCloexec( m_XFd[0], false ) ||
		 !SetCloexec( m_XFd[1], false ) ||
		 !SetCloexec( m_WlFd[1], false ) ||
		 !SetCloexec( notify_fd, false ) )
	{
		_exit( EXIT_FAILURE );
	}

	char listenfd0[16], listenfd1[16], displayfd[16], wayland_socket_str[16];
	snprintf( listenfd0, sizeof( listenfd0 ), "%d", m_XFd[0] );
	snprintf( listenfd1, sizeof( listenfd1 ), "%d", m_XFd[1] );
	snprintf( displayfd, sizeof( displayfd ), "%d", notify_fd );
	snprintf( wayland_socket_str, sizeof( wayland_socket_str ), "%d", m_WlFd[1] );

	const char *argv[32] = {};
	size_t i = 0;
	argv[i++] = "Xwayland";
	argv[i++] = m_szDisplayName;
	argv[i++] = "-rootless";
	argv[i++] = "-core";
	argv[i++] = "-terminate";

#if HAVE_XWAYLAND_LISTENFD
	argv[i++] = "-listenfd";
	argv[i++] = listenfd0;
	argv[i++] = "-listenfd";
	argv[i++] = listenfd1;
#else
	argv[i++] = "-listen";
	argv[i++] = listenfd0;
	argv[i++] = "-listen";
	argv[i++] = listenfd1;
#endif

	argv[i++] = "-displayfd";
	argv[i++] = displayfd;

#if HAVE_XWAYLAND_NO_TOUCH_POINTER_EMULATION
	if ( m_Options.no_touch_pointer_emulation )
		argv[i++] = "-noTouchPointerEmulation";
#endif

#if HAVE_XWAYLAND_FORCE_XRANDR_EMULATION
	if ( m_Options.force_xrandr_emulation )
		argv[i++] = "-force-xrandr-emulation";
#endif

	argv[i++] = nullptr;

	setenv( "WAYLAND_SOCKET", wayland_socket_str, 1 );

	execvp( xwayland_path, const_cast<char *const *>( argv ) );
	int err = errno;
	char msg[128];
	int len = snprintf( msg, sizeof( msg ), "Failed to exec Xwayland (%s): errno=%d\n", xwayland_path, err );
	if ( len > 0 )
	{
		size_t count = std::min<size_t>( static_cast<size_t>( len ), sizeof( msg ) - 1 );
		if ( write( STDERR_FILENO, msg, count ) < 0 )
		{
		}
	}
	_exit( EXIT_FAILURE );
}

bool CXWaylandServer::Start()
{
	if ( !m_pDisplay || m_nDisplay < 0 )
		return false;

	if ( socketpair( AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, m_WlFd ) != 0 )
	{
		xwm_log.errorf_errno( "socketpair failed" );
		FinishProcess();
		return false;
	}

	m_bReady = false;
	m_bFailed = false;

	m_pClient = wl_client_create( m_pDisplay, m_WlFd[0] );
	if ( !m_pClient )
	{
		xwm_log.errorf_errno( "wl_client_create failed" );
		FinishProcess();
		return false;
	}
	// Ownership of m_WlFd[0] transfers to wl_client_create
	m_WlFd[0] = -1;

	wl_client_add_destroy_listener( m_pClient, &m_ClientDestroyListener );

	if ( pipe2( m_NotifyFd, O_CLOEXEC ) != 0 )
	{
		xwm_log.errorf_errno( "pipe2 failed" );
		FinishProcess();
		return false;
	}

	wl_event_loop *loop = wl_display_get_event_loop( m_pDisplay );
	m_pPipeSource = wl_event_loop_add_fd( loop, m_NotifyFd[0], WL_EVENT_READABLE, PipeSourceCallback, this );
	if ( !m_pPipeSource )
	{
		xwm_log.errorf( "wl_event_loop_add_fd failed for Xwayland notify pipe" );
		FinishProcess();
		return false;
	}

	const char *xwayland_env = getenv( "WLR_XWAYLAND" );
	std::string xwayland_path = ( xwayland_env && xwayland_env[0] ) ? xwayland_env : XWAYLAND_PATH;
	if ( xwayland_env && xwayland_env[0] )
		xwm_log.infof( "Using Xwayland binary '%s' due to WLR_XWAYLAND", xwayland_path.c_str() );

	xwm_log.infof( "Starting Xwayland on %s", m_szDisplayName );

	m_nIntermediatePid = fork();
	if ( m_nIntermediatePid < 0 )
	{
		xwm_log.errorf_errno( "fork failed" );
		FinishProcess();
		return false;
	}

	if ( m_nIntermediatePid == 0 )
	{
		pid_t pid = fork();
		if ( pid < 0 )
			_exit( EXIT_FAILURE );
		else if ( pid == 0 )
			ExecXwayland( m_NotifyFd[1], xwayland_path.c_str() );
		_exit( EXIT_SUCCESS );
	}

	// Only the Xwayland grandchild should hold the write end and client socket end
	SafeClose( m_NotifyFd[1] );
	SafeClose( m_WlFd[1] );

	return true;
}

void CXWaylandServer::FinishProcess()
{
	if ( m_pPipeSource )
	{
		wl_event_source_remove( m_pPipeSource );
		m_pPipeSource = nullptr;
	}
	SafeClose( m_NotifyFd[0] );
	SafeClose( m_NotifyFd[1] );

	if ( m_pClient )
	{
		wl_list_remove( &m_ClientDestroyListener.link );
		wl_list_init( &m_ClientDestroyListener.link );
		wl_client_destroy( m_pClient );
		m_pClient = nullptr;
	}

	SafeClose( m_WlFd[0] );
	SafeClose( m_WlFd[1] );

	ReapIntermediateChild();
	m_bReady = false;
}

void CXWaylandServer::FinishDisplay()
{
	wl_list_remove( &m_DisplayDestroyListener.link );
	wl_list_init( &m_DisplayDestroyListener.link );

	if ( m_nDisplay < 0 )
		return;

	SafeClose( m_XFd[0] );
	SafeClose( m_XFd[1] );

	UnlinkDisplaySockets();
	m_nDisplay = -1;
	m_szDisplayName[0] = '\0';
}

int CXWaylandServer::HandleReady( int fd, uint32_t mask )
{
	if ( mask & WL_EVENT_READABLE )
	{
		// Xwayland writes to the pipe twice, closing early causes EPIPE and exit
		char buf[64];
		ssize_t n = read( fd, buf, sizeof( buf ) );
		if ( n < 0 )
		{
			if ( errno == EINTR )
				return 1;
			xwm_log.errorf_errno( "read from Xwayland display_fd failed" );
			mask = 0;
		}
		else if ( n == 0 )
		{
			// EOF before newline means Xwayland exited without becoming ready
			mask = 0;
		}
		else if ( memchr( buf, '\n', static_cast<size_t>( n ) ) == nullptr )
		{
			return 1;
		}
	}

	ReapIntermediateChild();

	if ( !( mask & WL_EVENT_READABLE ) )
	{
		xwm_log.errorf( "Xwayland startup failed" );
		m_bFailed = true;
		FinishProcess();
		FinishDisplay();
		return 0;
	}

	xwm_log.debugf( "Xwayland is ready on %s", m_szDisplayName );

	if ( m_pPipeSource )
	{
		wl_event_source_remove( m_pPipeSource );
		m_pPipeSource = nullptr;
	}
	SafeClose( m_NotifyFd[0] );
	m_bReady = true;

	if ( m_OnReady )
		m_OnReady();

	return 0;
}

void CXWaylandServer::HandleClientDestroy()
{
	m_pClient = nullptr;
	wl_list_remove( &m_ClientDestroyListener.link );
	wl_list_init( &m_ClientDestroyListener.link );

	if ( m_pPipeSource )
		return;

	FinishProcess();
}

void CXWaylandServer::HandleDisplayDestroy()
{
	if ( m_pClient )
	{
		m_pClient = nullptr;
		wl_list_remove( &m_ClientDestroyListener.link );
		wl_list_init( &m_ClientDestroyListener.link );
	}
	FinishProcess();
	FinishDisplay();
	m_pDisplay = nullptr;
}

int CXWaylandServer::PipeSourceCallback( int fd, uint32_t mask, void *data )
{
	return static_cast<CXWaylandServer *>( data )->HandleReady( fd, mask );
}

void CXWaylandServer::ClientDestroyCallback( wl_listener *listener, void *data )
{
	CXWaylandServer *server = wl_container_of( listener, server, m_ClientDestroyListener );
	server->HandleClientDestroy();
}

void CXWaylandServer::DisplayDestroyCallback( wl_listener *listener, void *data )
{
	CXWaylandServer *server = wl_container_of( listener, server, m_DisplayDestroyListener );
	server->HandleDisplayDestroy();
}
