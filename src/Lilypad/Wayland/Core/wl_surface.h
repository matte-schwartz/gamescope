#pragma once

#include <Lilypad/Wayland/Core/wl_buffer.h>
#include <Lilypad/Wayland/Core/wl_callback.h>
#include <Lilypad/Wayland/Core/wl_region.h>
#include <Lilypad/Wayland/Utils/WaylandRole.h>
#include <Lilypad/Wayland/WP/wp_presentation.h>
#include <Lilypad/Utils/ObserverList.h>
#include <Lilypad/Utils/Region.h>

#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace lilypad
{

    class WlSurface;
    class WlSubsurface;
    struct WlSurfacePendingState;

    struct WlSurfaceCommitState
    {
        virtual ~WlSurfaceCommitState() = default;
        virtual const void *GetKey() const = 0;
        virtual void MergeFrom( WlSurfaceCommitState *newer, bool newBuffer ) = 0;
        virtual void Apply( WlSurface &surface ) = 0;
    };

    struct SurfaceBox
    {
        i32 x = 0;
        i32 y = 0;
        i32 width = 0;
        i32 height = 0;

        bool operator==( const SurfaceBox & ) const = default;
        bool IsEmpty() const { return width <= 0 || height <= 0; }
    };

    struct WlSubsurfaceEntry
    {
        PrivateRc<WaylandResource> ref;
        WlSubsurface *subsurface = nullptr;
        i32 x = 0;
        i32 y = 0;
        std::unique_ptr<WlSurfacePendingState> cachedCommit;

        WlSubsurfaceEntry( PrivateRc<WaylandResource> ref, WlSubsurface *subsurface, i32 x, i32 y, std::unique_ptr<WlSurfacePendingState> cachedCommit );
        WlSubsurfaceEntry( WlSubsurfaceEntry && ) noexcept;
        WlSubsurfaceEntry &operator=( WlSubsurfaceEntry && ) noexcept;
        ~WlSubsurfaceEntry();
    };

    class IWlSurfaceObserver
    {
    public:
        virtual ~IWlSurfaceObserver() = default;
        virtual bool ValidateCommit( WlSurface &, WlBuffer * ) { return true; }
        virtual void OnTakePending( WlSurface &, WlSurfacePendingState & ) {}
        virtual void OnSyncCommit( WlSurface & ) {}
        virtual void OnCommit( WlSurface & ) {}
        virtual void OnUnmapped( WlSurface & ) {}
        virtual void OnSurfaceDestroyed( WlSurface & ) {}
    };

    struct WlSurfaceState
    {
        Rc<WlBuffer> buffer;
        i32 dx = 0;
        i32 dy = 0;

        Region surfaceDamage;
        Region bufferDamage;

        Region opaqueRegion;
        Region inputRegion = Region::Max;

        i32 scale = 1;
        i32 transform = WL_OUTPUT_TRANSFORM_NORMAL;
    };

    struct WlSurfacePendingState
    {
        WlSurfaceState state;
        bool newBuffer = false;
        std::vector<Rc<WlCallback>> frameCallbacks;
        std::vector<Rc<WpPresentationFeedback>> presentationFeedbacks;
        std::vector<WlSubsurfaceEntry> subsurfacesBelow;
        std::vector<WlSubsurfaceEntry> subsurfacesAbove;
        std::vector<std::unique_ptr<WlSurfaceCommitState>> commitStates;
    };

    inline WlSubsurfaceEntry::WlSubsurfaceEntry( PrivateRc<WaylandResource> ref_, WlSubsurface *subsurface_, i32 x_, i32 y_, std::unique_ptr<WlSurfacePendingState> cachedCommit_ )
        : ref{ std::move( ref_ ) }
        , subsurface{ subsurface_ }
        , x{ x_ }
        , y{ y_ }
        , cachedCommit{ std::move( cachedCommit_ ) }
    {
    }
    inline WlSubsurfaceEntry::WlSubsurfaceEntry( WlSubsurfaceEntry && ) noexcept = default;
    inline WlSubsurfaceEntry &WlSubsurfaceEntry::operator=( WlSubsurfaceEntry && ) noexcept = default;
    inline WlSubsurfaceEntry::~WlSubsurfaceEntry() = default;

    class WlSurface : public WaylandResource, public WaylandRoleHaver
    {
    public:
        WL_PROTO_DEFINE( wl_surface, 6 );
        WL_PROTO_DEFAULT_CONSTRUCTOR();

        static WlSurface *TryFromResource( wl_resource *resource )
        {
            return WaylandResource::TryFromWlResource<WlSurface>( resource );
        }

        void SetUserData( void *data ) { m_userData = data; }
        void *GetUserData() const { return m_userData; }

        void OnResourceDestroyed() override
        {
            if ( m_role )
                m_role->OnSurfaceDestroyed();

            m_observers.Notify( [&]( IWlSurfaceObserver &observer )
            {
                observer.OnSurfaceDestroyed( *this );
            } );

            DestroyFrameCallbacks( m_pendingFrameCallbacks );
            DestroyFrameCallbacks( m_frameCallbacks );
            DiscardPresentationFeedbacks( m_pendingPresentationFeedbacks );
            DiscardPresentationFeedbacks( m_presentationFeedbacks );

            // Release buffers now since the C++ object can outlive its wl_resource.
            m_pendingBuffer = nullptr;
            m_newBuffer = false;
            m_pendingSubsurfacesBelow.clear();
            m_pendingSubsurfacesAbove.clear();
            m_currentSubsurfacesBelow.clear();
            m_currentSubsurfacesAbove.clear();
            m_pending = {};
            m_current = {};
        }

        void AddObserver( IWlSurfaceObserver *observer )
        {
            m_observers.Add( observer );
        }

        void RemoveObserver( IWlSurfaceObserver *observer )
        {
            m_observers.Remove( observer );
        }

        void wire_attach( wl_resource *buffer, i32 x, i32 y )
        {
            if ( m_version >= WL_SURFACE_OFFSET_SINCE_VERSION )
            {
                if ( x != 0 || y != 0 )
                {
                    wl_resource_post_error( m_resource, WL_SURFACE_ERROR_INVALID_OFFSET, "attach offset must be zero, use wl_surface.offset" );
                    return;
                }
            }
            else
            {
                m_pending.dx = x;
                m_pending.dy = y;
            }

            assert( !buffer || wl_resource_instance_of( buffer, &wl_buffer_interface, &WlBuffer::Implementation ) );
            m_pendingBuffer = WaylandResource::FromWlResource<WlBuffer>( buffer );
            m_newBuffer = true;
        }

        void wire_damage( i32 x, i32 y, i32 width, i32 height )
        {
            if ( width <= 0 || height <= 0 )
                return;

            m_pending.surfaceDamage.Union( Region{ x, y, static_cast<u32>( width ), static_cast<u32>( height ) } );
        }

        void wire_frame( u32 callback )
        {
            if ( WlCallback *object = WaylandResource::Create<WlCallback>( GetClient(), 1u, callback ) )
                m_pendingFrameCallbacks.emplace_back( object );
        }

        void wire_set_opaque_region( wl_resource *region )
        {
            WlRegion *object = WaylandResource::FromWlResource<WlRegion>( region );
            m_pending.opaqueRegion = object ? object->GetRegion() : Region{};
        }

        void wire_set_input_region( wl_resource *region )
        {
            WlRegion *object = WaylandResource::FromWlResource<WlRegion>( region );
            m_pending.inputRegion = object ? object->GetRegion() : Region::Max;
        }

        WlSurfacePendingState TakePending()
        {
            WlSurfacePendingState commit;
            commit.newBuffer = std::exchange( m_newBuffer, false );
            if ( commit.newBuffer )
                commit.state.buffer = Rc<WlBuffer>{ std::exchange( m_pendingBuffer, nullptr ).get() };

            commit.state.dx = std::exchange( m_pending.dx, 0 );
            commit.state.dy = std::exchange( m_pending.dy, 0 );
            commit.state.surfaceDamage = std::exchange( m_pending.surfaceDamage, Region{} );
            commit.state.bufferDamage = std::exchange( m_pending.bufferDamage, Region{} );

            commit.state.opaqueRegion = m_pending.opaqueRegion;
            commit.state.inputRegion = m_pending.inputRegion;
            commit.state.scale = m_pending.scale;
            commit.state.transform = m_pending.transform;

            commit.frameCallbacks = std::move( m_pendingFrameCallbacks );
            m_pendingFrameCallbacks.clear();

            commit.presentationFeedbacks = std::move( m_pendingPresentationFeedbacks );
            m_pendingPresentationFeedbacks.clear();

            SnapshotSubsurfaces( commit );
            m_observers.Notify( [&]( IWlSurfaceObserver &observer )
            {
                observer.OnTakePending( *this, commit );
            } );
            return commit;
        }

        void ApplyState( WlSurfacePendingState &&commit )
        {
            PrivateRc<WlSurface> self{ this };

            if ( commit.newBuffer )
            {
                DiscardPresentationFeedbacks( m_presentationFeedbacks );
                m_current.buffer = std::move( commit.state.buffer );
                ++m_bufferSerial;
            }

            m_current.dx = commit.state.dx;
            m_current.dy = commit.state.dy;
            m_current.surfaceDamage = std::move( commit.state.surfaceDamage );
            m_current.bufferDamage = std::move( commit.state.bufferDamage );

            m_current.opaqueRegion = commit.state.opaqueRegion;
            m_current.inputRegion = commit.state.inputRegion;
            m_current.scale = commit.state.scale;
            m_current.transform = commit.state.transform;

            for ( Rc<WlCallback> &callback : commit.frameCallbacks )
                m_frameCallbacks.emplace_back( std::move( callback ) );
            commit.frameCallbacks.clear();

            for ( Rc<WpPresentationFeedback> &feedback : commit.presentationFeedbacks )
                m_presentationFeedbacks.emplace_back( std::move( feedback ) );
            commit.presentationFeedbacks.clear();

            if ( commit.newBuffer && !m_current.buffer )
                DiscardPresentationFeedbacks( m_presentationFeedbacks );

            ApplySubsurfaces( commit );

            if ( m_role && IsAlive() )
                m_role->OnCommit();

            for ( std::unique_ptr<WlSurfaceCommitState> &state : commit.commitStates )
            {
                if ( !IsAlive() )
                    break;
                if ( state )
                    state->Apply( *this );
            }
            commit.commitStates.clear();

            if ( !IsAlive() )
                return;

            // Update surface-synced protocol state before OnCommit consumers inspect it.
            auto isAlive = [this] { return IsAlive(); };
            m_observers.NotifyWhile( isAlive, [&]( IWlSurfaceObserver &observer )
            {
                observer.OnSyncCommit( *this );
            } );
            m_observers.NotifyWhile( isAlive, [&]( IWlSurfaceObserver &observer )
            {
                observer.OnCommit( *this );
            } );
            m_subsurfacesChanged = false;
        }

        void wire_destroy()
        {
            if ( m_role )
            {
                wl_resource_post_error( m_resource, WL_SURFACE_ERROR_DEFUNCT_ROLE_OBJECT,
                    "wl_surface was destroyed before its role object" );
                return;
            }

            DestroyResource();
        }

        void wire_commit()
        {
            WlBuffer *effectiveBuffer = nullptr;
            if ( m_newBuffer )
                effectiveBuffer = m_pendingBuffer.get();
            else if ( std::optional<WlBuffer *> cached = m_role ? m_role->GetCachedBuffer() : std::nullopt )
                effectiveBuffer = *cached;
            else
                effectiveBuffer = m_current.buffer.get();

            const bool checkScale = HasRole() && !HasRole( "wl_pointer-cursor" );
            if ( checkScale && effectiveBuffer && m_pending.scale > 1 )
            {
                const TextureImport &tex = effectiveBuffer->TextureRef();
                const u32 scale = static_cast<u32>( m_pending.scale );
                if ( ( tex.GetWidth() % scale ) != 0 || ( tex.GetHeight() % scale ) != 0 )
                {
                    wl_resource_post_error( m_resource, WL_SURFACE_ERROR_INVALID_SIZE,
                        "buffer size %ux%u is not a multiple of buffer scale %d",
                        tex.GetWidth(), tex.GetHeight(), m_pending.scale );
                    return;
                }
            }

            // Validate this request before a synchronized subsurface can cache or merge it.
            bool valid = true;
            m_observers.NotifyWhile( [&] { return valid; }, [&]( IWlSurfaceObserver &observer )
            {
                valid = observer.ValidateCommit( *this, m_newBuffer ? m_pendingBuffer.get() : nullptr );
            } );
            if ( !valid )
                return;

            if ( m_role && m_role->OnClientCommit() )
                return;

            ApplyState( TakePending() );
        }

        void wire_set_buffer_transform( i32 transform )
        {
            if ( transform < WL_OUTPUT_TRANSFORM_NORMAL || transform > WL_OUTPUT_TRANSFORM_FLIPPED_270 )
            {
                wl_resource_post_error( m_resource, WL_SURFACE_ERROR_INVALID_TRANSFORM, "invalid buffer transform %d", transform );
                return;
            }

            m_pending.transform = transform;
        }

        void wire_set_buffer_scale( i32 scale )
        {
            if ( scale <= 0 )
            {
                wl_resource_post_error( m_resource, WL_SURFACE_ERROR_INVALID_SCALE, "invalid buffer scale %d", scale );
                return;
            }

            m_pending.scale = scale;
        }

        void wire_damage_buffer( i32 x, i32 y, i32 width, i32 height )
        {
            if ( width <= 0 || height <= 0 )
                return;

            m_pending.bufferDamage.Union( Region{ x, y, static_cast<u32>( width ), static_cast<u32>( height ) } );
        }

        void wire_offset( i32 x, i32 y )
        {
            m_pending.dx = x;
            m_pending.dy = y;
        }

        void SendFrameDone( u32 time )
        {
            std::vector<Rc<WlCallback>> callbacks = std::move( m_frameCallbacks );
            m_frameCallbacks.clear();

            for ( const Rc<WlCallback> &callback : callbacks )
                callback->SendDone( time );
        }

        void DropCurrentBuffer()
        {
            if ( m_current.buffer )
            {
                m_current.buffer = nullptr;
                ++m_bufferSerial;
            }
            DiscardPresentationFeedbacks( m_presentationFeedbacks );
        }

        void NotifyUnmapped()
        {
            if ( !IsAlive() )
                return;

            PrivateRc<WlSurface> self{ this };
            auto isAlive = [this] { return IsAlive(); };
            m_observers.NotifyWhile( isAlive, [&]( IWlSurfaceObserver &observer )
            {
                observer.OnUnmapped( *this );
            } );
        }

        void AddPendingPresentationFeedback( WpPresentationFeedback *feedback )
        {
            m_pendingPresentationFeedbacks.emplace_back( feedback );
        }

        std::vector<Rc<WpPresentationFeedback>> TakePresentationFeedbacks()
        {
            std::vector<Rc<WpPresentationFeedback>> feedbacks = std::move( m_presentationFeedbacks );
            m_presentationFeedbacks.clear();
            return feedbacks;
        }

        const WlSurfaceState &GetCurrent() const { return m_current; }
        const std::vector<WlSubsurface *> &GetCurrentSubsurfacesBelow() const { return m_currentSubsurfacesBelow; }
        const std::vector<WlSubsurface *> &GetCurrentSubsurfacesAbove() const { return m_currentSubsurfacesAbove; }

        // Reattaching the same wl_buffer can supply new content and synchronization points.
        u64 GetBufferSerial() const { return m_bufferSerial; }
        bool HasBuffer() const { return m_current.buffer != nullptr; }
        bool DidSubsurfacesChange() const { return m_subsurfacesChanged; }
        bool HasPendingOrCommittedBuffer() const
        {
            return m_current.buffer != nullptr || ( m_newBuffer && m_pendingBuffer != nullptr );
        }
        bool WillHaveBufferOnCommit() const
        {
            return m_newBuffer ? ( m_pendingBuffer != nullptr ) : ( m_current.buffer != nullptr );
        }

        i32 GetBufferWidth() const
        {
            return m_current.buffer ? static_cast<i32>( m_current.buffer->TextureRef().GetWidth() ) : 0;
        }

        i32 GetBufferHeight() const
        {
            return m_current.buffer ? static_cast<i32>( m_current.buffer->TextureRef().GetHeight() ) : 0;
        }

        bool IsTransformSwapped() const
        {
            return ( m_current.transform & WL_OUTPUT_TRANSFORM_90 ) != 0;
        }

        i32 GetWidth() const
        {
            if ( !m_current.buffer )
                return 0;

            i32 width = IsTransformSwapped() ? GetBufferHeight() : GetBufferWidth();
            return width / m_current.scale;
        }

        i32 GetHeight() const
        {
            if ( !m_current.buffer )
                return 0;

            i32 height = IsTransformSwapped() ? GetBufferWidth() : GetBufferHeight();
            return height / m_current.scale;
        }

        void ForEachSurface( const std::function<void( WlSurface *, i32, i32 )> &fn );
        SurfaceBox GetExtents() const;
        Region GetEffectiveInputRegion() const
        {
            i32 width = GetWidth();
            i32 height = GetHeight();
            if ( width <= 0 || height <= 0 )
                return {};

            return Region::Intersect(
                m_current.inputRegion,
                Region{ 0, 0, static_cast<u32>( width ), static_cast<u32>( height ) } );
        }

        Region GetEffectiveBufferDamage() const
        {
            if ( !m_current.buffer )
                return {};

            i32 bufW = GetBufferWidth();
            i32 bufH = GetBufferHeight();
            if ( bufW <= 0 || bufH <= 0 )
                return {};

            Region damage = m_current.bufferDamage;
            if ( !m_current.surfaceDamage.IsEmpty() )
            {
                Region clippedSurface = Region::Intersect(
                    m_current.surfaceDamage,
                    Region{ 0, 0, static_cast<u32>( std::max( GetWidth(), 0 ) ), static_cast<u32>( std::max( GetHeight(), 0 ) ) } );

                i64 scale = std::max( m_current.scale, 1 );
                bool swapped = IsTransformSwapped();
                i64 sw = swapped ? bufH : bufW;
                i64 sh = swapped ? bufW : bufH;

                std::span<const Box> rects = clippedSurface.GetRectangles();
                std::vector<Box> transformed;
                transformed.reserve( rects.size() );

                for ( const Box &rect : rects )
                {
                    i64 sx1 = static_cast<i64>( rect.x1 ) * scale;
                    i64 sy1 = static_cast<i64>( rect.y1 ) * scale;
                    i64 sx2 = static_cast<i64>( rect.x2 ) * scale;
                    i64 sy2 = static_cast<i64>( rect.y2 ) * scale;

                    i64 bx1 = sx1, by1 = sy1, bx2 = sx2, by2 = sy2;
                    switch ( m_current.transform )
                    {
                    case WL_OUTPUT_TRANSFORM_90:
                        bx1 = sy1;
                        by1 = sw - sx2;
                        bx2 = sy2;
                        by2 = sw - sx1;
                        break;
                    case WL_OUTPUT_TRANSFORM_180:
                        bx1 = sw - sx2;
                        by1 = sh - sy2;
                        bx2 = sw - sx1;
                        by2 = sh - sy1;
                        break;
                    case WL_OUTPUT_TRANSFORM_270:
                        bx1 = sh - sy2;
                        by1 = sx1;
                        bx2 = sh - sy1;
                        by2 = sx2;
                        break;
                    case WL_OUTPUT_TRANSFORM_FLIPPED:
                        bx1 = sw - sx2;
                        by1 = sy1;
                        bx2 = sw - sx1;
                        by2 = sy2;
                        break;
                    case WL_OUTPUT_TRANSFORM_FLIPPED_90:
                        bx1 = sy1;
                        by1 = sx1;
                        bx2 = sy2;
                        by2 = sx2;
                        break;
                    case WL_OUTPUT_TRANSFORM_FLIPPED_180:
                        bx1 = sx1;
                        by1 = sh - sy2;
                        bx2 = sx2;
                        by2 = sh - sy1;
                        break;
                    case WL_OUTPUT_TRANSFORM_FLIPPED_270:
                        bx1 = sh - sy2;
                        by1 = sw - sx2;
                        bx2 = sh - sy1;
                        by2 = sw - sx1;
                        break;
                    case WL_OUTPUT_TRANSFORM_NORMAL:
                    default:
                        break;
                    }

                    transformed.push_back( Box{
                        ClampI32( bx1 ),
                        ClampI32( by1 ),
                        ClampI32( bx2 ),
                        ClampI32( by2 ),
                    } );
                }

                if ( !transformed.empty() )
                    damage.Union( Region{ std::span<Box>{ transformed } } );
            }

            damage.Intersect( Region{ 0, 0, static_cast<u32>( bufW ), static_cast<u32>( bufH ) } );
            return damage;
        }

        static void DestroyFrameCallbacks( std::vector<Rc<WlCallback>> &callbacks )
        {
            for ( const Rc<WlCallback> &callback : callbacks )
            {
                if ( callback->IsAlive() )
                    callback->DestroyResource();
            }
            callbacks.clear();
        }

        static void DiscardPresentationFeedbacks( std::vector<Rc<WpPresentationFeedback>> &feedbacks )
        {
            for ( const Rc<WpPresentationFeedback> &feedback : feedbacks )
                feedback->SendDiscarded();
            feedbacks.clear();
        }

    private:
        friend class WlSubsurface;
        void SnapshotSubsurfaces( WlSurfacePendingState &commit );
        void ApplySubsurfaces( WlSurfacePendingState &commit );

        WlSurfaceState m_pending;
        WlSurfaceState m_current;
        // PrivateRc so replacing a pending buffer before commit doesn't send wl_buffer.release.
        PrivateRc<WlBuffer> m_pendingBuffer;
        bool m_newBuffer = false;

        std::vector<Rc<WlCallback>> m_pendingFrameCallbacks;
        std::vector<Rc<WlCallback>> m_frameCallbacks;
        std::vector<Rc<WpPresentationFeedback>> m_pendingPresentationFeedbacks;
        std::vector<Rc<WpPresentationFeedback>> m_presentationFeedbacks;
        std::vector<WlSubsurface *> m_pendingSubsurfacesBelow;
        std::vector<WlSubsurface *> m_pendingSubsurfacesAbove;
        std::vector<WlSubsurface *> m_currentSubsurfacesBelow;
        std::vector<WlSubsurface *> m_currentSubsurfacesAbove;
        u64 m_bufferSerial = 0;
        bool m_subsurfacesChanged = false;
        ObserverList<IWlSurfaceObserver> m_observers;
        void *m_userData = nullptr;
    };

    inline const struct wl_surface_interface WlSurface::Implementation =
    {
        WL_PROTO_WIRE( WlSurface, destroy ),
        WL_PROTO_WIRE( WlSurface, attach ),
        WL_PROTO_WIRE( WlSurface, damage ),
        WL_PROTO_WIRE( WlSurface, frame ),
        WL_PROTO_WIRE( WlSurface, set_opaque_region ),
        WL_PROTO_WIRE( WlSurface, set_input_region ),
        WL_PROTO_WIRE( WlSurface, commit ),
        WL_PROTO_WIRE( WlSurface, set_buffer_transform ),
        WL_PROTO_WIRE( WlSurface, set_buffer_scale ),
        WL_PROTO_WIRE( WlSurface, damage_buffer ),
        WL_PROTO_WIRE( WlSurface, offset ),
    };

}
