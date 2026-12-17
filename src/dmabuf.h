#pragma once

#include <cstdint>
#include <cstring>
#include <drm_fourcc.h>
#include <fcntl.h>
#include <unistd.h>

inline constexpr int k_nDmabufMaxPlanes = 4;

struct dmabuf_attributes
{
	int32_t width = 0;
	int32_t height = 0;
	uint32_t format = 0;
	uint64_t modifier = DRM_FORMAT_MOD_INVALID;
	int n_planes = 0;
	uint32_t offset[ k_nDmabufMaxPlanes ] = {};
	uint32_t stride[ k_nDmabufMaxPlanes ] = {};
	int fd[ k_nDmabufMaxPlanes ] = { -1, -1, -1, -1 };
};

inline void dmabuf_attributes_finish( dmabuf_attributes *att )
{
	if ( !att )
		return;

	for ( int i = 0; i < att->n_planes; ++i )
	{
		if ( att->fd[ i ] >= 0 )
		{
			close( att->fd[ i ] );
			att->fd[ i ] = -1;
		}
	}
	att->n_planes = 0;
}

inline bool dmabuf_attributes_copy( dmabuf_attributes *dst, const dmabuf_attributes *src )
{
	if ( !dst || !src )
		return false;

	if ( src->n_planes < 0 || src->n_planes > k_nDmabufMaxPlanes )
		return false;

	*dst = {};
	dst->width = src->width;
	dst->height = src->height;
	dst->format = src->format;
	dst->modifier = src->modifier;
	dst->n_planes = src->n_planes;
	memcpy( dst->offset, src->offset, sizeof( dst->offset ) );
	memcpy( dst->stride, src->stride, sizeof( dst->stride ) );

	for ( int i = 0; i < src->n_planes; ++i )
	{
		dst->fd[ i ] = fcntl( src->fd[ i ], F_DUPFD_CLOEXEC, 0 );
		if ( dst->fd[ i ] < 0 )
		{
			for ( int j = 0; j < i; ++j )
			{
				close( dst->fd[ j ] );
				dst->fd[ j ] = -1;
			}
			dst->n_planes = 0;
			return false;
		}
	}

	return true;
}
