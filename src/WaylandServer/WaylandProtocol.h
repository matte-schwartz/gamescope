#pragma once

#include "WaylandResource.h"
#include "../Utils/NonCopyable.h"

#include <functional>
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
		using BindFunc = std::function<void( wl_client *, uint32_t, uint32_t )>;

		WaylandGlobal( BindFunc bind )
			: m_bind{ std::move( bind ) }
		{
		}

		~WaylandGlobal()
		{
			if ( m_global )
				wl_global_destroy( m_global );
		}

		template <typename T, typename... Args>
		static WaylandGlobal *Create( wl_display *display, Args... args )
		{
			WaylandGlobal *object = new WaylandGlobal{ [=]( wl_client *client, uint32_t version, uint32_t id )
			{
				WaylandResource::Create<T>( client, version, id, args... );
			} };
			object->m_global = wl_global_create( display, T::Interface, T::Version, object,
			[]( struct wl_client *client, void *data, uint32_t version, uint32_t id )
			{
				WaylandGlobal *object = reinterpret_cast<WaylandGlobal *>( data );
				object->m_bind( client, version, id );
			} );
			assert( object->m_global );

			return object;
		}

		wl_global *GetWlGlobal() const { return m_global; }

	private:
		wl_global *m_global = nullptr;
		BindFunc m_bind;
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
