#pragma once

#include <Lilypad/Wayland/Utils/WaylandDisplay.h>
#include <Lilypad/Wayland/Utils/WaylandListener.h>
#include <Lilypad/Wayland/Utils/WaylandProtocol.h>
#include <Lilypad/Wayland/Core/wl_surface.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <limits>
#include <random>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <wayland-server-protocol.h>
#include <xkbcommon/xkbcommon.h>

namespace lilypad
{

    class Seat;

    class ISeatObserver
    {
    public:
        virtual ~ISeatObserver() = default;
        virtual void OnPointerFocusChanged( Seat &, wl_client *, wl_client * ) {}
        virtual void OnKeyboardFocusChanged( Seat &, wl_client *, wl_client * ) {}
        virtual void OnSeatDestroyed( Seat & ) {}
    };

    class WlPointer : public WaylandResource
    {
    public:
        static constexpr const char *k_CursorRoleName = "wl_pointer-cursor";
        WL_PROTO_DEFINE( wl_pointer, 9 );

        WlPointer( WaylandResourceDesc desc, Seat *seat )
            : WaylandResource{ desc }
            , m_seat{ seat }
        {
        }

        static WlPointer *TryFromResource( wl_resource *resource )
        {
            if ( !resource || !wl_resource_instance_of( resource, &wl_pointer_interface, &Implementation ) )
                return nullptr;
            return WaylandResource::FromWlResource<WlPointer>( resource );
        }

        Seat *GetSeat() const { return m_seat; }

        void OnResourceDestroyed() override;

        void wire_set_cursor( uint32_t serial, wl_resource *surface, int32_t hotspotX, int32_t hotspotY );

        void SendFrame()
        {
            if ( m_version >= WL_POINTER_FRAME_SINCE_VERSION )
                wl_pointer_send_frame( m_resource );
        }

    private:
        friend class Seat;

        // Null once the object is inert.
        Seat *m_seat = nullptr;
    };

    class WlKeyboard : public WaylandResource
    {
    public:
        WL_PROTO_DEFINE( wl_keyboard, 9 );

        WlKeyboard( WaylandResourceDesc desc, Seat *seat )
            : WaylandResource{ desc }
            , m_seat{ seat }
        {
        }

        void OnResourceDestroyed() override;

    private:
        friend class Seat;

        Seat *m_seat = nullptr;
    };

    class WlTouch : public WaylandResource
    {
    public:
        WL_PROTO_DEFINE( wl_touch, 9 );

        WlTouch( WaylandResourceDesc desc, Seat *seat )
            : WaylandResource{ desc }
            , m_seat{ seat }
        {
        }

        void OnResourceDestroyed() override;

    private:
        friend class Seat;

        Seat *m_seat = nullptr;
    };

    class WlSeat : public WaylandResource
    {
    public:
        WL_PROTO_DEFINE( wl_seat, 9 );

        WlSeat( WaylandResourceDesc desc, Seat *seat );

        static WlSeat *TryFromResource( wl_resource *resource )
        {
            if ( !resource || !wl_resource_instance_of( resource, &wl_seat_interface, &Implementation ) )
                return nullptr;
            return WaylandResource::FromWlResource<WlSeat>( resource );
        }

        Seat *GetSeat() const { return m_seat; }

        void OnResourceDestroyed() override;

        void wire_get_pointer( uint32_t id );
        void wire_get_keyboard( uint32_t id );
        void wire_get_touch( uint32_t id );

    private:
        friend class Seat;

        Seat *m_seat = nullptr;
    };

    struct KeyboardModifiers
    {
        uint32_t depressed = 0;
        uint32_t latched = 0;
        uint32_t locked = 0;
        uint32_t group = 0;

        bool operator == ( const KeyboardModifiers & ) const = default;
    };

    // A keyboard as clients are shown one, with its keymap, repeat rate and what is held on it.
    class SeatKeyboard
    {
    public:
        SeatKeyboard() = default;
        ~SeatKeyboard();

        SeatKeyboard( const SeatKeyboard & ) = delete;
        SeatKeyboard &operator = ( const SeatKeyboard & ) = delete;

        // Null leaves it with none. A keymap that cannot be shared with clients leaves the old one.
        bool SetKeymap( xkb_keymap *keymap );
        void SetRepeatInfo( int32_t rate, int32_t delay );

        // Tracks a key of the device, and returns whether that changed the modifiers.
        // Called after the key is sent, which keeps a modifier's key ahead of its modifiers.
        bool UpdateKey( uint32_t key, bool pressed )
        {
            auto iter = std::ranges::find( m_pressedKeys, key );
            if ( pressed == ( iter != m_pressedKeys.end() ) )
                return false;

            if ( pressed )
                m_pressedKeys.push_back( key );
            else
                m_pressedKeys.erase( iter );

            if ( !m_state )
                return false;

            xkb_state_update_key( m_state, key + 8, pressed ? XKB_KEY_DOWN : XKB_KEY_UP );
            return ReadModifiers();
        }

        // For a keyboard with no keys of its own, whose xkb state is left alone.
        void SetModifiers( const KeyboardModifiers &modifiers ) { m_modifiers = modifiers; }

        xkb_keymap *GetKeymap() const { return m_keymap; }
        xkb_state *GetXkbState() const { return m_state; }
        const KeyboardModifiers &GetModifiers() const { return m_modifiers; }
        std::span<const uint32_t> GetPressedKeys() const { return m_pressedKeys; }

    private:
        friend class Seat;

        bool ReadModifiers()
        {
            KeyboardModifiers modifiers =
            {
                .depressed = xkb_state_serialize_mods( m_state, XKB_STATE_MODS_DEPRESSED ),
                .latched = xkb_state_serialize_mods( m_state, XKB_STATE_MODS_LATCHED ),
                .locked = xkb_state_serialize_mods( m_state, XKB_STATE_MODS_LOCKED ),
                .group = xkb_state_serialize_layout( m_state, XKB_STATE_LAYOUT_EFFECTIVE ),
            };
            return std::exchange( m_modifiers, modifiers ) != modifiers;
        }

        // Read-only through this fd, and still mappable shared, which a sealed memfd is not on older kernels.
        static int CreateReadOnlyFile( const char *data, size_t size )
        {
            std::random_device random;

            for ( int i = 0; i < 100; i++ )
            {
                char name[64];
                snprintf( name, sizeof( name ), "/gamescope-keymap-%08x%08x", random(), random() );

                int fd = shm_open( name, O_RDWR | O_CREAT | O_EXCL, 0600 );
                if ( fd < 0 )
                {
                    if ( errno == EEXIST )
                        continue;
                    return -1;
                }

                int readOnlyFd = shm_open( name, O_RDONLY, 0 );
                shm_unlink( name );

                // Mode 0 keeps the client from opening it again for writing.
                bool ok = readOnlyFd >= 0 && fchmod( fd, 0 ) == 0;
                if ( ok )
                {
                    int ret;
                    do
                    {
                        ret = ftruncate( fd, size );
                    } while ( ret < 0 && errno == EINTR );
                    ok = ret == 0;
                }
                if ( ok )
                {
                    void *map = mmap( nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0 );
                    ok = map != MAP_FAILED;
                    if ( ok )
                    {
                        memcpy( map, data, size );
                        munmap( map, size );
                    }
                }

                close( fd );
                if ( !ok && readOnlyFd >= 0 )
                {
                    close( readOnlyFd );
                    readOnlyFd = -1;
                }
                return readOnlyFd;
            }

            return -1;
        }

        Seat *m_seat = nullptr;

        xkb_keymap *m_keymap = nullptr;
        xkb_state *m_state = nullptr;
        std::string m_keymapText;
        int m_keymapFd = -1;
        uint32_t m_keymapSize = 0;

        int32_t m_repeatRate = 25;
        int32_t m_repeatDelay = 600;

        KeyboardModifiers m_modifiers;
        std::vector<uint32_t> m_pressedKeys;
    };

    struct SeatCursorRequest
    {
        wl_client *client = nullptr;
        uint32_t serial = 0;
        WlSurface *surface = nullptr;
        int32_t hotspotX = 0;
        int32_t hotspotY = 0;
    };

    // Delivers input to the clients that hold the focus it is given.
    class Seat
    {
    public:
        static constexpr uint32_t Capabilities = WL_SEAT_CAPABILITY_POINTER | WL_SEAT_CAPABILITY_KEYBOARD | WL_SEAT_CAPABILITY_TOUCH;

        Seat( WaylandDisplay *display, std::string name )
            : m_display{ display }
            , m_name{ std::move( name ) }
            , m_pointerFocusDestroyed{ [this]( void * ) { PointerClearFocus(); } }
            , m_keyboardFocusDestroyed{ [this]( void * ) { KeyboardClearFocus(); } }
        {
            wl_list_init( &m_pointerFocusDestroyed.Get()->link );
            wl_list_init( &m_keyboardFocusDestroyed.Get()->link );
            m_global = WaylandGlobal::Create<WlSeat>( display->GetWlDisplay(), this );
        }

        ~Seat()
        {
            auto observers = m_observers;
            for ( ISeatObserver *observer : observers )
            {
                if ( std::ranges::contains( m_observers, observer ) )
                    observer->OnSeatDestroyed( *this );
            }

            Unlink( m_pointerFocusDestroyed );
            Unlink( m_keyboardFocusDestroyed );

            if ( m_keyboard.device )
                m_keyboard.device->m_seat = nullptr;

            for ( auto &[ wlClient, client ] : m_clients )
            {
                for ( WlSeat *seat : client.seats )
                    seat->m_seat = nullptr;
                for ( WlPointer *pointer : client.pointers )
                    pointer->m_seat = nullptr;
                for ( WlKeyboard *keyboard : client.keyboards )
                    keyboard->m_seat = nullptr;
                for ( WlTouch *touch : client.touches )
                    touch->m_seat = nullptr;
            }
        }

        Seat( const Seat & ) = delete;
        Seat &operator = ( const Seat & ) = delete;

        void AddObserver( ISeatObserver *observer )
        {
            if ( observer && !std::ranges::contains( m_observers, observer ) )
                m_observers.push_back( observer );
        }

        void RemoveObserver( ISeatObserver *observer )
        {
            std::erase( m_observers, observer );
        }

        WaylandDisplay *GetDisplay() const { return m_display; }

        bool ValidateEventSerial( wl_client *wlClient, uint32_t serial ) const
        {
            if ( !wlClient || serial == 0 || !m_display || !m_display->GetWlDisplay() )
                return false;

            const Client *client = FindClient( wlClient );
            if ( !client )
                return false;

            return client->serials.Contains( serial, wl_display_get_serial( m_display->GetWlDisplay() ) );
        }

        //
        // Pointer
        //

        void PointerEnter( WlSurface *surface, double sx, double sy )
        {
            assert( surface && surface->IsAlive() );

            if ( m_pointer.focus == surface )
                return;

            wl_client *oldClient = GetPointerFocusClient();
            PointerLeaveInternal( false );

            if ( Client *client = FindClient( surface->GetClient() ) )
            {
                uint32_t serial = NextSerial( *client );
                for ( WlPointer *pointer : client->pointers )
                    SendPointerEnter( pointer, serial, surface, sx, sy );
            }

            m_pointer.focus = surface;
            wl_resource_add_destroy_listener( surface->GetResource(), m_pointerFocusDestroyed.Get() );
            PointerWarp( sx, sy );
            // The new surface does not know what is held.
            m_pointer.buttons.clear();

            if ( oldClient != surface->GetClient() )
                NotifyPointerFocusChanged( oldClient, surface->GetClient() );
        }

        void PointerClearFocus()
        {
            PointerLeaveInternal( true );
        }

        // Moves the pointer without telling the client.
        void PointerWarp( double sx, double sy )
        {
            m_pointer.sx = sx;
            m_pointer.sy = sy;
        }

        void PointerMotion( uint32_t time, double sx, double sy )
        {
            Client *client = GetPointerClient();
            if ( !client )
                return;

            // Compared as the client would see them.
            wl_fixed_t fixedX = wl_fixed_from_double( sx );
            wl_fixed_t fixedY = wl_fixed_from_double( sy );
            if ( wl_fixed_from_double( m_pointer.sx ) != fixedX || wl_fixed_from_double( m_pointer.sy ) != fixedY )
            {
                for ( WlPointer *pointer : client->pointers )
                    wl_pointer_send_motion( pointer->GetResource(), time, fixedX, fixedY );
            }

            PointerWarp( sx, sy );
        }

        // Returns the serial the button was sent with, or 0.
        uint32_t PointerButton( uint32_t time, uint32_t button, bool pressed )
        {
            // A button held on two devices is one press for the client.
            auto iter = std::ranges::find( m_pointer.buttons, button, &PressedButton::button );
            if ( pressed )
            {
                if ( iter != m_pointer.buttons.end() )
                {
                    iter->count++;
                    return 0;
                }

                m_pointer.buttons.push_back( PressedButton{ button, 1 } );
            }
            else
            {
                if ( iter == m_pointer.buttons.end() || --iter->count > 0 )
                    return 0;

                m_pointer.buttons.erase( iter );
            }

            Client *client = GetPointerClient();
            if ( !client )
                return 0;

            uint32_t serial = NextSerial( *client );
            for ( WlPointer *pointer : client->pointers )
                wl_pointer_send_button( pointer->GetResource(), serial, time, button, pressed ? WL_POINTER_BUTTON_STATE_PRESSED : WL_POINTER_BUTTON_STATE_RELEASED );
            return serial;
        }

        // value120 is 0 for continuous scrolling, and a value of 0 ends the axis.
        void PointerAxis( uint32_t time, wl_pointer_axis orientation, double value, int32_t value120,
            wl_pointer_axis_source source, wl_pointer_axis_relative_direction direction )
        {
            Client *client = GetPointerClient();
            if ( !client )
                return;

            bool sendSource = !std::exchange( m_pointer.sentAxisSource, true );

            // What a client without value120 gets, which is whole wheel clicks only.
            double lowResValue = 0.0;
            int32_t lowResDiscrete = 0;
            if ( value120 != 0 )
            {
                AxisAccumulator &acc = client->axis[ orientation ];
                if ( acc.last120 == 0 || ( value120 < 0 ) != ( acc.last120 < 0 ) )
                    acc = {};

                acc.value120 += value120;
                acc.last120 = value120;
                acc.value += value;

                lowResDiscrete = acc.value120 / 120;
                if ( lowResDiscrete != 0 )
                {
                    acc.value120 -= lowResDiscrete * 120;
                    lowResValue = std::exchange( acc.value, 0.0 );
                }
            }

            for ( WlPointer *pointer : client->pointers )
            {
                wl_resource *resource = pointer->GetResource();
                uint32_t version = pointer->GetVersion();

                if ( version < WL_POINTER_AXIS_VALUE120_SINCE_VERSION && value120 != 0 && lowResDiscrete == 0 )
                    continue;

                if ( sendSource && version >= WL_POINTER_AXIS_SOURCE_SINCE_VERSION )
                    wl_pointer_send_axis_source( resource, source );

                if ( value == 0.0 )
                {
                    if ( version >= WL_POINTER_AXIS_STOP_SINCE_VERSION )
                        wl_pointer_send_axis_stop( resource, time, orientation );
                    continue;
                }

                if ( version >= WL_POINTER_AXIS_RELATIVE_DIRECTION_SINCE_VERSION )
                    wl_pointer_send_axis_relative_direction( resource, orientation, direction );

                if ( value120 == 0 )
                {
                    wl_pointer_send_axis( resource, time, orientation, wl_fixed_from_double( value ) );
                }
                else if ( version >= WL_POINTER_AXIS_VALUE120_SINCE_VERSION )
                {
                    wl_pointer_send_axis_value120( resource, orientation, value120 );
                    wl_pointer_send_axis( resource, time, orientation, wl_fixed_from_double( value ) );
                }
                else
                {
                    if ( version >= WL_POINTER_AXIS_DISCRETE_SINCE_VERSION )
                        wl_pointer_send_axis_discrete( resource, orientation, lowResDiscrete );
                    wl_pointer_send_axis( resource, time, orientation, wl_fixed_from_double( lowResValue ) );
                }
            }
        }

        void PointerFrame()
        {
            Client *client = GetPointerClient();
            if ( !client )
                return;

            m_pointer.sentAxisSource = false;

            for ( WlPointer *pointer : client->pointers )
                pointer->SendFrame();
        }

        WlSurface *GetPointerFocus() const { return m_pointer.focus; }
        wl_client *GetPointerFocusClient() const { return m_pointer.focus ? m_pointer.focus->GetClient() : nullptr; }
        double GetPointerX() const { return m_pointer.sx; }
        double GetPointerY() const { return m_pointer.sy; }
        size_t GetPointerButtonCount() const { return m_pointer.buttons.size(); }

        void SetCursorRequestHandler( std::function<void( const SeatCursorRequest & )> handler )
        {
            m_cursorRequestHandler = std::move( handler );
        }

        //
        // Keyboard
        //

        // Makes this the keyboard clients are shown. Each keyboard is on one seat at most.
        void SetKeyboard( SeatKeyboard *keyboard )
        {
            SeatKeyboard *old = m_keyboard.device;
            if ( old == keyboard )
                return;

            assert( !keyboard || !keyboard->m_seat || keyboard->m_seat == this );

            // Keyboards that share a keymap swap without clients compiling it again.
            bool keymapChanged = !old || !keyboard || old->GetKeymap() != keyboard->GetKeymap();

            if ( old )
                old->m_seat = nullptr;
            m_keyboard.device = keyboard;
            if ( !keyboard )
                return;

            keyboard->m_seat = this;

            for ( auto &[ wlClient, client ] : m_clients )
            {
                for ( WlKeyboard *resource : client.keyboards )
                {
                    if ( keymapChanged )
                        SendKeymap( resource );
                    SendRepeatInfo( resource );
                }
            }

            KeyboardSendModifiers( keyboard->GetModifiers() );
        }

        // Enters with what is held on the current keyboard.
        void KeyboardEnter( WlSurface *surface )
        {
            assert( surface && surface->IsAlive() );

            if ( m_keyboard.focus == surface )
                return;

            wl_client *oldClient = GetKeyboardFocusClient();
            KeyboardLeaveInternal( false );

            m_keyboard.focus = surface;
            wl_resource_add_destroy_listener( surface->GetResource(), m_keyboardFocusDestroyed.Get() );

            if ( Client *client = GetKeyboardClient() )
            {
                if ( !client->keyboards.empty() )
                {
                    uint32_t serial = NextSerial( *client );
                    for ( WlKeyboard *resource : client->keyboards )
                        SendKeyboardEnter( resource, serial );

                    KeyboardSendModifiers( m_keyboard.device ? m_keyboard.device->GetModifiers() : KeyboardModifiers{} );
                }
            }

            if ( oldClient != surface->GetClient() )
                NotifyKeyboardFocusChanged( oldClient, surface->GetClient() );
        }

        void KeyboardClearFocus()
        {
            KeyboardLeaveInternal( true );
        }

        void KeyboardKey( uint32_t time, uint32_t key, bool pressed )
        {
            Client *client = GetKeyboardClient();
            if ( !client || client->keyboards.empty() )
                return;

            uint32_t serial = NextSerial( *client );
            for ( WlKeyboard *resource : client->keyboards )
                wl_keyboard_send_key( resource->GetResource(), serial, time, key, pressed ? WL_KEYBOARD_KEY_STATE_PRESSED : WL_KEYBOARD_KEY_STATE_RELEASED );
        }

        void KeyboardSendModifiers( const KeyboardModifiers &modifiers )
        {
            Client *client = GetKeyboardClient();
            if ( !client || client->keyboards.empty() )
                return;

            uint32_t serial = NextSerial( *client );
            for ( WlKeyboard *resource : client->keyboards )
                wl_keyboard_send_modifiers( resource->GetResource(), serial, modifiers.depressed, modifiers.latched, modifiers.locked, modifiers.group );
        }

        SeatKeyboard *GetKeyboard() const { return m_keyboard.device; }
        WlSurface *GetKeyboardFocus() const { return m_keyboard.focus; }
        wl_client *GetKeyboardFocusClient() const { return m_keyboard.focus ? m_keyboard.focus->GetClient() : nullptr; }

        //
        // Touch
        //

        // Returns the serial the touch was sent with, or 0 if the surface's client takes no touches.
        uint32_t TouchDown( WlSurface *surface, uint32_t time, int32_t id, double sx, double sy )
        {
            assert( surface && surface->IsAlive() );

            Client *client = FindClient( surface->GetClient() );
            if ( !client || client->touches.empty() )
                return 0;

            std::erase_if( m_touchPoints, [id]( const TouchPoint &point ) { return point.id == id; } );
            m_touchPoints.push_back( TouchPoint{ id, surface->GetClient(), surface } );

            uint32_t serial = NextSerial( *client );
            for ( WlTouch *touch : client->touches )
                wl_touch_send_down( touch->GetResource(), serial, time, surface->GetResource(), id, wl_fixed_from_double( sx ), wl_fixed_from_double( sy ) );
            client->needsTouchFrame = true;
            return serial;
        }

        uint32_t TouchUp( uint32_t time, int32_t id )
        {
            Client *client = GetTouchClient( id );
            std::erase_if( m_touchPoints, [id]( const TouchPoint &point ) { return point.id == id; } );
            if ( !client )
                return 0;

            uint32_t serial = NextSerial( *client );
            for ( WlTouch *touch : client->touches )
                wl_touch_send_up( touch->GetResource(), serial, time, id );
            client->needsTouchFrame = true;
            return serial;
        }

        void TouchMotion( uint32_t time, int32_t id, double sx, double sy )
        {
            Client *client = GetTouchClient( id );
            if ( !client )
                return;

            for ( WlTouch *touch : client->touches )
                wl_touch_send_motion( touch->GetResource(), time, id, wl_fixed_from_double( sx ), wl_fixed_from_double( sy ) );
            client->needsTouchFrame = true;
        }

        void TouchFrame()
        {
            for ( auto &[ wlClient, client ] : m_clients )
            {
                if ( !std::exchange( client.needsTouchFrame, false ) )
                    continue;

                for ( WlTouch *touch : client.touches )
                    wl_touch_send_frame( touch->GetResource() );
            }
        }

        // The surface a touch went down on, if both are still there.
        WlSurface *GetTouchSurface( int32_t id )
        {
            TouchPoint *point = FindTouchPoint( id );
            return point && point->surface->IsAlive() ? point->surface.get() : nullptr;
        }

        const std::string &GetName() const { return m_name; }

    private:
        friend class WlSeat;
        friend class WlPointer;
        friend class WlKeyboard;
        friend class WlTouch;
        friend class SeatKeyboard;

        struct AxisAccumulator
        {
            int32_t value120 = 0;
            int32_t last120 = 0;
            double value = 0.0;
        };

        struct SerialRing
        {
            static constexpr size_t Capacity = 128;

            struct Range
            {
                uint32_t minIncl = 0;
                uint32_t maxIncl = 0;
            };

            Range data[Capacity]{};
            size_t count = 0;
            size_t end = 0;

            void Record( uint32_t serial )
            {
                if ( count == 0 )
                {
                    data[0] = { serial, serial };
                    count = 1;
                    end = 0;
                    return;
                }

                if ( data[end].maxIncl + 1 == serial )
                {
                    data[end].maxIncl = serial;
                    return;
                }

                if ( count < Capacity )
                    ++count;
                end = ( end + 1 ) % Capacity;
                data[end] = { serial, serial };
            }

            bool Contains( uint32_t serial, uint32_t currentDisplaySerial ) const
            {
                if ( count == 0 || ( currentDisplaySerial - serial ) > ( std::numeric_limits<uint32_t>::max() / 2 ) )
                    return false;

                for ( size_t i = 0; i < count; ++i )
                {
                    size_t idx = ( end + Capacity - i ) % Capacity;
                    if ( ( serial - data[idx].minIncl ) <= ( data[idx].maxIncl - data[idx].minIncl ) )
                        return true;
                }
                return false;
            }
        };

        // What one wl_client holds of the seat.
        struct Client
        {
            std::vector<WlSeat *> seats;
            std::vector<WlPointer *> pointers;
            std::vector<WlKeyboard *> keyboards;
            std::vector<WlTouch *> touches;

            AxisAccumulator axis[2];
            bool needsTouchFrame = false;
            SerialRing serials;

            bool IsEmpty() const
            {
                return seats.empty() && pointers.empty() && keyboards.empty() && touches.empty();
            }
        };

        // Lasts until its up, as the client is still owed one after the surface goes.
        struct TouchPoint
        {
            int32_t id = 0;
            wl_client *client = nullptr;
            Rc<WlSurface> surface;
        };

        struct PressedButton
        {
            uint32_t button = 0;
            uint32_t count = 0;
        };

        static void Unlink( WaylandListener &listener )
        {
            wl_list_remove( &listener.Get()->link );
            wl_list_init( &listener.Get()->link );
        }

        Client *FindClient( wl_client *client )
        {
            auto iter = m_clients.find( client );
            return iter != m_clients.end() ? &iter->second : nullptr;
        }

        const Client *FindClient( wl_client *client ) const
        {
            auto iter = m_clients.find( client );
            return iter != m_clients.end() ? &iter->second : nullptr;
        }

        Client *GetPointerClient()
        {
            return m_pointer.focus ? FindClient( m_pointer.focus->GetClient() ) : nullptr;
        }

        Client *GetKeyboardClient()
        {
            return m_keyboard.focus ? FindClient( m_keyboard.focus->GetClient() ) : nullptr;
        }

        void SendKeymap( WlKeyboard *resource )
        {
            SeatKeyboard *keyboard = m_keyboard.device;
            if ( keyboard->m_keymap )
            {
                wl_keyboard_send_keymap( resource->GetResource(), WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, keyboard->m_keymapFd, keyboard->m_keymapSize );
                return;
            }

            int fd = open( "/dev/null", O_RDONLY | O_CLOEXEC );
            if ( fd < 0 )
                return;

            wl_keyboard_send_keymap( resource->GetResource(), WL_KEYBOARD_KEYMAP_FORMAT_NO_KEYMAP, fd, 0 );
            close( fd );
        }

        void SendRepeatInfo( WlKeyboard *resource )
        {
            if ( resource->GetVersion() >= WL_KEYBOARD_REPEAT_INFO_SINCE_VERSION )
                wl_keyboard_send_repeat_info( resource->GetResource(), m_keyboard.device->m_repeatRate, m_keyboard.device->m_repeatDelay );
        }

        void SendKeyboardEnter( WlKeyboard *resource, uint32_t serial )
        {
            std::span<const uint32_t> pressed = m_keyboard.device ? m_keyboard.device->GetPressedKeys() : std::span<const uint32_t>{};
            wl_array keys =
            {
                .size = pressed.size_bytes(),
                .alloc = 0,
                .data = const_cast<uint32_t *>( pressed.data() ),
            };
            wl_keyboard_send_enter( resource->GetResource(), serial, m_keyboard.focus->GetResource(), &keys );
        }

        void KeyboardLeaveInternal( bool notify )
        {
            if ( !m_keyboard.focus )
                return;

            wl_client *oldClient = m_keyboard.focus->GetClient();
            if ( Client *client = GetKeyboardClient() )
            {
                if ( !client->keyboards.empty() )
                {
                    uint32_t serial = NextSerial( *client );
                    for ( WlKeyboard *resource : client->keyboards )
                        wl_keyboard_send_leave( resource->GetResource(), serial, m_keyboard.focus->GetResource() );
                }
            }

            Unlink( m_keyboardFocusDestroyed );
            m_keyboard.focus = nullptr;

            if ( notify && oldClient )
                NotifyKeyboardFocusChanged( oldClient, nullptr );
        }

        void NotifyPointerFocusChanged( wl_client *oldClient, wl_client *newClient )
        {
            auto observers = m_observers;
            for ( ISeatObserver *observer : observers )
            {
                if ( std::ranges::contains( m_observers, observer ) )
                    observer->OnPointerFocusChanged( *this, oldClient, newClient );
            }
        }

        void NotifyKeyboardFocusChanged( wl_client *oldClient, wl_client *newClient )
        {
            auto observers = m_observers;
            for ( ISeatObserver *observer : observers )
            {
                if ( std::ranges::contains( m_observers, observer ) )
                    observer->OnKeyboardFocusChanged( *this, oldClient, newClient );
            }
        }

        void OnTouchCreated( WlTouch *touch )
        {
            m_clients[ touch->GetClient() ].touches.push_back( touch );
        }

        void OnKeyboardCreated( WlKeyboard *resource )
        {
            Client &client = m_clients[ resource->GetClient() ];
            client.keyboards.push_back( resource );

            if ( !m_keyboard.device )
                return;

            SendKeymap( resource );
            SendRepeatInfo( resource );

            // A keyboard made under the focus is told it has it.
            if ( m_keyboard.focus && m_keyboard.focus->GetClient() == resource->GetClient() )
            {
                const KeyboardModifiers &modifiers = m_keyboard.device->GetModifiers();
                SendKeyboardEnter( resource, NextSerial( client ) );
                wl_keyboard_send_modifiers( resource->GetResource(), NextSerial( client ), modifiers.depressed, modifiers.latched, modifiers.locked, modifiers.group );
            }
        }

        void OnKeymapChanged()
        {
            for ( auto &[ wlClient, client ] : m_clients )
            {
                for ( WlKeyboard *resource : client.keyboards )
                    SendKeymap( resource );
            }
        }

        void OnRepeatInfoChanged()
        {
            for ( auto &[ wlClient, client ] : m_clients )
            {
                for ( WlKeyboard *resource : client.keyboards )
                    SendRepeatInfo( resource );
            }
        }

        TouchPoint *FindTouchPoint( int32_t id )
        {
            auto iter = std::ranges::find( m_touchPoints, id, &TouchPoint::id );
            return iter != m_touchPoints.end() ? &*iter : nullptr;
        }

        Client *GetTouchClient( int32_t id )
        {
            TouchPoint *point = FindTouchPoint( id );
            return point ? FindClient( point->client ) : nullptr;
        }

        template <typename T>
        void Remove( wl_client *wlClient, std::vector<T *> Client::*list, T *object )
        {
            auto iter = m_clients.find( wlClient );
            if ( iter == m_clients.end() )
                return;

            std::erase( iter->second.*list, object );
            if ( !iter->second.IsEmpty() )
                return;

            m_clients.erase( iter );
            // Another client could be handed the same address.
            std::erase_if( m_touchPoints, [wlClient]( const TouchPoint &point ) { return point.client == wlClient; } );
        }

        uint32_t NextSerial()
        {
            uint32_t serial = wl_display_next_serial( m_display->GetWlDisplay() );
            // 0 means no serial to the callers.
            if ( serial == 0 )
                serial = wl_display_next_serial( m_display->GetWlDisplay() );
            return serial;
        }

        uint32_t NextSerial( Client &client )
        {
            uint32_t serial = NextSerial();
            client.serials.Record( serial );
            return serial;
        }

        void SendPointerEnter( WlPointer *pointer, uint32_t serial, WlSurface *surface, double sx, double sy )
        {
            wl_pointer_send_enter( pointer->GetResource(), serial, surface->GetResource(), wl_fixed_from_double( sx ), wl_fixed_from_double( sy ) );
            pointer->SendFrame();
        }

        void PointerLeaveInternal( bool notify )
        {
            if ( !m_pointer.focus )
                return;

            wl_client *oldClient = m_pointer.focus->GetClient();
            if ( Client *client = GetPointerClient() )
            {
                if ( !client->pointers.empty() )
                {
                    uint32_t serial = NextSerial( *client );
                    for ( WlPointer *pointer : client->pointers )
                    {
                        wl_pointer_send_leave( pointer->GetResource(), serial, m_pointer.focus->GetResource() );
                        pointer->SendFrame();
                    }
                }
            }

            Unlink( m_pointerFocusDestroyed );
            m_pointer.focus = nullptr;
            PointerWarp( NAN, NAN );
            m_pointer.buttons.clear();

            if ( notify && oldClient )
                NotifyPointerFocusChanged( oldClient, nullptr );
        }

        void OnSeatBound( WlSeat *seat )
        {
            m_clients[ seat->GetClient() ].seats.push_back( seat );

            if ( seat->GetVersion() >= WL_SEAT_NAME_SINCE_VERSION )
                wl_seat_send_name( seat->GetResource(), m_name.c_str() );
            wl_seat_send_capabilities( seat->GetResource(), Capabilities );
        }

        void OnPointerCreated( WlPointer *pointer )
        {
            Client &client = m_clients[ pointer->GetClient() ];
            client.pointers.push_back( pointer );

            // A pointer made under the focus is told where it is.
            if ( m_pointer.focus && m_pointer.focus->GetClient() == pointer->GetClient() )
                SendPointerEnter( pointer, NextSerial( client ), m_pointer.focus, m_pointer.sx, m_pointer.sy );
        }

        WaylandDisplay *m_display = nullptr;
        std::string m_name;
        Rc<WaylandGlobal> m_global;

        std::unordered_map<wl_client *, Client> m_clients;

        struct
        {
            WlSurface *focus = nullptr;
            double sx = NAN;
            double sy = NAN;
            std::vector<PressedButton> buttons;
            bool sentAxisSource = false;
        } m_pointer;
        WaylandListener m_pointerFocusDestroyed;

        struct
        {
            SeatKeyboard *device = nullptr;
            WlSurface *focus = nullptr;
        } m_keyboard;
        WaylandListener m_keyboardFocusDestroyed;

        std::vector<TouchPoint> m_touchPoints;
        std::vector<ISeatObserver *> m_observers;

        std::function<void( const SeatCursorRequest & )> m_cursorRequestHandler;
    };

    //
    // SeatKeyboard
    //

    inline SeatKeyboard::~SeatKeyboard()
    {
        if ( m_seat )
            m_seat->SetKeyboard( nullptr );

        xkb_state_unref( m_state );
        xkb_keymap_unref( m_keymap );
        if ( m_keymapFd >= 0 )
            close( m_keymapFd );
    }

    inline bool SeatKeyboard::SetKeymap( xkb_keymap *keymap )
    {
        if ( !keymap )
        {
            if ( !m_keymap )
                return true;

            xkb_state_unref( m_state );
            xkb_keymap_unref( m_keymap );
            if ( m_keymapFd >= 0 )
                close( m_keymapFd );

            m_keymap = nullptr;
            m_state = nullptr;
            m_keymapText.clear();
            m_keymapFd = -1;
            m_keymapSize = 0;

            if ( m_seat )
                m_seat->OnKeymapChanged();
            return true;
        }

        char *text = xkb_keymap_get_as_string( keymap, XKB_KEYMAP_FORMAT_TEXT_V1 );
        if ( !text )
            return false;

        std::string newText( text );
        free( text );

        if ( m_keymap && m_state && m_keymapText == newText )
            return true;

        xkb_state *state = xkb_state_new( keymap );
        size_t size = newText.size() + 1;
        int fd = state ? CreateReadOnlyFile( newText.c_str(), size ) : -1;
        if ( fd < 0 )
        {
            xkb_state_unref( state );
            return false;
        }

        xkb_state_unref( m_state );
        xkb_keymap_unref( m_keymap );
        if ( m_keymapFd >= 0 )
            close( m_keymapFd );

        m_keymap = xkb_keymap_ref( keymap );
        m_state = state;
        m_keymapText = std::move( newText );
        m_keymapFd = fd;
        m_keymapSize = size;

        // What is held stays held in the new keymap.
        for ( uint32_t key : m_pressedKeys )
            xkb_state_update_key( m_state, key + 8, XKB_KEY_DOWN );
        ReadModifiers();

        if ( m_seat )
            m_seat->OnKeymapChanged();
        return true;
    }

    inline void SeatKeyboard::SetRepeatInfo( int32_t rate, int32_t delay )
    {
        if ( m_repeatRate == rate && m_repeatDelay == delay )
            return;

        m_repeatRate = rate;
        m_repeatDelay = delay;

        if ( m_seat )
            m_seat->OnRepeatInfoChanged();
    }

    //
    // WlPointer
    //

    inline void WlPointer::OnResourceDestroyed()
    {
        if ( m_seat )
            m_seat->Remove( GetClient(), &Seat::Client::pointers, this );
    }

    inline void WlPointer::wire_set_cursor( uint32_t serial, wl_resource *surfaceResource, int32_t hotspotX, int32_t hotspotY )
    {
        if ( !m_seat )
            return;

        WlSurface *surface = surfaceResource ? WaylandResource::FromWlResource<WlSurface>( surfaceResource ) : nullptr;
        if ( surface && !surface->SetStatelessRole( k_CursorRoleName ) )
        {
            wl_resource_post_error( m_resource, WL_POINTER_ERROR_ROLE,
                "wl_surface@%u already has another role", wl_resource_get_id( surfaceResource ) );
            return;
        }

        if ( !m_seat->m_cursorRequestHandler )
            return;

        m_seat->m_cursorRequestHandler( SeatCursorRequest
        {
            .client = GetClient(),
            .serial = serial,
            .surface = surface,
            .hotspotX = hotspotX,
            .hotspotY = hotspotY,
        } );
    }

    inline const struct wl_pointer_interface WlPointer::Implementation =
    {
        WL_PROTO_WIRE( WlPointer, set_cursor ),
        WL_PROTO_DESTROY( release ),
    };

    //
    // WlKeyboard
    //

    inline void WlKeyboard::OnResourceDestroyed()
    {
        if ( m_seat )
            m_seat->Remove( GetClient(), &Seat::Client::keyboards, this );
    }

    inline const struct wl_keyboard_interface WlKeyboard::Implementation =
    {
        WL_PROTO_DESTROY( release ),
    };

    //
    // WlTouch
    //

    inline void WlTouch::OnResourceDestroyed()
    {
        if ( m_seat )
            m_seat->Remove( GetClient(), &Seat::Client::touches, this );
    }

    inline const struct wl_touch_interface WlTouch::Implementation =
    {
        WL_PROTO_DESTROY( release ),
    };

    //
    // WlSeat
    //

    inline WlSeat::WlSeat( WaylandResourceDesc desc, Seat *seat )
        : WaylandResource{ desc }
        , m_seat{ seat }
    {
        m_seat->OnSeatBound( this );
    }

    inline void WlSeat::OnResourceDestroyed()
    {
        if ( m_seat )
            m_seat->Remove( GetClient(), &Seat::Client::seats, this );
    }

    inline void WlSeat::wire_get_pointer( uint32_t id )
    {
        WlPointer *pointer = WaylandResource::Create<WlPointer>( GetClient(), m_version, id, m_seat );
        if ( pointer && m_seat )
            m_seat->OnPointerCreated( pointer );
    }

    inline void WlSeat::wire_get_keyboard( uint32_t id )
    {
        WlKeyboard *keyboard = WaylandResource::Create<WlKeyboard>( GetClient(), m_version, id, m_seat );
        if ( keyboard && m_seat )
            m_seat->OnKeyboardCreated( keyboard );
    }

    inline void WlSeat::wire_get_touch( uint32_t id )
    {
        WlTouch *touch = WaylandResource::Create<WlTouch>( GetClient(), m_version, id, m_seat );
        if ( touch && m_seat )
            m_seat->OnTouchCreated( touch );
    }

    inline const struct wl_seat_interface WlSeat::Implementation =
    {
        WL_PROTO_WIRE( WlSeat, get_pointer ),
        WL_PROTO_WIRE( WlSeat, get_keyboard ),
        WL_PROTO_WIRE( WlSeat, get_touch ),
        WL_PROTO_DESTROY( release ),
    };

}
