#include <wayland-client.h>

#include <cstdlib>
#include <cstring>
#include <unistd.h>

int main( int argc, char **argv )
{
	if ( const char *fail = getenv( "XWAYLAND_TEST_FAIL" ); fail && strcmp( fail, "1" ) == 0 )
		return 1;

	int display_fd = -1;
	for ( int i = 1; i + 1 < argc; i++ )
	{
		if ( strcmp( argv[i], "-displayfd" ) == 0 )
		{
			display_fd = atoi( argv[i + 1] );
			break;
		}
	}

	if ( display_fd < 0 )
		return 1;

	wl_display *dpy = wl_display_connect( nullptr );
	if ( !dpy )
		return 1;

	wl_display_roundtrip( dpy );

	// Write in two chunks to mirror real Xwayland displayfd writes
	if ( write( display_fd, "0", 1 ) != 1 || write( display_fd, "\n", 1 ) != 1 )
	{
		wl_display_disconnect( dpy );
		return 1;
	}

	while ( wl_display_dispatch( dpy ) >= 0 )
	{
	}

	wl_display_disconnect( dpy );
	return 0;
}
