#include <Lilypad/Core/Pch.h>
#include <Lilypad/Wayland/Core/wl_surface.h>
#include <Lilypad/Wayland/Utils/WaylandProtocol.h>
#include "WaylandDecls.h"
#include "WaylandServerLegacy.h"
#include "../Timeline.h"

#include "linux-drm-syncobj-v1-protocol.h"

namespace gamescope::WaylandServer
{

	class CLinuxDrmSyncobjTimeline : public WaylandResource
	{
	public:
		WL_PROTO_DEFINE( wp_linux_drm_syncobj_timeline_v1, 1 );

		CLinuxDrmSyncobjTimeline( WaylandResourceDesc desc, std::shared_ptr<CTimeline> pTimeline )
			: WaylandResource( desc )
			, m_pTimeline{ std::move( pTimeline ) }
		{
		}

		std::shared_ptr<CTimeline> GetTimeline() const
		{
			return m_pTimeline;
		}

	private:
		std::shared_ptr<CTimeline> m_pTimeline;
	};

	const struct wp_linux_drm_syncobj_timeline_v1_interface CLinuxDrmSyncobjTimeline::Implementation =
	{
		WL_PROTO_DESTROY( destroy ),
	};

	class CLinuxDrmSyncobjSurface : public WaylandResource
	{
	public:
		WL_PROTO_DEFINE( wp_linux_drm_syncobj_surface_v1, 1 );

		CLinuxDrmSyncobjSurface( WaylandResourceDesc desc, wlserver_wl_surface_info *pWlSurfaceInfo )
			: WaylandResource( desc )
			, m_pWlSurfaceInfo{ pWlSurfaceInfo }
		{
		}

		void OnResourceDestroyed() override
		{
			Detach();
		}

		bool ValidateCommit( lilypad::WlBuffer *buffer ) const
		{
			if ( !buffer )
			{
				if ( !m_pAcquireTimeline && !m_pReleaseTimeline )
					return true;
				wl_resource_post_error( m_resource, WP_LINUX_DRM_SYNCOBJ_SURFACE_V1_ERROR_NO_BUFFER,
					"sync point without a buffer attachment" );
			}
			else if ( buffer->TextureRef().IsShm() )
				wl_resource_post_error( m_resource, WP_LINUX_DRM_SYNCOBJ_SURFACE_V1_ERROR_UNSUPPORTED_BUFFER,
					"explicit sync requires a DMA-BUF" );
			else if ( !m_pAcquireTimeline )
				wl_resource_post_error( m_resource, WP_LINUX_DRM_SYNCOBJ_SURFACE_V1_ERROR_NO_ACQUIRE_POINT,
					"missing acquire point" );
			else if ( !m_pReleaseTimeline )
				wl_resource_post_error( m_resource, WP_LINUX_DRM_SYNCOBJ_SURFACE_V1_ERROR_NO_RELEASE_POINT,
					"missing release point" );
			else if ( m_pAcquireTimeline == m_pReleaseTimeline && m_ulAcquirePoint >= m_ulReleasePoint )
				wl_resource_post_error( m_resource, WP_LINUX_DRM_SYNCOBJ_SURFACE_V1_ERROR_CONFLICTING_POINTS,
					"acquire point must precede release on the same timeline" );
			else
				return true;

			return false;
		}

		std::shared_ptr<CAcquireTimelinePoint> TakeAcquireTimelinePoint()
		{
			if ( !m_pAcquireTimeline )
				return nullptr;

			return std::make_shared<CAcquireTimelinePoint>( std::move( m_pAcquireTimeline ), m_ulAcquirePoint );
		}

		std::shared_ptr<CReleaseTimelinePoint> TakeReleaseTimelinePoint()
		{
			if ( !m_pReleaseTimeline )
				return nullptr;

			return std::make_shared<CReleaseTimelinePoint>( std::move( m_pReleaseTimeline ), m_ulReleasePoint );
		}

		void Detach()
		{
			if ( m_pWlSurfaceInfo )
			{
				assert( m_pWlSurfaceInfo->pSyncobjSurface == this );
				m_pWlSurfaceInfo->pSyncobjSurface = nullptr;
			}

			m_pWlSurfaceInfo = nullptr;
		}

	protected:

		void SetAcquirePoint( wl_resource *pWlTimeline, uint32_t uPointHi, uint32_t uPointLo )
		{
			if ( !m_pWlSurfaceInfo )
			{
				wl_resource_post_error( m_resource, WP_LINUX_DRM_SYNCOBJ_SURFACE_V1_ERROR_NO_SURFACE,
					"wl_surface was destroyed" );
				return;
			}

			CLinuxDrmSyncobjTimeline *pTimeline = WaylandResource::FromWlResource<CLinuxDrmSyncobjTimeline>( pWlTimeline );
			m_pAcquireTimeline = pTimeline->GetTimeline();
			m_ulAcquirePoint = ToUint64( uPointHi, uPointLo );
		}

		void SetReleasePoint( wl_resource *pWlTimeline, uint32_t uPointHi, uint32_t uPointLo )
		{
			if ( !m_pWlSurfaceInfo )
			{
				wl_resource_post_error( m_resource, WP_LINUX_DRM_SYNCOBJ_SURFACE_V1_ERROR_NO_SURFACE,
					"wl_surface was destroyed" );
				return;
			}

			CLinuxDrmSyncobjTimeline *pTimeline = WaylandResource::FromWlResource<CLinuxDrmSyncobjTimeline>( pWlTimeline );
			m_pReleaseTimeline = pTimeline->GetTimeline();
			m_ulReleasePoint = ToUint64( uPointHi, uPointLo );
		}

	private:
		wlserver_wl_surface_info *m_pWlSurfaceInfo = nullptr;

		std::shared_ptr<CTimeline> m_pAcquireTimeline;
		uint64_t m_ulAcquirePoint = 0;

		std::shared_ptr<CTimeline> m_pReleaseTimeline;
		uint64_t m_ulReleasePoint = 0;
	};

	const struct wp_linux_drm_syncobj_surface_v1_interface CLinuxDrmSyncobjSurface::Implementation =
	{
		WL_PROTO_DESTROY( destroy ),
		WL_PROTO( CLinuxDrmSyncobjSurface, set_acquire_point, SetAcquirePoint ),
		WL_PROTO( CLinuxDrmSyncobjSurface, set_release_point, SetReleasePoint ),
	};

	class CLinuxDrmSyncobjManager : public WaylandResource
	{
	public:
		WL_PROTO_DEFINE( wp_linux_drm_syncobj_manager_v1, 1 );
		WL_PROTO_DEFAULT_CONSTRUCTOR();

		void GetSurface( uint32_t uId, wl_resource *pSurfaceResource )
		{
			lilypad::WlSurface *pSurface = lilypad::WlSurface::TryFromResource( pSurfaceResource );
			struct wlserver_wl_surface_info *pWlSurfaceInfo = get_wl_surface_info( pSurface );
			if ( !pWlSurfaceInfo )
			{
				wl_client_post_implementation_error( GetClient(), "No wl_surface" );
				return;
			}

			if ( pWlSurfaceInfo->pSyncobjSurface )
			{
				wl_resource_post_error( m_resource,
					WP_LINUX_DRM_SYNCOBJ_MANAGER_V1_ERROR_SURFACE_EXISTS,
					"wp_linux_drm_syncobj_surface_v1 already created for this surface" );
				return;
			}

			pWlSurfaceInfo->pSyncobjSurface = WaylandResource::Create<CLinuxDrmSyncobjSurface>( GetClient(), m_version, uId, pWlSurfaceInfo );
		}

		void ImportTimeline( uint32_t uId, int32_t nFd )
		{
			// Transfer nFd to a new CTimeline.
			std::shared_ptr<CTimeline> pTimeline = std::make_shared<CTimeline>( nFd );
			if ( !CheckAllocation( pTimeline ) )
				return;

            if ( !pTimeline->IsValid() )
            {
                wl_resource_post_error( m_resource,
                    WP_LINUX_DRM_SYNCOBJ_MANAGER_V1_ERROR_INVALID_TIMELINE,
                    "Failed to import syncobj timeline" );
                return;
            }

			WaylandResource::Create<CLinuxDrmSyncobjTimeline>( GetClient(), m_version, uId, std::move( pTimeline ) );
		}

	};

	const struct wp_linux_drm_syncobj_manager_v1_interface CLinuxDrmSyncobjManager::Implementation =
	{
		WL_PROTO_DESTROY( destroy ),
		WL_PROTO( CLinuxDrmSyncobjManager, get_surface, GetSurface ),
		WL_PROTO( CLinuxDrmSyncobjManager, import_timeline, ImportTimeline ),
	};

}
