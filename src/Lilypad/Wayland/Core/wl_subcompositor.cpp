#include <Lilypad/Wayland/Core/wl_subcompositor.h>

#include <algorithm>

namespace lilypad
{

    namespace
    {

        void ClearCachedCommit( WlSurfacePendingState &state );

        template <typename T>
        void ClearCachedCommit( T &cached )
        {
            if ( !cached )
                return;

            ClearCachedCommit( *cached );
            cached.reset();
        }

        void ClearCachedCommit( WlSurfacePendingState &state )
        {
            for ( WlSubsurfaceEntry &entry : state.subsurfacesBelow )
                ClearCachedCommit( entry.cachedCommit );
            for ( WlSubsurfaceEntry &entry : state.subsurfacesAbove )
                ClearCachedCommit( entry.cachedCommit );

            WlSurface::DestroyFrameCallbacks( state.frameCallbacks );
            WlSurface::DiscardPresentationFeedbacks( state.presentationFeedbacks );
            state.commitStates.clear();
        }

        template <typename Fn>
        void VisitSnapshottedCommits( WlSurfacePendingState &state, const WlSubsurface *target, Fn &&fn )
        {
            auto visit = [&]( std::vector<WlSubsurfaceEntry> &entries )
            {
                for ( WlSubsurfaceEntry &entry : entries )
                {
                    if ( !entry.cachedCommit )
                        continue;

                    if ( entry.subsurface == target )
                        fn( entry.cachedCommit );
                    else
                        VisitSnapshottedCommits( *entry.cachedCommit, target, fn );
                }
            };

            visit( state.subsurfacesBelow );
            visit( state.subsurfacesAbove );
        }

        std::optional<WlBuffer *> FindSnapshottedBuffer( const WlSurfacePendingState &state, const WlSubsurface *target )
        {
            auto search = [&]( const std::vector<WlSubsurfaceEntry> &entries ) -> std::optional<WlBuffer *>
            {
                for ( const WlSubsurfaceEntry &entry : entries )
                {
                    if ( !entry.cachedCommit )
                        continue;

                    if ( entry.subsurface == target && entry.cachedCommit->newBuffer )
                        return entry.cachedCommit->state.buffer.get();

                    if ( std::optional<WlBuffer *> found = FindSnapshottedBuffer( *entry.cachedCommit, target ) )
                        return found;
                }
                return std::nullopt;
            };

            if ( std::optional<WlBuffer *> found = search( state.subsurfacesBelow ) )
                return found;
            return search( state.subsurfacesAbove );
        }

        void MergeCachedCommit( WlSurfacePendingState &dst, WlSurfacePendingState &&src )
        {
            bool geometryInvalidated =
                dst.state.scale != src.state.scale ||
                dst.state.transform != src.state.transform;

            if ( src.newBuffer )
            {
                auto bufferWidth = []( const WlSurfacePendingState &s ) -> u32
                {
                    return s.state.buffer ? s.state.buffer->TextureRef().GetWidth() : 0;
                };
                auto bufferHeight = []( const WlSurfacePendingState &s ) -> u32
                {
                    return s.state.buffer ? s.state.buffer->TextureRef().GetHeight() : 0;
                };

                if ( dst.newBuffer &&
                     ( bufferWidth( dst ) != bufferWidth( src ) || bufferHeight( dst ) != bufferHeight( src ) ) )
                {
                    geometryInvalidated = true;
                }

                WlSurface::DiscardPresentationFeedbacks( dst.presentationFeedbacks );
                dst.state.buffer = std::move( src.state.buffer );
                dst.newBuffer = true;
            }

            dst.state.dx = ClampI32( i64( dst.state.dx ) + i64( src.state.dx ) );
            dst.state.dy = ClampI32( i64( dst.state.dy ) + i64( src.state.dy ) );

            if ( geometryInvalidated )
            {
                dst.state.surfaceDamage = Region::Max;
                dst.state.bufferDamage = Region::Max;
            }
            else
            {
                dst.state.surfaceDamage.Union( src.state.surfaceDamage );
                dst.state.bufferDamage.Union( src.state.bufferDamage );
            }

            dst.state.opaqueRegion = std::move( src.state.opaqueRegion );
            dst.state.inputRegion = std::move( src.state.inputRegion );
            dst.state.scale = src.state.scale;
            dst.state.transform = src.state.transform;

            for ( Rc<WlCallback> &cb : src.frameCallbacks )
                dst.frameCallbacks.emplace_back( std::move( cb ) );
            src.frameCallbacks.clear();

            for ( Rc<WpPresentationFeedback> &fb : src.presentationFeedbacks )
                dst.presentationFeedbacks.emplace_back( std::move( fb ) );
            src.presentationFeedbacks.clear();

            if ( src.newBuffer && !dst.state.buffer )
                WlSurface::DiscardPresentationFeedbacks( dst.presentationFeedbacks );

            for ( std::unique_ptr<WlSurfaceCommitState> &dstState : dst.commitStates )
            {
                if ( !dstState )
                    continue;
                auto it = std::ranges::find_if( src.commitStates, [&]( const std::unique_ptr<WlSurfaceCommitState> &srcState )
                {
                    return srcState && srcState->GetKey() == dstState->GetKey();
                } );
                WlSurfaceCommitState *match = it != src.commitStates.end() ? it->get() : nullptr;
                dstState->MergeFrom( match, src.newBuffer );
                if ( match )
                    it->reset();
            }
            for ( std::unique_ptr<WlSurfaceCommitState> &srcState : src.commitStates )
            {
                if ( srcState )
                    dst.commitStates.push_back( std::move( srcState ) );
            }
            src.commitStates.clear();

            std::vector<std::pair<WlSubsurface *, std::unique_ptr<WlSurfacePendingState>>> priorSnapshots;
            auto collectPrior = [&]( std::vector<WlSubsurfaceEntry> &entries )
            {
                for ( WlSubsurfaceEntry &entry : entries )
                {
                    if ( entry.cachedCommit )
                        priorSnapshots.emplace_back( entry.subsurface, std::move( entry.cachedCommit ) );
                }
            };
            collectPrior( dst.subsurfacesBelow );
            collectPrior( dst.subsurfacesAbove );

            auto mergeSnapshots = [&]( std::vector<WlSubsurfaceEntry> &entries )
            {
                for ( WlSubsurfaceEntry &entry : entries )
                {
                    auto it = std::ranges::find_if( priorSnapshots, [&]( const auto &item )
                    {
                        return item.first == entry.subsurface;
                    } );
                    if ( it == priorSnapshots.end() )
                        continue;

                    std::unique_ptr<WlSurfacePendingState> prior = std::move( it->second );
                    priorSnapshots.erase( it );

                    if ( entry.cachedCommit )
                        MergeCachedCommit( *prior, std::move( *entry.cachedCommit ) );
                    entry.cachedCommit = std::move( prior );
                }
            };
            mergeSnapshots( src.subsurfacesBelow );
            mergeSnapshots( src.subsurfacesAbove );

            for ( auto &[sub, prior] : priorSnapshots )
                ClearCachedCommit( prior );

            dst.subsurfacesBelow = std::move( src.subsurfacesBelow );
            dst.subsurfacesAbove = std::move( src.subsurfacesAbove );
        }

        void ForEachSurfaceAt( WlSurface *surface, i64 ox, i64 oy, const std::function<void( WlSurface *, i32, i32 )> &fn )
        {
            if ( !surface || !surface->HasBuffer() )
                return;

            for ( WlSubsurface *sub : surface->GetCurrentSubsurfacesBelow() )
            {
                if ( sub->IsLinkedTo( surface ) )
                    ForEachSurfaceAt( sub->GetSurface(), ox + sub->GetX(), oy + sub->GetY(), fn );
            }

            fn( surface, ClampI32( ox ), ClampI32( oy ) );

            for ( WlSubsurface *sub : surface->GetCurrentSubsurfacesAbove() )
            {
                if ( sub->IsLinkedTo( surface ) )
                    ForEachSurfaceAt( sub->GetSurface(), ox + sub->GetX(), oy + sub->GetY(), fn );
            }
        }

        void AccumulateExtents( const WlSurface *surface, i64 ox, i64 oy, bool &hasBounds, i64 &minX, i64 &minY, i64 &maxX, i64 &maxY )
        {
            if ( !surface || !surface->HasBuffer() )
                return;

            i64 width = surface->GetWidth();
            i64 height = surface->GetHeight();
            if ( width > 0 && height > 0 )
            {
                if ( !hasBounds )
                {
                    minX = ox;
                    minY = oy;
                    maxX = ox + width;
                    maxY = oy + height;
                    hasBounds = true;
                }
                else
                {
                    minX = std::min( minX, ox );
                    minY = std::min( minY, oy );
                    maxX = std::max( maxX, ox + width );
                    maxY = std::max( maxY, oy + height );
                }
            }

            for ( const WlSubsurface *sub : surface->GetCurrentSubsurfacesBelow() )
            {
                if ( sub->IsLinkedTo( surface ) )
                    AccumulateExtents( sub->GetSurface(), ox + sub->GetX(), oy + sub->GetY(), hasBounds, minX, minY, maxX, maxY );
            }
            for ( const WlSubsurface *sub : surface->GetCurrentSubsurfacesAbove() )
            {
                if ( sub->IsLinkedTo( surface ) )
                    AccumulateExtents( sub->GetSurface(), ox + sub->GetX(), oy + sub->GetY(), hasBounds, minX, minY, maxX, maxY );
            }
        }

    }

    void WlSurface::ForEachSurface( const std::function<void( WlSurface *, i32, i32 )> &fn )
    {
        ForEachSurfaceAt( this, 0, 0, fn );
    }

    SurfaceBox WlSurface::GetExtents() const
    {
        bool hasBounds = false;
        i64 minX = 0;
        i64 minY = 0;
        i64 maxX = 0;
        i64 maxY = 0;
        AccumulateExtents( this, 0, 0, hasBounds, minX, minY, maxX, maxY );
        if ( !hasBounds )
            return {};

        return {
            ClampI32( minX ),
            ClampI32( minY ),
            ClampI32( maxX - minX ),
            ClampI32( maxY - minY ),
        };
    }

    void WlSurface::SnapshotSubsurfaces( WlSurfacePendingState &commit )
    {
        commit.subsurfacesBelow.reserve( m_pendingSubsurfacesBelow.size() );
        for ( WlSubsurface *sub : m_pendingSubsurfacesBelow )
            commit.subsurfacesBelow.emplace_back( PrivateRc<WaylandResource>{ sub }, sub, sub->GetPendingX(), sub->GetPendingY(), sub->TakeCachedCommit() );

        commit.subsurfacesAbove.reserve( m_pendingSubsurfacesAbove.size() );
        for ( WlSubsurface *sub : m_pendingSubsurfacesAbove )
            commit.subsurfacesAbove.emplace_back( PrivateRc<WaylandResource>{ sub }, sub, sub->GetPendingX(), sub->GetPendingY(), sub->TakeCachedCommit() );
    }

    void WlSurface::ApplySubsurfaces( WlSurfacePendingState &commit )
    {
        std::vector<WlSubsurface *> oldBelow = std::move( m_currentSubsurfacesBelow );
        std::vector<WlSubsurface *> oldAbove = std::move( m_currentSubsurfacesAbove );

        bool posChanged = false;
        auto applyList = [&]( std::vector<WlSubsurfaceEntry> &entries, std::vector<WlSubsurface *> &dest )
        {
            for ( WlSubsurfaceEntry &entry : entries )
            {
                if ( !entry.subsurface || !entry.subsurface->IsLinkedTo( this ) )
                    continue;

                if ( entry.subsurface->GetX() != entry.x || entry.subsurface->GetY() != entry.y )
                    posChanged = true;
                entry.subsurface->SetCurrentPosition( entry.x, entry.y );
                dest.push_back( entry.subsurface );
            }
        };

        auto notifyList = [&]( std::vector<WlSubsurfaceEntry> &entries )
        {
            for ( WlSubsurfaceEntry &entry : entries )
            {
                if ( entry.subsurface && entry.subsurface->IsLinkedTo( this ) )
                    entry.subsurface->OnParentCommit( std::move( entry.cachedCommit ) );
                else
                    ClearCachedCommit( entry.cachedCommit );
            }
            entries.clear();
        };

        applyList( commit.subsurfacesBelow, m_currentSubsurfacesBelow );
        applyList( commit.subsurfacesAbove, m_currentSubsurfacesAbove );

        m_subsurfacesChanged = posChanged || m_currentSubsurfacesBelow != oldBelow || m_currentSubsurfacesAbove != oldAbove;

        notifyList( commit.subsurfacesBelow );
        notifyList( commit.subsurfacesAbove );
    }


    WlSubsurface::WlSubsurface( WaylandResourceDesc desc, WlSurface *surface, WlSurface *parent )
        : WaylandResource{ desc }
        , IWaylandSurfaceRole{ surface, k_RoleName }
        , m_surface{ surface }
        , m_parent{ parent }
    {
        m_parent->AddObserver( this );
        m_parent->m_pendingSubsurfacesAbove.push_back( this );
    }

    WlSubsurface *WlSubsurface::TryFromSurface( WlSurface *surface )
    {
        return surface ? surface->TryGetRole<WlSubsurface>() : nullptr;
    }

    const WlSubsurface *WlSubsurface::TryFromSurface( const WlSurface *surface )
    {
        return surface ? surface->TryGetRole<WlSubsurface>() : nullptr;
    }

    void WlSubsurface::OnResourceDestroyed()
    {
        Unlink( true );
    }

    std::optional<WlBuffer *> WlSubsurface::GetCachedBuffer() const
    {
        if ( m_cachedCommit && m_cachedCommit->newBuffer )
            return m_cachedCommit->state.buffer.get();

        for ( const WlSubsurface *anc = TryFromSurface( m_parent ); anc; anc = TryFromSurface( anc->m_parent ) )
        {
            if ( !anc->m_cachedCommit )
                continue;

            if ( std::optional<WlBuffer *> found = FindSnapshottedBuffer( *anc->m_cachedCommit, this ) )
                return found;
        }

        return std::nullopt;
    }

    std::unique_ptr<WlSurfacePendingState> WlSubsurface::TakeCachedCommit()
    {
        if ( !m_cachedCommit )
            return nullptr;

        auto snapshot = std::make_unique<WlSurfacePendingState>( std::move( *m_cachedCommit ) );
        m_cachedCommit.reset();
        return snapshot;
    }

    bool WlSubsurface::OnClientCommit()
    {
        if ( !IsLinked() )
            return false;

        if ( IsEffectivelySynchronized() )
        {
            WlSurfacePendingState pending = m_surface->TakePending();
            if ( m_cachedCommit )
                MergeCachedCommit( *m_cachedCommit, std::move( pending ) );
            else
                m_cachedCommit.emplace( std::move( pending ) );
            return true;
        }

        if ( m_cachedCommit )
        {
            WlSurfacePendingState combined = std::move( *m_cachedCommit );
            m_cachedCommit.reset();
            MergeCachedCommit( combined, m_surface->TakePending() );
            m_surface->ApplyState( std::move( combined ) );
            return true;
        }

        return false;
    }

    void WlSubsurface::OnSurfaceDestroyed()
    {
        Unlink( false );
    }

    void WlSubsurface::OnSurfaceDestroyed( WlSurface & )
    {
        Unlink( true );
    }

    void WlSubsurface::wire_set_position( i32 x, i32 y )
    {
        if ( !IsLinked() )
            return;

        m_pendingX = x;
        m_pendingY = y;
    }

    void WlSubsurface::wire_place_above( wl_resource *sibling_resource )
    {
        if ( !PlaceRelative( sibling_resource, true ) )
        {
            wl_resource_post_error( m_resource, WL_SUBSURFACE_ERROR_BAD_SURFACE,
                "place_above: wl_surface@%u is not a parent or sibling",
                wl_resource_get_id( sibling_resource ) );
        }
    }

    void WlSubsurface::wire_place_below( wl_resource *sibling_resource )
    {
        if ( !PlaceRelative( sibling_resource, false ) )
        {
            wl_resource_post_error( m_resource, WL_SUBSURFACE_ERROR_BAD_SURFACE,
                "place_below: wl_surface@%u is not a parent or sibling",
                wl_resource_get_id( sibling_resource ) );
        }
    }

    void WlSubsurface::wire_set_sync()
    {
        if ( !IsLinked() )
            return;

        m_synchronized = true;
    }

    void WlSubsurface::wire_set_desync()
    {
        if ( !IsLinked() || !m_synchronized )
            return;

        m_synchronized = false;
        if ( !IsEffectivelySynchronized() )
        {
            FlushCachedCommits();
            FlushDesyncedChildren();
        }
    }

    bool WlSubsurface::IsEffectivelySynchronized() const
    {
        const WlSubsurface *cur = this;
        while ( cur )
        {
            if ( cur->m_synchronized )
                return true;

            cur = TryFromSurface( cur->m_parent );
        }
        return false;
    }

    void WlSubsurface::OnParentCommit( std::unique_ptr<WlSurfacePendingState> snapshot )
    {
        if ( !IsLinked() )
        {
            ClearCachedCommit( snapshot );
            return;
        }

        if ( snapshot )
            m_surface->ApplyState( std::move( *snapshot ) );
    }

    void WlSubsurface::UnlinkParent()
    {
        if ( m_parent )
        {
            for ( WlSubsurface *anc = TryFromSurface( m_parent ); anc; anc = TryFromSurface( anc->m_parent ) )
            {
                if ( anc->m_cachedCommit )
                    VisitSnapshottedCommits( *anc->m_cachedCommit, this, []( auto &c ) { ClearCachedCommit( c ); } );
            }

            std::erase( m_parent->m_pendingSubsurfacesBelow, this );
            std::erase( m_parent->m_pendingSubsurfacesAbove, this );
            std::erase( m_parent->m_currentSubsurfacesBelow, this );
            std::erase( m_parent->m_currentSubsurfacesAbove, this );
            m_parent->RemoveObserver( this );
            m_parent = nullptr;
        }

        ClearCachedCommit( m_cachedCommit );
    }

    void WlSubsurface::FlushDesyncedChildrenOf( WlSurface *surface )
    {
        if ( !surface || !surface->IsAlive() )
            return;

        PrivateRc<WlSurface> surfaceRef = surface;
        std::vector<PrivateRc<WlSubsurface>> refs;
        refs.reserve( surface->m_pendingSubsurfacesBelow.size() + surface->m_pendingSubsurfacesAbove.size() );
        for ( WlSubsurface *child : surface->m_pendingSubsurfacesBelow )
            refs.emplace_back( child );
        for ( WlSubsurface *child : surface->m_pendingSubsurfacesAbove )
            refs.emplace_back( child );

        for ( const PrivateRc<WlSubsurface> &child : refs )
        {
            if ( surface->IsAlive() && child->IsLinkedTo( surface ) && !child->IsEffectivelySynchronized() )
            {
                child->FlushCachedCommits();
                FlushDesyncedChildrenOf( child->GetSurface() );
            }
        }
    }

    void WlSubsurface::Unlink( bool applyCached )
    {
        PrivateRc<WlSurface> surface = m_surface;
        std::optional<WlSurfacePendingState> cached;
        if ( applyCached )
        {
            auto mergeIntoCached = [&]( WlSurfacePendingState &&src )
            {
                if ( cached )
                    MergeCachedCommit( *cached, std::move( src ) );
                else
                    cached.emplace( std::move( src ) );
            };

            std::vector<WlSubsurface *> ancestors;
            for ( WlSubsurface *anc = TryFromSurface( m_parent ); anc; anc = TryFromSurface( anc->m_parent ) )
                ancestors.push_back( anc );

            // Walk outermost ancestor first so snapshotted commits merge in chronological order.
            for ( auto it = ancestors.rbegin(); it != ancestors.rend(); ++it )
            {
                if ( ( *it )->m_cachedCommit )
                {
                    VisitSnapshottedCommits( *( *it )->m_cachedCommit, this, [&]( auto &c )
                    {
                        mergeIntoCached( std::move( *c ) );
                        c.reset();
                    } );
                }
            }

            if ( m_cachedCommit )
            {
                mergeIntoCached( std::move( *m_cachedCommit ) );
                m_cachedCommit.reset();
            }
        }
        UnlinkParent();

        if ( cached )
        {
            if ( surface && surface->IsAlive() )
                surface->ApplyState( std::move( *cached ) );
            else
                ClearCachedCommit( *cached );
        }

        DetachRole();
        m_surface = nullptr;

        if ( applyCached && surface && surface->IsAlive() )
            FlushDesyncedChildrenOf( surface.get() );

        if ( surface )
            surface->NotifyUnmapped();
    }

    void WlSubsurface::FlushCachedCommits()
    {
        if ( !m_cachedCommit || !IsLinked() )
            return;

        WlSurfacePendingState commit = std::move( *m_cachedCommit );
        m_cachedCommit.reset();

        m_surface->ApplyState( std::move( commit ) );
    }

    void WlSubsurface::FlushDesyncedChildren()
    {
        if ( !IsLinked() )
            return;

        PrivateRc<WlSubsurface> self = this;
        FlushDesyncedChildrenOf( m_surface );
    }

    bool WlSubsurface::PlaceRelative( wl_resource *sibling_resource, bool above )
    {
        if ( !IsLinked() )
            return true;

        WlSurface *siblingSurface = WaylandResource::FromWlResource<WlSurface>( sibling_resource );
        if ( !siblingSurface )
            return false;

        std::vector<WlSubsurface *> *targetList = nullptr;
        std::vector<WlSubsurface *>::iterator insertPos;

        if ( siblingSurface == m_parent )
        {
            std::erase( m_parent->m_pendingSubsurfacesBelow, this );
            std::erase( m_parent->m_pendingSubsurfacesAbove, this );
            if ( above )
            {
                targetList = &m_parent->m_pendingSubsurfacesAbove;
                insertPos = targetList->begin();
            }
            else
            {
                targetList = &m_parent->m_pendingSubsurfacesBelow;
                insertPos = targetList->end();
            }
        }
        else
        {
            auto findIn = [&]( std::vector<WlSubsurface *> &list ) -> std::vector<WlSubsurface *>::iterator
            {
                return std::ranges::find_if( list, [&]( WlSubsurface *candidate )
                {
                    return candidate != this && candidate->m_surface == siblingSurface;
                } );
            };

            auto it = findIn( m_parent->m_pendingSubsurfacesBelow );
            if ( it != m_parent->m_pendingSubsurfacesBelow.end() )
            {
                targetList = &m_parent->m_pendingSubsurfacesBelow;
            }
            else
            {
                it = findIn( m_parent->m_pendingSubsurfacesAbove );
                if ( it == m_parent->m_pendingSubsurfacesAbove.end() )
                    return false;
                targetList = &m_parent->m_pendingSubsurfacesAbove;
            }

            // Re-find sibling after erasing since erasing from targetList invalidates it.
            WlSubsurface *sibling = *it;
            std::erase( m_parent->m_pendingSubsurfacesBelow, this );
            std::erase( m_parent->m_pendingSubsurfacesAbove, this );
            insertPos = std::ranges::find( *targetList, sibling );
            if ( above )
                ++insertPos;
        }

        targetList->insert( insertPos, this );
        return true;
    }


    void WlSubcompositor::wire_get_subsurface( u32 id, wl_resource *surface_resource, wl_resource *parent_resource )
    {
        WlSurface *surface = WaylandResource::FromWlResource<WlSurface>( surface_resource );
        WlSurface *parent = WaylandResource::FromWlResource<WlSurface>( parent_resource );

        if ( !surface || !surface->CanSetRole( WlSubsurface::k_RoleName ) )
        {
            wl_resource_post_error( m_resource, WL_SUBCOMPOSITOR_ERROR_BAD_SURFACE,
                "wl_surface@%u already has a role", wl_resource_get_id( surface_resource ) );
            return;
        }

        if ( !parent )
        {
            wl_resource_post_error( m_resource, WL_SUBCOMPOSITOR_ERROR_BAD_PARENT,
                "wl_subsurface parent surface is already destroyed" );
            return;
        }

        for ( WlSurface *ancestor = parent; ancestor; )
        {
            if ( ancestor == surface )
            {
                wl_resource_post_error( m_resource, WL_SUBCOMPOSITOR_ERROR_BAD_PARENT,
                    "wl_subsurface cannot be a parent of itself or its ancestor" );
                return;
            }

            WlSubsurface *sub = WlSubsurface::TryFromSurface( ancestor );
            ancestor = sub ? sub->GetParent() : nullptr;
        }

        WaylandResource::Create<WlSubsurface>( GetClient(), m_version, id, surface, parent );
    }

}
