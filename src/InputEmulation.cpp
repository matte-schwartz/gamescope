#if HAVE_LIBEIS

#include <libeis.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "backend.h"
#include "InputEmulation.h"
#include "wlserver.hpp"

static LogScope gamescope_ei("gamescope_ei");

namespace gamescope
{
    GamescopeInputServer::GamescopeInputServer()
    {
    }

    GamescopeInputServer::~GamescopeInputServer()
    {
        eis_unref( m_pEis );
        m_pEis = nullptr;
        // We don't own the fd.
        m_nFd = -1;
    }

    bool GamescopeInputServer::Init( const char *pszSocketPath )
    {
        if ( !pszSocketPath || !*pszSocketPath )
        {
            gamescope_ei.errorf( "No Gamescope EIS socket path!" );
            return false;
        }

        m_pEis = eis_new( nullptr );
        if ( !m_pEis )
        {
            gamescope_ei.errorf( "Failed to create eis." );
            return false;
        }

        if ( eis_setup_backend_socket( m_pEis, pszSocketPath ) != 0 )
        {
            gamescope_ei.errorf( "Failed to init eis: %s", strerror( errno ) );
            return false;
        }

        m_nFd = eis_get_fd( m_pEis );
        if ( m_nFd < 0 )
        {
            gamescope_ei.errorf( "Failed to get eis fd" );
            return false;
        }

        return true;
    }

    int GamescopeInputServer::GetFD()
    {
        return m_nFd;
    }

    void GamescopeInputServer::ReleaseClientKeys( eis_client *pClient )
    {
        auto it = m_ClientPressedKeys.find( pClient );
        if ( it == m_ClientPressedKeys.end() )
            return;

        for ( uint32_t uKey : it->second )
        {
            auto countIt = m_KeyRefCounts.find( uKey );
            if ( countIt == m_KeyRefCounts.end() || --countIt->second > 0 )
                continue;

            m_KeyRefCounts.erase( countIt );
            wlserver_emit( [uKey, uTime = ++m_uSequence]
            {
                wlserver_key( uKey, false, uTime );
            } );
        }
        m_ClientPressedKeys.erase( it );
    }

    void GamescopeInputServer::OnPollIn()
    {
        eis_dispatch( m_pEis );

        while ( eis_event *pEisEvent = eis_get_event( m_pEis ) )
        {
            switch ( eis_event_get_type( pEisEvent ) )
            {
                case EIS_EVENT_CLIENT_CONNECT:
                {
                    eis_client *pClient = eis_event_get_client( pEisEvent );
                    eis_client_connect( pClient );

                    eis_seat *pSeat = eis_client_new_seat( pClient, "chair" );
                    eis_seat_configure_capability( pSeat, EIS_DEVICE_CAP_POINTER );
                    eis_seat_configure_capability( pSeat, EIS_DEVICE_CAP_POINTER_ABSOLUTE );
                    eis_seat_configure_capability( pSeat, EIS_DEVICE_CAP_KEYBOARD );
                    //eis_seat_configure_capability( pSeat, EIS_DEVICE_CAP_TOUCH );
                    eis_seat_configure_capability( pSeat, EIS_DEVICE_CAP_BUTTON );
                    eis_seat_configure_capability( pSeat, EIS_DEVICE_CAP_SCROLL );
                    eis_seat_add( pSeat );
                    // Unref it now that we no longer need it, and gave it over to eis.
                    eis_seat_unref( pSeat );
                }
                break;

                case EIS_EVENT_CLIENT_DISCONNECT:
                {
                    eis_client *pClient = eis_event_get_client( pEisEvent );
                    ReleaseClientKeys( pClient );
                    eis_client_disconnect( pClient );
                }
                break;

                case EIS_EVENT_SEAT_BIND:
                {
                    eis_client *pClient = eis_event_get_client( pEisEvent );
                    eis_seat *pSeat = eis_event_get_seat( pEisEvent );

                    bool bWantsDevice = eis_event_seat_has_capability( pEisEvent, EIS_DEVICE_CAP_POINTER ) || 
                                        eis_event_seat_has_capability( pEisEvent, EIS_DEVICE_CAP_POINTER_ABSOLUTE ) ||
                                        eis_event_seat_has_capability( pEisEvent, EIS_DEVICE_CAP_BUTTON ) ||
                                        eis_event_seat_has_capability( pEisEvent, EIS_DEVICE_CAP_SCROLL ) ||
                                        eis_event_seat_has_capability( pEisEvent, EIS_DEVICE_CAP_KEYBOARD );

                    bool bHasDevice = eis_client_get_user_data( pClient ) != nullptr;

                    if ( bWantsDevice && !bHasDevice )
                    {
                        eis_device *pVirtualInput = eis_seat_new_device( pSeat );
                        eis_device_configure_name( pVirtualInput, "Gamescope Virtual Input" );
                        eis_device_configure_capability( pVirtualInput, EIS_DEVICE_CAP_POINTER );
                        eis_device_configure_capability( pVirtualInput, EIS_DEVICE_CAP_POINTER_ABSOLUTE );
                        eis_device_configure_capability( pVirtualInput, EIS_DEVICE_CAP_BUTTON );
                        eis_device_configure_capability( pVirtualInput, EIS_DEVICE_CAP_SCROLL );
                        eis_device_configure_capability( pVirtualInput, EIS_DEVICE_CAP_KEYBOARD );
                        // Can add this someday if we want it.
                        //eis_device_configure_capability( pVirtualInput, EIS_DEVICE_CAP_TOUCH );

                        eis_region *pVirtualInputRegion = eis_device_new_region( pVirtualInput );
                        eis_region_set_mapping_id( pVirtualInputRegion, "Mr. Worldwide" );
                        eis_region_set_size( pVirtualInputRegion, INT32_MAX, INT32_MAX );
                        eis_region_set_offset( pVirtualInputRegion, 0, 0 );
                        eis_region_add( pVirtualInputRegion );
                        // We don't want this anymore, but pVirtualInput can own it
                        eis_region_unref( pVirtualInputRegion );

                        eis_device_add( pVirtualInput );
                        eis_device_resume( pVirtualInput );
                        if ( !eis_client_is_sender( pClient ) )
                            eis_device_start_emulating( pVirtualInput, ++m_uSequence );

                        // We have a ref on pVirtualInput, store that in pClient's userdata so we can remove device later.
                        eis_client_set_user_data( pClient, (void *) pVirtualInput );
                    }
                    else if ( !bWantsDevice && bHasDevice )
                    {
                        ReleaseClientKeys( pClient );
                        eis_device *pDevice = (eis_device *) eis_client_get_user_data( pClient );
                        eis_device_remove( pDevice );
                        eis_device_unref( pDevice );
                        eis_client_set_user_data( pClient, nullptr );
                    }
                    else if ( bHasDevice && !eis_event_seat_has_capability( pEisEvent, EIS_DEVICE_CAP_KEYBOARD ) )
                    {
                        ReleaseClientKeys( pClient );
                    }
                }
                break;

                case EIS_EVENT_DEVICE_CLOSED:
                {
                    eis_client *pClient = eis_event_get_client( pEisEvent );
                    eis_device *pDevice = eis_event_get_device( pEisEvent );

                    ReleaseClientKeys( pClient );
                    // Remove the device from our tracking on the client.
                    eis_device_remove( pDevice );
                    eis_device_unref( pDevice );
                    eis_client_set_user_data( pClient, nullptr );
                }
                break;

                case EIS_EVENT_DEVICE_START_EMULATING:
                case EIS_EVENT_DEVICE_STOP_EMULATING:
                {
                    // Don't care.
                }
                break;

                case EIS_EVENT_POINTER_MOTION:
                {
                    GetBackend()->NotifyPhysicalInput( InputType::Mouse );

                    wlserver_emit( [flDx = eis_event_pointer_get_dx( pEisEvent ), flDy = eis_event_pointer_get_dy( pEisEvent ), uTime = ++m_uSequence]
                    {
                        wlserver_mousemotion( flDx, flDy, uTime );
                    } );
                }
                break;

                case EIS_EVENT_POINTER_MOTION_ABSOLUTE:
                {
                    GetBackend()->NotifyPhysicalInput( InputType::Mouse );

                    wlserver_emit( [flX = eis_event_pointer_get_absolute_x( pEisEvent ), flY = eis_event_pointer_get_absolute_y( pEisEvent ), uTime = ++m_uSequence]
                    {
                        wlserver_mousewarp( flX, flY, uTime, true );
                    } );
                }
                break;

                case EIS_EVENT_BUTTON_BUTTON:
                {
                    wlserver_emit( [uButton = eis_event_button_get_button( pEisEvent ), bPress = eis_event_button_get_is_press( pEisEvent ), uTime = ++m_uSequence]
                    {
                        wlserver_mousebutton( uButton, bPress, uTime );
                    } );
                }
                break;

                case EIS_EVENT_SCROLL_DELTA:
                {
                    wlserver_emit( [flDx = eis_event_scroll_get_dx( pEisEvent ), flDy = eis_event_scroll_get_dy( pEisEvent ), uTime = ++m_uSequence]
                    {
                        wlserver_mousewheel( flDx, flDy, uTime );
                    } );
                }
                break;

                case EIS_EVENT_SCROLL_DISCRETE:
                {
                    m_flScrollAccum[0] += eis_event_scroll_get_discrete_dx( pEisEvent ) / 120.0;
                    m_flScrollAccum[1] += eis_event_scroll_get_discrete_dy( pEisEvent ) / 120.0;
                }
                break;

                case EIS_EVENT_KEYBOARD_KEY:
                {
                    eis_client *pClient = eis_event_get_client( pEisEvent );
                    uint32_t uKey = eis_event_keyboard_get_key( pEisEvent );
                    bool bPress = eis_event_keyboard_get_key_is_press( pEisEvent );
                    std::vector<uint32_t> &keys = m_ClientPressedKeys[ pClient ];
                    bool bEmit = false;
                    if ( bPress )
                    {
                        if ( !std::ranges::contains( keys, uKey ) )
                        {
                            keys.push_back( uKey );
                            bEmit = ++m_KeyRefCounts[ uKey ] == 1;
                        }
                    }
                    else if ( std::erase( keys, uKey ) > 0 )
                    {
                        auto countIt = m_KeyRefCounts.find( uKey );
                        if ( countIt != m_KeyRefCounts.end() && --countIt->second == 0 )
                        {
                            m_KeyRefCounts.erase( countIt );
                            bEmit = true;
                        }
                    }

                    if ( bEmit )
                    {
                        wlserver_emit( [uKey, bPress, uTime = ++m_uSequence]
                        {
                            wlserver_key( uKey, bPress, uTime );
                        } );
                    }
                }
                break;

                case EIS_EVENT_TOUCH_DOWN:
                case EIS_EVENT_TOUCH_MOTION:
                case EIS_EVENT_TOUCH_UP:
                {
                    // Touch not implemented yet.
                    gamescope_ei.errorf( "No touch support yet! How did you get here?" );
                }
                break;

                case EIS_EVENT_FRAME:
                {
                    double flScrollX = m_flScrollAccum[0];
                    double flScrollY = m_flScrollAccum[1];
                    m_flScrollAccum[0] = 0.0;
                    m_flScrollAccum[1] = 0.0;

                    if ( flScrollX == 0.0 && flScrollY == 0.0 )
                        break;

                    wlserver_emit( [flScrollX, flScrollY, uTime = ++m_uSequence] { wlserver_mousewheel( flScrollX, flScrollY, uTime ); } );
                }
                break;

                default:
                {
                    gamescope_ei.errorf( "Unhandled libei event!" );
                }
                break;
            }

            eis_event_unref( pEisEvent );
        }
    }
}
#endif
