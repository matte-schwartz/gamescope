#pragma once

#include <wayland-server-core.h>

namespace gamescope::WaylandServer
{

	class WaylandDisplay;

	class WaylandClient
	{
	public:
		WaylandClient( WaylandDisplay *display, wl_client *client )
			: m_display{ display }
			, m_client{ client }
		{
			m_destroyListener.notify = OnDestroy;
			wl_client_add_destroy_listener( client, &m_destroyListener );
		}

		// Found by its destroy listener, as wl_client user data needs a newer libwayland than we require.
		static WaylandClient *FromWlClient( wl_client *client )
		{
			wl_listener *listener = wl_client_get_destroy_listener( client, OnDestroy );
			if ( !listener )
				return nullptr;

			WaylandClient *object = wl_container_of( listener, object, m_destroyListener );
			return object;
		}

		WaylandDisplay *GetDisplay() const { return m_display; }
		wl_client *GetWlClient() { return m_client; }

	private:
		static void OnDestroy( wl_listener *listener, void *data )
		{
			WaylandClient *object = wl_container_of( listener, object, m_destroyListener );
			delete object;
		}

		WaylandDisplay *m_display = nullptr;
		wl_client *m_client = nullptr;
		wl_listener m_destroyListener = {};
	};

}
