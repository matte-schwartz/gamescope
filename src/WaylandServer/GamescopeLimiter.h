#pragma once

#include "WaylandProtocol.h"

#include "gamescope-limiter-protocol.h"

#include <span>
#include <vector>

uint32_t wlserver_get_frame_limiter_state( void );

namespace gamescope::WaylandServer
{

	class GamescopeLimiter : public WaylandResource
	{
	public:
		WL_PROTO_DEFINE( gamescope_limiter, 1 );

		GamescopeLimiter( WaylandResourceDesc desc )
			: WaylandResource( desc )
		{
			s_Limiters.push_back( this );
			SendState( wlserver_get_frame_limiter_state() );
		}

		void OnResourceDestroyed() override
		{
			std::erase_if( s_Limiters, [this]( GamescopeLimiter *pLimiter ){ return pLimiter == this; } );
		}

		void SendState( uint32_t uState )
		{
			gamescope_limiter_send_state( GetResource(), uState );
		}

		static std::span<GamescopeLimiter *> GetLimiters()
		{
			return s_Limiters;
		}

	private:
		static std::vector<GamescopeLimiter *> s_Limiters;
	};

	const struct gamescope_limiter_interface GamescopeLimiter::Implementation =
	{
		WL_PROTO_DESTROY( destroy ),
	};

	std::vector<GamescopeLimiter *> GamescopeLimiter::s_Limiters;

}
