#pragma once

#include <functional>

#include <Lilypad/Wayland/Core/wl_subcompositor.h>
#include <Lilypad/Wayland/WLR/wlr_layer_shell_v1.h>
#include <Lilypad/Wayland/XDG/xdg_shell.h>

namespace gamescope::WaylandServer
{
	struct ChildSurfaceLink
	{
		lilypad::WlSurface *root = nullptr;
		bool canKeepDetachedShm = false;

		bool CanKeepTexture( bool isShm ) const
		{
			return root || ( isShm && canKeepDetachedShm );
		}
	};

	// A linked child can commit before its root has a role or a Gamescope window.
	inline ChildSurfaceLink GetChildSurfaceLink( lilypad::WlSurface *surface )
	{
		lilypad::WlSurface *cur = surface;
		while ( cur && cur->IsAlive() )
		{
			if ( auto *sub = lilypad::WlSubsurface::TryFromSurface( cur ) )
			{
				if ( !sub->IsLinked() )
					return { .canKeepDetachedShm = true };
				cur = sub->GetParent();
			}
			else if ( cur->HasSubRole( lilypad::XdgPopup::k_SubRoleName ) )
			{
				// The permanent sub-role outlives both xdg_popup and xdg_surface.
				auto *popup = lilypad::XdgPopup::TryFromSurface( cur );
				if ( !popup || popup->IsDismissed() || !popup->IsAlive() )
					return {};
				cur = popup->GetParentSurface();
				if ( !cur )
					return { .canKeepDetachedShm = surface->HasRole( lilypad::WlSubsurface::k_RoleName ) };
			}
			else
			{
				if ( cur->HasRole( lilypad::WlSubsurface::k_RoleName ) )
					return { .canKeepDetachedShm = true };
				return { .root = cur == surface ? nullptr : cur };
			}
		}
		return {};
	}

	// Imports follow links even through bufferless ancestors. The paint walk
	// skips such branches until the ancestor maps, possibly without a restack.
	inline void ForEachLinkedSubsurface( lilypad::WlSurface *parent, const auto &fn, bool bIncludeBelow = false )
	{
		auto visit = [&]( const auto &children )
		{
			for ( lilypad::WlSubsurface *sub : children )
			{
				if ( !sub->IsLinkedTo( parent ) )
					continue;
				fn( sub->GetSurface() );
				ForEachLinkedSubsurface( sub->GetSurface(), fn, true );
			}
		};
		if ( bIncludeBelow )
			visit( parent->GetCurrentSubsurfacesBelow() );
		visit( parent->GetCurrentSubsurfacesAbove() );
	}

	inline bool SurfaceInSubtree( lilypad::WlSurface *surface, lilypad::WlSurface *ancestor )
	{
		if ( !ancestor )
			return false;
		for ( lilypad::WlSurface *cur = surface; cur; )
		{
			if ( cur == ancestor )
				return true;
			if ( auto *sub = lilypad::WlSubsurface::TryFromSurface( cur ) )
				cur = sub->GetParent();
			else if ( auto *popup = lilypad::XdgPopup::TryFromSurface( cur ) )
				cur = popup->GetParentSurface();
			else
				return false;
		}
		return false;
	}

	inline void ForEachChildSurface( lilypad::WlSurface *root, const std::function<void( lilypad::WlSurface *, int32_t, int32_t )> &fn )
	{
		for ( lilypad::WlSubsurface *sub : root->GetCurrentSubsurfacesAbove() )
		{
			if ( !sub->IsLinkedTo( root ) )
				continue;
			sub->GetSurface()->ForEachSurface( [&]( lilypad::WlSurface *surface, int32_t x, int32_t y )
			{
				fn( surface, lilypad::ClampI32( int64_t( sub->GetX() ) + x ), lilypad::ClampI32( int64_t( sub->GetY() ) + y ) );
			} );
		}

		lilypad::IXdgPopupParent *parent = lilypad::XdgSurface::TryFromSurface( root );
		if ( !parent )
			parent = lilypad::WlrLayerSurfaceV1::TryFromSurface( root );
		if ( parent )
			parent->ForEachPopupSurface( fn );
	}

	inline lilypad::WlSurface *ChildSurfaceAt( lilypad::WlSurface *root, double x, double y, double *sx, double *sy, const auto &visible )
	{
		lilypad::WlSurface *hit = nullptr;
		// Visit in paint order so the last matching surface wins.
		ForEachChildSurface( root, [&]( lilypad::WlSurface *child, int32_t ox, int32_t oy )
		{
			double cx = x - ox;
			double cy = y - oy;
			if ( cx < 0 || cy < 0 || cx >= child->GetWidth() || cy >= child->GetHeight() )
				return;
			if ( !visible( child ) )
				return;
			if ( child->GetCurrent().inputRegion.ContainsPoint( int32_t( cx ), int32_t( cy ) ) )
			{
				hit = child;
				*sx = cx;
				*sy = cy;
			}
		} );
		return hit;
	}
}
