#pragma once

#include <Lilypad/Utils/DeletePtr.h>
#include <Lilypad/Utils/Fd.h>
#include <Lilypad/Utils/NonCopyable.h>
#include <Lilypad/Utils/ObserverList.h>
#include <Lilypad/Wayland/Utils/WaylandDisplay.h>
#include <Lilypad/Wayland/Utils/WaylandListener.h>
#include <Lilypad/Wayland/Utils/WaylandProtocol.h>
#include <Lilypad/Wayland/Core/wl_surface.h>

#include <cmath>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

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
            return WaylandResource::TryFromWlResource<WlPointer>( resource );
        }

        Seat *GetSeat() const { return m_seat; }

        void OnResourceDestroyed() override;

        void wire_set_cursor( u32 serial, wl_resource *surface, i32 hotspotX, i32 hotspotY );

        void SendFrame()
        {
            m_sentAxisSource = false;
            if ( m_version >= WL_POINTER_FRAME_SINCE_VERSION )
                wl_pointer_send_frame( m_resource );
        }

    private:
        friend class Seat;

        Seat *m_seat = nullptr;
        bool m_sentAxisSource = false;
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
            return WaylandResource::TryFromWlResource<WlSeat>( resource );
        }

        Seat *GetSeat() const { return m_seat; }

        void OnResourceDestroyed() override;

        void wire_get_pointer( u32 id );
        void wire_get_keyboard( u32 id );
        void wire_get_touch( u32 id );

    private:
        friend class Seat;

        Seat *m_seat = nullptr;
    };

    struct KeyboardModifiers
    {
        u32 depressed = 0;
        u32 latched = 0;
        u32 locked = 0;
        u32 group = 0;

        bool operator == ( const KeyboardModifiers & ) const = default;
    };

    class SeatKeyboard : public NonCopyable
    {
    public:
        SeatKeyboard() = default;
        ~SeatKeyboard();

        // Passing null clears the keymap. Fails without replacing the current one if sharing fails.
        bool SetKeymap( xkb_keymap *keymap );
        void SetRepeatInfo( i32 rate, i32 delay );

        // Updates pressed keys without modifying xkb state or modifiers.
        bool SetKeyPressed( u32 key, bool pressed );

        void SetModifiers( const KeyboardModifiers &modifiers );

        xkb_keymap *GetKeymap() const { return m_keymap; }
        xkb_state *GetXkbState() const { return m_state; }
        const KeyboardModifiers &GetModifiers() const { return m_modifiers; }
        std::span<const u32> GetPressedKeys() const { return m_pressedKeys; }

    private:
        friend class Seat;

        static Fd CreateReadOnlyFile( const char *data, size_t size );

        Seat *m_seat = nullptr;

        DeletePtr<xkb_keymap, xkb_keymap_unref> m_keymap;
        DeletePtr<xkb_state, xkb_state_unref> m_state;
        std::string m_keymapText;
        Fd m_keymapFd;
        u32 m_keymapSize = 0;

        i32 m_repeatRate = 25;
        i32 m_repeatDelay = 600;

        KeyboardModifiers m_modifiers;
        std::vector<u32> m_pressedKeys;
    };

    struct SeatCursorRequest
    {
        wl_client *client = nullptr;
        u32 serial = 0;
        WlSurface *surface = nullptr;
        i32 hotspotX = 0;
        i32 hotspotY = 0;
    };

    class ISeatGrab
    {
    public:
        virtual ~ISeatGrab() = default;
        virtual wl_client *GetGrabClient() const = 0;
        virtual WlSurface *GetGrabKeyboardFocus() const { return nullptr; }
        virtual void OnGrabCancelled() = 0;
    };

    class Seat : public NonCopyable
    {
    public:
        static constexpr u32 Capabilities = WL_SEAT_CAPABILITY_POINTER | WL_SEAT_CAPABILITY_KEYBOARD | WL_SEAT_CAPABILITY_TOUCH;

        Seat( WaylandDisplay *display, std::string name );
        ~Seat();

        void AddObserver( ISeatObserver *observer );
        void RemoveObserver( ISeatObserver *observer );

        void StartGrab( ISeatGrab *grab );
        void UpdateGrabFocus( ISeatGrab *grab );
        void EndGrab( ISeatGrab *grab );
        void CancelGrab();

        WaylandDisplay *GetDisplay() const { return m_display; }

        bool ValidateEventSerial( wl_client *wlClient, u32 serial ) const;

        //
        // Pointer
        //

        void PointerEnter( WlSurface *surface, double sx, double sy );
        void PointerClearFocus();

        // Updates pointer coordinates without sending a motion event.
        void PointerWarp( double sx, double sy );
        void PointerMotion( u32 time, double sx, double sy );

        u32 PointerButton( u32 time, u32 button, bool pressed );

        // value120 is 0 for continuous scrolling, and a value of 0 ends the axis.
        void PointerAxis( u32 time, wl_pointer_axis orientation, double value, i32 value120,
            wl_pointer_axis_source source, wl_pointer_axis_relative_direction direction );
        void PointerFrame();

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

        void SetKeyboard( SeatKeyboard *keyboard );

        void KeyboardEnter( WlSurface *surface );
        void KeyboardClearFocus();
        void KeyboardKey( u32 time, u32 key, bool pressed );
        void KeyboardSendModifiers( const KeyboardModifiers &modifiers );

        SeatKeyboard *GetKeyboard() const { return m_keyboard.device; }
        WlSurface *GetKeyboardFocus() const { return m_keyboard.focus; }
        wl_client *GetKeyboardFocusClient() const { return m_keyboard.focus ? m_keyboard.focus->GetClient() : nullptr; }

        //
        // Touch
        //

        u32 TouchDown( WlSurface *surface, u32 time, i32 id, double sx, double sy );
        u32 TouchUp( u32 time, i32 id );
        void TouchMotion( u32 time, i32 id, double sx, double sy );
        void TouchFrame();

        WlSurface *GetTouchSurface( i32 id );

        const std::string &GetName() const { return m_name; }

    private:
        friend class WlSeat;
        friend class WlPointer;
        friend class WlKeyboard;
        friend class WlTouch;
        friend class SeatKeyboard;

        struct AxisAccumulator
        {
            i32 value120 = 0;
            i32 last120 = 0;
            double value = 0.0;
        };

        struct SerialRing
        {
            static constexpr size_t Capacity = 128;

            struct Range
            {
                u32 minIncl = 0;
                u32 maxIncl = 0;
            };

            Range data[Capacity]{};
            size_t count = 0;
            size_t end = 0;

            void Record( u32 serial );
            bool Contains( u32 serial, u32 currentDisplaySerial ) const;
        };

        struct Client
        {
            std::vector<WlSeat *> seats;
            std::vector<WlPointer *> pointers;
            std::vector<WlKeyboard *> keyboards;
            std::vector<WlTouch *> touches;

            AxisAccumulator axis[2];
            u32 pointerEnterSerial = 0;
            bool hasPointerEnterSerial = false;
            bool needsTouchFrame = false;
            SerialRing serials;

            bool IsEmpty() const
            {
                return seats.empty() && pointers.empty() && keyboards.empty() && touches.empty();
            }
        };

        // Kept until TouchUp since the client still needs the up event even if the surface is destroyed.
        struct TouchPoint
        {
            i32 id = 0;
            wl_client *client = nullptr;
            Rc<WlSurface> surface;
        };

        struct PressedButton
        {
            u32 button = 0;
            u32 count = 0;
        };

        static void Unlink( WaylandListener &listener );

        Client *FindClient( wl_client *client );
        const Client *FindClient( wl_client *client ) const;
        Client *GetPointerClient();
        Client *GetKeyboardClient();

        void SendKeymap( WlKeyboard *resource );
        void SendRepeatInfo( WlKeyboard *resource );
        void SendKeyboardEnter( WlKeyboard *resource, u32 serial );
        void KeyboardEnterInternal( WlSurface *surface );
        void KeyboardLeaveInternal( bool notify );
        void SetKeyboardRestoreFocus( WlSurface *surface );
        void ClearKeyboardRestoreFocus();
        void ApplyGrabKeyboardFocus();
        void RestoreKeyboardFocus();

        void NotifyPointerFocusChanged( wl_client *oldClient, wl_client *newClient );
        void NotifyKeyboardFocusChanged( wl_client *oldClient, wl_client *newClient );

        void OnTouchCreated( WlTouch *touch );
        void OnKeyboardCreated( WlKeyboard *resource );
        void OnKeymapChanged();
        void OnRepeatInfoChanged();

        TouchPoint *FindTouchPoint( i32 id );
        Client *GetTouchClient( i32 id );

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
            // Clear stale touch points so a newly allocated wl_client at the same address can't inherit them.
            std::erase_if( m_touchPoints, [wlClient]( const TouchPoint &point ) { return point.client == wlClient; } );
        }

        u32 NextSerial();
        u32 NextSerial( Client &client );

        void SendPointerEnter( WlPointer *pointer, u32 serial, WlSurface *surface, double sx, double sy );
        void PointerLeaveInternal( bool notify );

        void OnSeatBound( WlSeat *seat );
        void OnPointerCreated( WlPointer *pointer );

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
        } m_pointer;
        WaylandListener m_pointerFocusDestroyed;

        struct
        {
            SeatKeyboard *device = nullptr;
            WlSurface *focus = nullptr;
            WlSurface *restoreFocus = nullptr;
            bool hasRestoreFocus = false;
        } m_keyboard;
        WaylandListener m_keyboardFocusDestroyed;
        WaylandListener m_keyboardRestoreFocusDestroyed;

        std::vector<TouchPoint> m_touchPoints;
        ObserverList<ISeatObserver> m_observers;

        std::function<void( const SeatCursorRequest & )> m_cursorRequestHandler;
        ISeatGrab *m_grab = nullptr;
    };

    inline const struct wl_pointer_interface WlPointer::Implementation =
    {
        WL_PROTO_WIRE( WlPointer, set_cursor ),
        WL_PROTO_DESTROY( release ),
    };

    inline const struct wl_keyboard_interface WlKeyboard::Implementation =
    {
        WL_PROTO_DESTROY( release ),
    };

    inline const struct wl_touch_interface WlTouch::Implementation =
    {
        WL_PROTO_DESTROY( release ),
    };

    inline const struct wl_seat_interface WlSeat::Implementation =
    {
        WL_PROTO_WIRE( WlSeat, get_pointer ),
        WL_PROTO_WIRE( WlSeat, get_keyboard ),
        WL_PROTO_WIRE( WlSeat, get_touch ),
        WL_PROTO_DESTROY( release ),
    };

}
