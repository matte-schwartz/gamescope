#pragma once

#include "WaylandClient.h"
#include "WaylandListener.h"
#include "../Utils/CommandThread.h"
#include "../log.hpp"
#include "../waitable.h"

#include <cassert>
#include <cstdio>
#include <functional>
#include <wayland-server-core.h>

inline LogScope log_wayland( "wayland" );

namespace gamescope::WaylandServer
{

	class WaylandDisplay : public IWaitable
	{
	public:
		WaylandDisplay()
			: m_display{ wl_display_create() }
			, m_eventLoop{ wl_display_get_event_loop( m_display ) }
			, m_fd{ wl_event_loop_get_fd( m_eventLoop ) }
			, m_thread{ [this](){ this->OnService(); } }
			, m_listenerClientCreated{ [this]( void *data )
			{
				OnClientCreated( reinterpret_cast<wl_client *>( data ) );
			} }
		{
			wl_display_add_client_created_listener( m_display, m_listenerClientCreated.Get() );

			Emit( [](){ pthread_setname_np( pthread_self(), "gamescope-wlcmd" ); } );
		}

		int GetFD() override
		{
			return m_fd;
		}

		void OnPollIn() override
		{
			// Waits for the dispatch, as the fd polls readable until then.
			m_thread.EmitAndWait( [this]()
			{
				if ( !m_display )
					return;

				if ( wl_event_loop_dispatch( m_eventLoop, 0 ) < 0 )
					log_wayland.errorf_errno( "wl_event_loop_dispatch failed" );
			} );
		}

		void Emit( std::function<void()> func )
		{
			m_thread.Emit( std::move( func ) );
		}

		void EmitAndWait( std::function<void()> func )
		{
			if ( IsCommandThread() )
				func();
			else
				m_thread.EmitAndWait( std::move( func ) );
		}

		bool MakeAvailable( const char *prefix )
		{
			for ( int i = 0; i < 128; i++ )
			{
				snprintf( m_socketName, sizeof( m_socketName ), "%s-%d", prefix, i );
				if ( wl_display_add_socket( m_display, m_socketName ) == 0 )
					return true;
			}

			return false;
		}

		// Commands still run after the display is destroyed.
		void Destroy()
		{
			assert( IsCommandThread() );

			wl_display_destroy_clients( m_display );
			wl_display_destroy( m_display );
			m_display = nullptr;
			m_eventLoop = nullptr;
		}

		bool IsCommandThread()
		{
			return pthread_equal( pthread_self(), m_thread.GetThreadHandle() );
		}

		wl_display *GetWlDisplay() const { return m_display; }
		wl_event_loop *GetEventLoop() const { return m_eventLoop; }
		const char *GetSocketName() const { return m_socketName; }

	private:
		void OnClientCreated( wl_client *client )
		{
			new WaylandClient{ this, client };
		}

		void OnService()
		{
			if ( m_display )
				wl_display_flush_clients( m_display );
		}

		wl_display *m_display = nullptr;
		wl_event_loop *m_eventLoop = nullptr;
		int m_fd = -1; // not owned.

		char m_socketName[32]{};

		CommandThread m_thread;

		WaylandListener m_listenerClientCreated;
	};

}
