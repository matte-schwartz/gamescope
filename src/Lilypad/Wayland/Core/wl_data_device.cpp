#include <Lilypad/Wayland/Core/wl_data_device.h>
#include <Lilypad/Utils/Fd.h>

#include <algorithm>

namespace lilypad
{

    namespace
    {
        constexpr u32 k_ValidDndActions =
            WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY |
            WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE |
            WL_DATA_DEVICE_MANAGER_DND_ACTION_ASK;
    }

    void DataSource::AddObserver( IDataSourceObserver *observer )
    {
        m_observers.Add( observer );
    }

    void DataSource::RemoveObserver( IDataSourceObserver *observer )
    {
        m_observers.Remove( observer );
    }

    void DataSource::AddMimeType( const char *mimeType )
    {
        if ( !mimeType )
            return;

        if ( !std::ranges::contains( m_mimeTypes, mimeType ) )
            m_mimeTypes.emplace_back( mimeType );
    }

    void DataSource::NotifyDestroyed()
    {
        Rc<DataSource> keepAlive{ this };
        m_observers.Notify( [&]( IDataSourceObserver &observer )
        {
            observer.OnDataSourceDestroyed( *this );
        } );
    }


    ClientDataSource::ClientDataSource( WlDataSource *resource )
        : m_resource{ resource }
    {
    }

    void ClientDataSource::Send( const char *mimeType, i32 fd )
    {
        Fd ownedFd{ fd };
        if ( m_resource && m_resource->IsAlive() && mimeType && ownedFd )
            wl_data_source_send_send( m_resource->GetResource(), mimeType, *ownedFd );
    }

    void ClientDataSource::Cancel()
    {
        if ( m_resource && m_resource->IsAlive() )
            wl_data_source_send_cancelled( m_resource->GetResource() );
    }

    void ClientDataSource::DetachResource()
    {
        m_resource = nullptr;
        NotifyDestroyed();
    }


    WlDataOffer::WlDataOffer(
        WaylandResourceDesc desc,
        DataDeviceManager *manager,
        DataSource *source,
        Seat *seat )
        : WaylandResource{ desc }
        , m_manager{ manager }
        , m_source{ source }
        , m_seat{ seat }
    {
        if ( !m_manager || !m_source )
        {
            m_manager = nullptr;
            m_source = nullptr;
            m_seat = nullptr;
            return;
        }

        m_manager->m_offers.push_back( this );
    }

    void WlDataOffer::OnResourceDestroyed()
    {
        MakeInert();
    }

    void WlDataOffer::wire_accept( u32, const char * )
    {
    }

    void WlDataOffer::wire_receive( const char *mimeType, i32 fd )
    {
        if ( !m_source )
        {
            Fd{ fd };
            return;
        }

        m_source->Send( mimeType, fd );
    }

    void WlDataOffer::wire_finish()
    {
        wl_resource_post_error(
            m_resource,
            WL_DATA_OFFER_ERROR_INVALID_FINISH,
            "finish called on selection data offer" );
    }

    void WlDataOffer::wire_set_actions( u32, u32 )
    {
        wl_resource_post_error(
            m_resource,
            WL_DATA_OFFER_ERROR_INVALID_OFFER,
            "set_actions called on selection data offer" );
    }

    void WlDataOffer::MakeInert()
    {
        if ( m_manager )
        {
            std::erase( m_manager->m_offers, this );
            m_manager = nullptr;
        }

        m_source = nullptr;
        m_seat = nullptr;
    }


    WlDataSource::WlDataSource( WaylandResourceDesc desc )
        : WaylandResource{ desc }
        , m_source{ new ClientDataSource{ this } }
    {
    }

    void WlDataSource::OnResourceDestroyed()
    {
        if ( !m_source )
            return;

        Rc<ClientDataSource> source = std::move( m_source );
        source->DetachResource();
    }

    void WlDataSource::wire_offer( const char *mimeType )
    {
        if ( m_source )
            m_source->AddMimeType( mimeType );
    }

    void WlDataSource::wire_set_actions( u32 dndActions )
    {
        if ( !m_source )
            return;

        if ( m_source->IsUsed() )
        {
            wl_resource_post_error(
                m_resource,
                WL_DATA_SOURCE_ERROR_INVALID_SOURCE,
                "cannot set actions on a used data source" );
            return;
        }

        if ( ( dndActions & ~k_ValidDndActions ) != 0 || m_source->HasActionsSet() )
        {
            wl_resource_post_error(
                m_resource,
                WL_DATA_SOURCE_ERROR_INVALID_ACTION_MASK,
                "invalid drag-and-drop action mask" );
            return;
        }

        m_source->MarkActionsSet();
    }


    WlDataDevice::WlDataDevice( WaylandResourceDesc desc, DataDeviceManager *manager, Seat *seat )
        : WaylandResource{ desc }
        , m_manager{ manager }
        , m_seat{ seat }
    {
        if ( m_manager && m_seat )
            m_manager->RegisterDevice( this );
    }

    void WlDataDevice::OnResourceDestroyed()
    {
        if ( m_manager )
        {
            DataDeviceManager *manager = m_manager;
            m_manager = nullptr;
            manager->UnregisterDevice( this );
        }
        m_seat = nullptr;
    }

    void WlDataDevice::wire_start_drag(
        wl_resource *sourceResource,
        wl_resource *,
        wl_resource *iconResource,
        u32 serial )
    {
        if ( !m_manager || !m_seat )
            return;

        WlDataSource *wlSource = WaylandResource::FromWlResource<WlDataSource>( sourceResource );
        DataSource *source = wlSource ? wlSource->GetSource() : nullptr;
        WlSurface *iconSurface = WaylandResource::FromWlResource<WlSurface>( iconResource );

        if ( iconSurface && !iconSurface->CanSetRole( k_DragIconRoleName ) )
        {
            wl_resource_post_error(
                m_resource,
                WL_DATA_DEVICE_ERROR_ROLE,
                "drag icon surface already has a role" );
            return;
        }

        if ( source && source->IsUsed() )
        {
            wl_resource_post_error(
                m_resource,
                WL_DATA_DEVICE_ERROR_USED_SOURCE,
                "data source was already used" );
            return;
        }

        if ( !m_seat->ValidateEventSerial( GetClient(), serial ) )
            return;

        if ( iconSurface )
            iconSurface->SetStatelessRole( k_DragIconRoleName );

        if ( source )
        {
            source->MarkUsed();
            source->Cancel();
        }
    }

    void WlDataDevice::wire_set_selection( wl_resource *sourceResource, u32 serial )
    {
        if ( !m_manager || !m_seat )
            return;

        WlDataSource *wlSource = WaylandResource::FromWlResource<WlDataSource>( sourceResource );
        DataSource *source = wlSource ? wlSource->GetSource() : nullptr;

        if ( source && source->HasActionsSet() )
        {
            wl_resource_post_error(
                wlSource->GetResource(),
                WL_DATA_SOURCE_ERROR_INVALID_SOURCE,
                "data source with drag-and-drop actions cannot be used for selection" );
            return;
        }

        if ( source && source == m_manager->GetSelection( m_seat ) )
            return;

        if ( source && source->IsUsed() )
        {
            wl_resource_post_error(
                m_resource,
                WL_DATA_DEVICE_ERROR_USED_SOURCE,
                "data source was already used" );
            return;
        }

        m_manager->SetClientSelection( m_seat, GetClient(), source, serial );
    }


    WlDataDeviceManager::WlDataDeviceManager( WaylandResourceDesc desc, DataDeviceManager *manager )
        : WaylandResource{ desc }
        , m_manager{ manager }
    {
        if ( m_manager )
            m_manager->m_clients.push_back( this );
    }

    void WlDataDeviceManager::OnResourceDestroyed()
    {
        if ( m_manager )
        {
            std::erase( m_manager->m_clients, this );
            m_manager = nullptr;
        }
    }

    void WlDataDeviceManager::wire_create_data_source( u32 id )
    {
        WaylandResource::Create<WlDataSource>( GetClient(), m_version, id );
    }

    void WlDataDeviceManager::wire_get_data_device( u32 id, wl_resource *seatResource )
    {
        WlSeat *wlSeat = WlSeat::TryFromResource( seatResource );
        Seat *seat = wlSeat ? wlSeat->GetSeat() : nullptr;
        WaylandResource::Create<WlDataDevice>( GetClient(), m_version, id, m_manager, seat );
    }


    DataDeviceManager::DataDeviceManager( WaylandDisplay *display )
        : m_global{ WaylandGlobal::Create<WlDataDeviceManager>( display->GetWlDisplay(), this ) }
    {
    }

    DataDeviceManager::~DataDeviceManager()
    {
        for ( WlDataDeviceManager *client : m_clients )
            client->m_manager = nullptr;

        while ( !m_offers.empty() )
            m_offers.back()->MakeInert();

        auto seats = std::move( m_seats );
        for ( auto &[ seat, state ] : seats )
        {
            for ( WlDataDevice *device : state.devices )
            {
                device->m_manager = nullptr;
                device->m_seat = nullptr;
            }

            state.seat->RemoveObserver( this );

            if ( state.selection )
                state.selection->RemoveObserver( this );
        }
    }

    void DataDeviceManager::SetSelection( Seat *seat, DataSource *source )
    {
        if ( !seat )
            return;

        SeatState *state = GetOrCreateSeatState( seat );
        if ( state->selection.get() == source )
            return;

        if ( WaylandDisplay *display = seat->GetDisplay() )
        {
            if ( display->GetWlDisplay() )
            {
                state->hasSelectionSerial = true;
                state->lastSelectionSerial = display->NextSerial();
            }
        }

        ApplySelection( *state, source );
    }

    DataSource *DataDeviceManager::GetSelection( const Seat *seat ) const
    {
        const SeatState *state = FindSeatState( seat );
        return state ? state->selection.get() : nullptr;
    }

    void DataDeviceManager::AddObserver( IDataDeviceManagerObserver *observer )
    {
        m_observers.Add( observer );
    }

    void DataDeviceManager::RemoveObserver( IDataDeviceManagerObserver *observer )
    {
        m_observers.Remove( observer );
    }

    void DataDeviceManager::OnKeyboardFocusChanged( Seat &seat, wl_client *oldClient, wl_client *newClient )
    {
        if ( oldClient && oldClient != newClient )
            InvalidateOffersForClient( &seat, oldClient );

        if ( !newClient )
            return;

        SeatState *state = FindSeatState( &seat );
        if ( !state )
            return;

        SendSelectionToClient( *state, newClient );
    }

    void DataDeviceManager::OnSeatDestroyed( Seat &seat )
    {
        auto it = m_seats.find( &seat );
        if ( it == m_seats.end() )
            return;

        SeatState state = std::move( it->second );
        m_seats.erase( it );

        for ( WlDataDevice *device : state.devices )
        {
            device->m_manager = nullptr;
            device->m_seat = nullptr;
        }

        if ( state.selection )
        {
            Rc<DataSource> oldSource = std::move( state.selection );
            InvalidateOffersForSource( oldSource.get(), &seat );
            if ( !IsSourceActiveOnAnySeat( oldSource.get() ) )
                oldSource->RemoveObserver( this );
        }
    }

    void DataDeviceManager::OnDataSourceDestroyed( DataSource &source )
    {
        InvalidateOffersForSource( &source, nullptr );
        source.RemoveObserver( this );

        std::vector<Seat *> clearedSeats;
        for ( auto &[ seat, state ] : m_seats )
        {
            if ( state.selection.get() != &source )
                continue;

            state.selection = nullptr;
            if ( wl_client *focusedClient = state.seat->GetKeyboardFocusClient() )
                SendSelectionToClient( state, focusedClient );
            clearedSeats.push_back( state.seat );
        }

        for ( Seat *seat : clearedSeats )
        {
            if ( FindSeatState( seat ) )
                NotifySelectionChanged( *seat, nullptr );
        }
    }

    DataDeviceManager::SeatState *DataDeviceManager::FindSeatState( Seat *seat )
    {
        auto it = m_seats.find( seat );
        return it != m_seats.end() ? &it->second : nullptr;
    }

    const DataDeviceManager::SeatState *DataDeviceManager::FindSeatState( const Seat *seat ) const
    {
        auto it = m_seats.find( seat );
        return it != m_seats.end() ? &it->second : nullptr;
    }

    DataDeviceManager::SeatState *DataDeviceManager::GetOrCreateSeatState( Seat *seat )
    {
        auto [ it, inserted ] = m_seats.try_emplace( seat );
        if ( inserted )
        {
            it->second.seat = seat;
            seat->AddObserver( this );
        }
        return &it->second;
    }

    bool DataDeviceManager::IsSourceActiveOnAnySeat( const DataSource *source ) const
    {
        for ( const auto &[ seat, state ] : m_seats )
        {
            if ( state.selection.get() == source )
                return true;
        }
        return false;
    }

    void DataDeviceManager::RegisterDevice( WlDataDevice *device )
    {
        if ( !device || !device->GetSeat() )
            return;

        SeatState *state = GetOrCreateSeatState( device->GetSeat() );
        if ( !std::ranges::contains( state->devices, device ) )
            state->devices.push_back( device );

        if ( state->selection && state->seat->GetKeyboardFocusClient() == device->GetClient() )
            SendSelectionToDevice( *device, state->selection.get() );
    }

    void DataDeviceManager::UnregisterDevice( WlDataDevice *device )
    {
        if ( !device )
            return;

        if ( SeatState *state = FindSeatState( device->GetSeat() ) )
            std::erase( state->devices, device );
    }

    void DataDeviceManager::SetClientSelection( Seat *seat, wl_client *client, DataSource *source, u32 serial )
    {
        if ( !seat || !client )
            return;

        if ( !seat->ValidateEventSerial( client, serial ) )
            return;

        SeatState *state = GetOrCreateSeatState( seat );
        if ( state->selection && state->hasSelectionSerial && static_cast<i32>( serial - state->lastSelectionSerial ) < 0 )
            return;

        state->hasSelectionSerial = true;
        state->lastSelectionSerial = serial;

        ApplySelection( *state, source );
    }

    void DataDeviceManager::ApplySelection( SeatState &state, DataSource *source )
    {
        Rc<DataSource> oldSource = std::move( state.selection );
        if ( oldSource )
        {
            InvalidateOffersForSource( oldSource.get(), state.seat );
            if ( !IsSourceActiveOnAnySeat( oldSource.get() ) )
                oldSource->RemoveObserver( this );
        }

        if ( source )
        {
            source->MarkUsed();
            source->AddObserver( this );
            state.selection = source;
        }

        bool cancelOld = oldSource && !IsSourceActiveOnAnySeat( oldSource.get() );

        if ( oldSource || source )
        {
            if ( wl_client *focusedClient = state.seat->GetKeyboardFocusClient() )
                SendSelectionToClient( state, focusedClient );
            NotifySelectionChanged( *state.seat, state.selection.get() );
        }

        if ( cancelOld )
            oldSource->Cancel();
    }

    void DataDeviceManager::NotifySelectionChanged( Seat &seat, DataSource *source )
    {
        m_observers.Notify( [&]( IDataDeviceManagerObserver &observer )
        {
            observer.OnSelectionChanged( seat, source );
        } );
    }

    void DataDeviceManager::InvalidateOffersForSource( const DataSource *source, const Seat *seat )
    {
        if ( !source )
            return;

        for ( size_t i = m_offers.size(); i > 0; --i )
        {
            WlDataOffer *offer = m_offers[i - 1];
            if ( offer->GetSource() == source && ( !seat || offer->GetSeat() == seat ) )
                offer->MakeInert();
        }
    }

    void DataDeviceManager::InvalidateOffersForClient( const Seat *seat, wl_client *client )
    {
        if ( !seat || !client )
            return;

        for ( size_t i = m_offers.size(); i > 0; --i )
        {
            WlDataOffer *offer = m_offers[i - 1];
            if ( offer->GetSeat() == seat && offer->GetClient() == client )
                offer->MakeInert();
        }
    }

    void DataDeviceManager::SendSelectionToClient( SeatState &state, wl_client *client )
    {
        if ( !client )
            return;

        for ( WlDataDevice *device : state.devices )
        {
            if ( device->GetClient() != client )
                continue;

            if ( state.selection )
                SendSelectionToDevice( *device, state.selection.get() );
            else
                wl_data_device_send_selection( device->GetResource(), nullptr );
        }
    }

    void DataDeviceManager::SendSelectionToDevice( WlDataDevice &device, DataSource *source )
    {
        if ( !source || !device.IsAlive() )
            return;

        WlDataOffer *offer = WaylandResource::Create<WlDataOffer>(
            device.GetClient(),
            device.GetVersion(),
            0,
            this,
            source,
            device.GetSeat() );
        if ( !offer )
            return;

        wl_data_device_send_data_offer( device.GetResource(), offer->GetResource() );
        for ( const std::string &mimeType : source->GetMimeTypes() )
            wl_data_offer_send_offer( offer->GetResource(), mimeType.c_str() );
        wl_data_device_send_selection( device.GetResource(), offer->GetResource() );
    }

}
