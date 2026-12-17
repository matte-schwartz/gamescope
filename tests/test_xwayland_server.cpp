#include <catch2/catch_test_macros.hpp>

#include "xwayland_server.hpp"

#include <cstdlib>
#include <filesystem>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

namespace
{

std::string HelperPath()
{
	char exe_path[4096] = {};
	ssize_t n = readlink( "/proc/self/exe", exe_path, sizeof( exe_path ) - 1 );
	REQUIRE( n > 0 );
	exe_path[n] = '\0';
	return ( std::filesystem::path( exe_path ).parent_path() / "xwayland_test_helper" ).string();
}

bool HasUsableX11SocketDir()
{
	struct stat st = {};
	if ( lstat( "/tmp/.X11-unix", &st ) != 0 )
		return false;
	if ( !S_ISDIR( st.st_mode ) )
		return false;
	if ( st.st_uid != 0 && st.st_uid != getuid() )
		return false;
	if ( !( st.st_mode & S_ISVTX ) && ( st.st_mode & ( S_IWGRP | S_IWOTH ) ) )
		return false;
	return true;
}

struct EnvGuard
{
	std::string name;
	bool had_old = false;
	std::string old_val;

	explicit EnvGuard( const char *env_name ) : name( env_name )
	{
		if ( const char *v = getenv( env_name ) )
		{
			had_old = true;
			old_val = v;
		}
	}

	~EnvGuard()
	{
		if ( had_old )
			setenv( name.c_str(), old_val.c_str(), 1 );
		else
			unsetenv( name.c_str() );
	}
};

} // namespace

TEST_CASE( "CXWaylandServer::Create rejects null wl_display", "[xwayland_server]" )
{
	CHECK( CXWaylandServer::Create( nullptr, {}, nullptr ) == nullptr );
}

TEST_CASE( "CXWaylandServer launches ready callback and cleans display lock on destroy", "[xwayland_server]" )
{
	if ( !HasUsableX11SocketDir() )
		SKIP( "/tmp/.X11-unix lacks safe permissions or sticky bit in this environment" );

	EnvGuard wlr_xwayland_guard( "WLR_XWAYLAND" );
	EnvGuard fail_guard( "XWAYLAND_TEST_FAIL" );

	std::string helper = HelperPath();
	REQUIRE( access( helper.c_str(), X_OK ) == 0 );

	setenv( "WLR_XWAYLAND", helper.c_str(), 1 );
	unsetenv( "XWAYLAND_TEST_FAIL" );

	wl_display *display = wl_display_create();
	REQUIRE( display != nullptr );
	wl_event_loop *loop = wl_display_get_event_loop( display );
	REQUIRE( loop != nullptr );

	bool ready_called = false;
	XWaylandServerOptions opts = {
		.no_touch_pointer_emulation = true,
		.force_xrandr_emulation = true,
	};

	int display_num = -1;
	{
		auto server = CXWaylandServer::Create( display, opts, [&] { ready_called = true; } );
		REQUIRE( server != nullptr );
		display_num = server->GetDisplay();
		REQUIRE( display_num >= 0 );
		CHECK( server->GetClient() != nullptr );
		CHECK( std::string( server->GetDisplayName() ) == ( ":" + std::to_string( display_num ) ) );

		std::string lock_path = "/tmp/.X" + std::to_string( display_num ) + "-lock";
		std::string sock_path = "/tmp/.X11-unix/X" + std::to_string( display_num );
		CHECK( access( lock_path.c_str(), F_OK ) == 0 );
		CHECK( access( sock_path.c_str(), F_OK ) == 0 );

		int iters = 0;
		while ( !server->IsReady() && !server->HasFailed() && iters++ < 200 )
		{
			wl_display_flush_clients( display );
			wl_event_loop_dispatch( loop, 50 );
		}

		CHECK( server->IsReady() );
		CHECK_FALSE( server->HasFailed() );
		CHECK( ready_called );
	}

	std::string lock_path = "/tmp/.X" + std::to_string( display_num ) + "-lock";
	std::string sock_path = "/tmp/.X11-unix/X" + std::to_string( display_num );
	CHECK( access( lock_path.c_str(), F_OK ) != 0 );
	CHECK( access( sock_path.c_str(), F_OK ) != 0 );

	wl_display_destroy( display );
}

TEST_CASE( "CXWaylandServer reports failure cleanly when helper exits before ready", "[xwayland_server]" )
{
	if ( !HasUsableX11SocketDir() )
		SKIP( "/tmp/.X11-unix lacks safe permissions or sticky bit in this environment" );

	EnvGuard wlr_xwayland_guard( "WLR_XWAYLAND" );
	EnvGuard fail_guard( "XWAYLAND_TEST_FAIL" );

	std::string helper = HelperPath();
	REQUIRE( access( helper.c_str(), X_OK ) == 0 );

	setenv( "WLR_XWAYLAND", helper.c_str(), 1 );
	setenv( "XWAYLAND_TEST_FAIL", "1", 1 );

	wl_display *display = wl_display_create();
	REQUIRE( display != nullptr );
	wl_event_loop *loop = wl_display_get_event_loop( display );

	bool ready_called = false;
	auto server = CXWaylandServer::Create( display, {}, [&] { ready_called = true; } );
	REQUIRE( server != nullptr );

	int iters = 0;
	while ( !server->IsReady() && !server->HasFailed() && iters++ < 200 )
	{
		wl_display_flush_clients( display );
		wl_event_loop_dispatch( loop, 50 );
	}

	CHECK_FALSE( ready_called );
	CHECK_FALSE( server->IsReady() );
	CHECK( server->HasFailed() );

	server.reset();
	wl_display_destroy( display );
}
