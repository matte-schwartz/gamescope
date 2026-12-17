#include <catch2/catch_test_macros.hpp>

#include "lilypad_test_display.hpp"

#include <Lilypad/Wayland/Core/wl_compositor.h>
#include <Lilypad/Wayland/Core/wl_data_device.h>
#include <Lilypad/Wayland/Core/wl_seat.h>

#include <cerrno>
#include <fcntl.h>

using namespace lilypad;

namespace
{
    void WriteAllAndClose( int fd, const std::string &data )
    {
        size_t off = 0;
        while ( off < data.size() )
        {
            ssize_t n = write( fd, data.data() + off, data.size() - off );
            if ( n > 0 )
                off += static_cast<size_t>( n );
            else if ( errno != EINTR )
                break;
        }
        close( fd );
    }

    std::string ReadPipeAndClose( int fd )
    {
        std::string out;
        char buf[256];
        for ( ;; )
        {
            ssize_t n = read( fd, buf, sizeof( buf ) );
            if ( n > 0 )
                out.append( buf, static_cast<size_t>( n ) );
            else if ( n == 0 || errno != EINTR )
                break;
        }
        close( fd );
        return out;
    }

    struct SourceLog
    {
        std::string payload;
        int sends = 0, cancels = 0;
    };

    const wl_data_source_listener s_SourceListener =
    {
        .target = []( void *, wl_data_source *, const char * ) {},
        .send = []( void *d, wl_data_source *, const char *, int32_t fd )
        {
            auto *log = static_cast<SourceLog *>( d );
            ++log->sends;
            WriteAllAndClose( fd, log->payload );
        },
        .cancelled = []( void *d, wl_data_source * ) { ++static_cast<SourceLog *>( d )->cancels; },
        .dnd_drop_performed = []( void *, wl_data_source * ) {},
        .dnd_finished = []( void *, wl_data_source * ) {},
        .action = []( void *, wl_data_source *, uint32_t ) {},
    };

    struct OfferLog
    {
        wl_data_offer *proxy = nullptr;
        std::vector<std::string> mimes;
    };

    const wl_data_offer_listener s_OfferListener =
    {
        .offer = []( void *d, wl_data_offer *, const char *mime )
        {
            if ( mime )
                static_cast<OfferLog *>( d )->mimes.emplace_back( mime );
        },
        .source_actions = []( void *, wl_data_offer *, uint32_t ) {},
        .action = []( void *, wl_data_offer *, uint32_t ) {},
    };

    struct DeviceLog
    {
        std::vector<std::unique_ptr<OfferLog>> offers;
        std::vector<wl_data_offer *> selections;

        ~DeviceLog()
        {
            for ( const auto &o : offers )
                wl_data_offer_destroy( o->proxy );
        }

        OfferLog *Find( wl_data_offer *p ) const
        {
            for ( const auto &o : offers )
                if ( o->proxy == p )
                    return o.get();
            return nullptr;
        }
    };

    const wl_data_device_listener s_DeviceListener =
    {
        .data_offer = []( void *d, wl_data_device *, wl_data_offer *id )
        {
            auto *log = static_cast<DeviceLog *>( d );
            auto entry = std::make_unique<OfferLog>();
            entry->proxy = id;
            wl_data_offer_add_listener( id, &s_OfferListener, entry.get() );
            log->offers.push_back( std::move( entry ) );
        },
        .enter = []( void *, wl_data_device *, uint32_t, wl_surface *, wl_fixed_t, wl_fixed_t, wl_data_offer * ) {},
        .leave = []( void *, wl_data_device * ) {},
        .motion = []( void *, wl_data_device *, uint32_t, wl_fixed_t, wl_fixed_t ) {},
        .drop = []( void *, wl_data_device * ) {},
        .selection = []( void *d, wl_data_device *, wl_data_offer *id ) { static_cast<DeviceLog *>( d )->selections.push_back( id ); },
    };

    const wl_keyboard_listener s_KbSerialListener =
    {
        .keymap = []( void *, wl_keyboard *, uint32_t, int32_t fd, uint32_t ) { if ( fd >= 0 ) close( fd ); },
        .enter = []( void *d, wl_keyboard *, uint32_t serial, wl_surface *, wl_array * ) { *static_cast<uint32_t *>( d ) = serial; },
        .leave = []( void *, wl_keyboard *, uint32_t, wl_surface * ) {},
        .key = []( void *d, wl_keyboard *, uint32_t serial, uint32_t, uint32_t, uint32_t ) { *static_cast<uint32_t *>( d ) = serial; },
        .modifiers = []( void *, wl_keyboard *, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t ) {},
        .repeat_info = []( void *, wl_keyboard *, int32_t, int32_t ) {},
    };

    struct CustomSource final : DataSource
    {
        std::string payload;
        int cancels = 0;
        void Send( const char *, int32_t fd ) override { if ( fd >= 0 ) WriteAllAndClose( fd, payload ); }
        void Cancel() override { ++cancels; }
    };

    struct DataFixture
    {
        WaylandTestDisplay server;
        Rc<WaylandGlobal> compGlobal;
        std::unique_ptr<Seat> seat;
        std::unique_ptr<DataDeviceManager> manager;

        DataFixture()
        {
            server.Run( [this]
            {
                compGlobal = WaylandGlobal::Create<WlCompositor>( server.display.GetWlDisplay() );
                seat = std::make_unique<Seat>( &server.display, "seat0" );
                manager = std::make_unique<DataDeviceManager>( &server.display );
            } );
        }

        ~DataFixture()
        {
            server.Run( [this] { manager.reset(); seat.reset(); compGlobal = nullptr; } );
        }
    };

    struct DataClient
    {
        WaylandTestClient client;
        wl_compositor *comp = nullptr;
        wl_seat *seat = nullptr;
        wl_keyboard *kb = nullptr;
        wl_data_device_manager *ddm = nullptr;
        wl_data_device *dev = nullptr;
        wl_surface *surf = nullptr;
        Rc<WlSurface> srvSurf;
        uint32_t lastSerial = 0;
        DeviceLog log;

        explicit DataClient( DataFixture &test ) : client{ test.server }
        {
            comp = client.Bind<wl_compositor>( &wl_compositor_interface, WlCompositor::Version );
            seat = client.Bind<wl_seat>( &wl_seat_interface, WlSeat::Version );
            kb = wl_seat_get_keyboard( seat );
            wl_keyboard_add_listener( kb, &s_KbSerialListener, &lastSerial );
            ddm = client.Bind<wl_data_device_manager>( &wl_data_device_manager_interface, WlDataDeviceManager::Version );
            dev = wl_data_device_manager_get_data_device( ddm, seat );
            wl_data_device_add_listener( dev, &s_DeviceListener, &log );
            surf = wl_compositor_create_surface( comp );
            srvSurf = client.ServerObject<WlSurface>( surf );
        }

        ~DataClient()
        {
            wl_data_device_release( dev );
            wl_data_device_manager_destroy( ddm );
        }
    };
}

TEST_CASE( "wl_data_device transfers clipboard across clients and compositor sources", "[wayland_data_device]" )
{
    DataFixture test;
    DataClient a{ test };
    DataClient b{ test };

    test.server.Run( [&] { test.seat->KeyboardEnter( a.srvSurf.get() ); } );
    REQUIRE( a.client.Roundtrip() >= 0 );

    SourceLog srcLog{ .payload = "lilypad-clip" };
    wl_data_source *src = wl_data_device_manager_create_data_source( a.ddm );
    wl_data_source_add_listener( src, &s_SourceListener, &srcLog );
    wl_data_source_offer( src, "text/plain" );
    wl_data_source_offer( src, "text/plain" );
    wl_data_device_set_selection( a.dev, src, a.lastSerial );
    REQUIRE( a.client.Roundtrip() >= 0 );

    test.server.Run( [&] { test.seat->KeyboardEnter( b.srvSurf.get() ); } );
    REQUIRE( b.client.Roundtrip() >= 0 );
    wl_data_offer *offer = b.log.selections.back();
    REQUIRE( offer != nullptr );
    REQUIRE( b.log.Find( offer )->mimes == std::vector<std::string>{ "text/plain" } );

    int fds[2]{ -1, -1 };
    REQUIRE( pipe2( fds, O_CLOEXEC ) == 0 );
    wl_data_offer_receive( offer, "text/plain", fds[1] );
    close( fds[1] );
    REQUIRE( b.client.Roundtrip() >= 0 );
    REQUIRE( a.client.Roundtrip() >= 0 );
    REQUIRE( ReadPipeAndClose( fds[0] ) == "lilypad-clip" );

    // Compositor DataSource replaces client source and cancels it.
    Rc<CustomSource> custom = new CustomSource();
    custom->AddMimeType( "application/x-test" );
    custom->payload = "compositor-clip";
    test.server.Run( [&] { test.manager->SetSelection( test.seat.get(), custom.get() ); } );
    REQUIRE( a.client.Roundtrip() >= 0 );
    REQUIRE( b.client.Roundtrip() >= 0 );
    REQUIRE( srcLog.cancels == 1 );

    wl_data_offer *customOffer = b.log.selections.back();
    REQUIRE( customOffer != nullptr );
    REQUIRE( pipe2( fds, O_CLOEXEC ) == 0 );
    wl_data_offer_receive( customOffer, "application/x-test", fds[1] );
    close( fds[1] );
    REQUIRE( b.client.Roundtrip() >= 0 );
    REQUIRE( ReadPipeAndClose( fds[0] ) == "compositor-clip" );

    wl_data_source_destroy( src );
}

TEST_CASE( "wl_data_device validates serials and invalidates offers on clear or focus loss", "[wayland_data_device]" )
{
    DataFixture test;
    DataClient a{ test };
    DataClient b{ test };

    test.server.Run( [&] { test.seat->KeyboardEnter( a.srvSurf.get() ); } );
    REQUIRE( a.client.Roundtrip() >= 0 );
    uint32_t serialA = a.lastSerial;

    test.server.Run( [&] { test.seat->KeyboardEnter( b.srvSurf.get() ); } );
    REQUIRE( b.client.Roundtrip() >= 0 );
    uint32_t serialB = b.lastSerial;

    SourceLog logB{ .payload = "from-b" };
    wl_data_source *srcB = wl_data_device_manager_create_data_source( b.ddm );
    wl_data_source_add_listener( srcB, &s_SourceListener, &logB );
    wl_data_source_offer( srcB, "text/plain" );
    wl_data_device_set_selection( b.dev, srcB, serialB );
    REQUIRE( b.client.Roundtrip() >= 0 );
    wl_data_offer *offerB = b.log.selections.back();

    // Superseded serialA is ignored while srcB is active.
    SourceLog logA{ .payload = "from-a" };
    wl_data_source *srcA = wl_data_device_manager_create_data_source( a.ddm );
    wl_data_source_add_listener( srcA, &s_SourceListener, &logA );
    wl_data_source_offer( srcA, "text/plain" );
    wl_data_device_set_selection( a.dev, srcA, serialA );
    REQUIRE( a.client.Roundtrip() >= 0 );
    REQUIRE( logB.cancels == 0 );

    // Clearing selection makes old offer inert and allows older valid serialA.
    wl_data_source_destroy( srcB );
    REQUIRE( b.client.Roundtrip() >= 0 );
    REQUIRE( b.log.selections.back() == nullptr );

    int fds[2]{ -1, -1 };
    REQUIRE( pipe2( fds, O_CLOEXEC ) == 0 );
    wl_data_offer_receive( offerB, "text/plain", fds[1] );
    close( fds[1] );
    REQUIRE( b.client.Roundtrip() >= 0 );
    REQUIRE( ReadPipeAndClose( fds[0] ).empty() );

    wl_data_device_set_selection( a.dev, srcA, serialA );
    REQUIRE( a.client.Roundtrip() >= 0 );
    DataSource *active = nullptr;
    test.server.Run( [&] { active = test.manager->GetSelection( test.seat.get() ); } );
    REQUIRE( active != nullptr );

    wl_data_source_destroy( srcA );
}

TEST_CASE( "wl_data_device rejects DnD/selection misuse and reused sources", "[wayland_data_device]" )
{
    SECTION( "set_actions followed by set_selection fails" )
    {
        DataFixture test;
        DataClient a{ test };
        test.server.Run( [&] { test.seat->KeyboardEnter( a.srvSurf.get() ); } );
        REQUIRE( a.client.Roundtrip() >= 0 );
        wl_data_source *src = wl_data_device_manager_create_data_source( a.ddm );
        wl_data_source_set_actions( src, WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY );
        wl_data_device_set_selection( a.dev, src, a.lastSerial );
        REQUIRE( a.client.ProtocolError() == WL_DATA_SOURCE_ERROR_INVALID_SOURCE );
        wl_data_source_destroy( src );
    }

    SECTION( "set_selection followed by set_actions fails" )
    {
        DataFixture test;
        DataClient a{ test };
        test.server.Run( [&] { test.seat->KeyboardEnter( a.srvSurf.get() ); } );
        REQUIRE( a.client.Roundtrip() >= 0 );
        wl_data_source *src = wl_data_device_manager_create_data_source( a.ddm );
        wl_data_device_set_selection( a.dev, src, a.lastSerial );
        REQUIRE( a.client.Roundtrip() >= 0 );
        wl_data_source_set_actions( src, WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY );
        REQUIRE( a.client.ProtocolError() == WL_DATA_SOURCE_ERROR_INVALID_SOURCE );
        wl_data_source_destroy( src );
    }

    SECTION( "reusing a data source posts used_source" )
    {
        DataFixture test;
        DataClient a{ test };
        test.server.Run( [&] { test.seat->KeyboardEnter( a.srvSurf.get() ); } );
        REQUIRE( a.client.Roundtrip() >= 0 );
        wl_data_source *src = wl_data_device_manager_create_data_source( a.ddm );
        wl_data_device_set_selection( a.dev, src, a.lastSerial );
        wl_data_device_set_selection( a.dev, nullptr, a.lastSerial );
        wl_data_device_set_selection( a.dev, src, a.lastSerial );
        REQUIRE( a.client.ProtocolError() == WL_DATA_DEVICE_ERROR_USED_SOURCE );
        wl_data_source_destroy( src );
    }

    SECTION( "selection offer rejects finish" )
    {
        DataFixture test;
        DataClient a{ test };
        Rc<CustomSource> custom = new CustomSource();
        custom->AddMimeType( "text/plain" );
        test.server.Run( [&]
        {
            test.seat->KeyboardEnter( a.srvSurf.get() );
            test.manager->SetSelection( test.seat.get(), custom.get() );
        } );
        REQUIRE( a.client.Roundtrip() >= 0 );
        wl_data_offer_finish( a.log.selections.back() );
        REQUIRE( a.client.ProtocolError() == WL_DATA_OFFER_ERROR_INVALID_FINISH );
    }

    SECTION( "selection offer rejects set_actions" )
    {
        DataFixture test;
        DataClient a{ test };
        Rc<CustomSource> custom = new CustomSource();
        custom->AddMimeType( "text/plain" );
        test.server.Run( [&]
        {
            test.seat->KeyboardEnter( a.srvSurf.get() );
            test.manager->SetSelection( test.seat.get(), custom.get() );
        } );
        REQUIRE( a.client.Roundtrip() >= 0 );
        wl_data_offer_set_actions(
            a.log.selections.back(),
            WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY,
            WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY );
        REQUIRE( a.client.ProtocolError() == WL_DATA_OFFER_ERROR_INVALID_OFFER );
    }
}
