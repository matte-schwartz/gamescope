#pragma once

#include "WaylandResource.h"
#include "../Utils/NonCopyable.h"

#include <vector>

namespace gamescope::WaylandServer
{

	class IWaylandProtocol : public NonCopyable
	{
	public:
		virtual ~IWaylandProtocol()
		{
		}
	};

	class WaylandGlobal : public RcObject
	{
	public:
		WaylandGlobal( wl_global *global )
			: m_global{ global }
		{
		}

		~WaylandGlobal()
		{
			if ( m_global )
				wl_global_destroy( m_global );
		}

		template <typename T>
		static WaylandGlobal *Create( wl_display *display )
		{
			wl_global *global = wl_global_create( display, T::Interface, T::Version, nullptr,
			[]( struct wl_client *client, void *data, uint32_t version, uint32_t id )
			{
				WaylandGlobal *object = reinterpret_cast<WaylandGlobal *>( data );
				object->Bind<T>( client, version, id );
			} );
			assert( global );
			WaylandGlobal *object = new WaylandGlobal{ global };
			wl_global_set_user_data( global, object );

			return object;
		}

		template <typename T>
		void Bind( struct wl_client *client, uint32_t version, uint32_t id )
		{
			WaylandResource::Create<T>( client, version, id );
		}

	private:
		wl_global *m_global = nullptr;
	};

	template <typename... Types>
	class WaylandProtocol : public IWaylandProtocol
	{
	public:
		WaylandProtocol( wl_display *display )
		{
			( CreateGlobal<Types>( display ), ... );
		}

	private:
		template <typename T>
		void CreateGlobal( wl_display *display )
		{
			Rc<WaylandGlobal> global = WaylandGlobal::Create<T>( display );
			m_globals.emplace_back( global );
		}

		std::vector<Rc<WaylandGlobal>> m_globals;
	};

}
