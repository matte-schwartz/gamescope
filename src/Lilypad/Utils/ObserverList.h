#pragma once

#include <algorithm>
#include <vector>

namespace lilypad
{

    // Single-threaded replacement for upstream Event.h, whose shared_mutex deadlocks on self-removal during dispatch.
    template <typename TObserver>
    class ObserverList
    {
    public:
        void Add( TObserver *observer )
        {
            if ( observer && !std::ranges::contains( m_observers, observer ) )
                m_observers.push_back( observer );
        }

        void Remove( TObserver *observer )
        {
            std::erase( m_observers, observer );
        }

        void Clear()
        {
            m_observers.clear();
        }

        template <typename Fn>
        void Notify( Fn &&fn ) const
        {
            NotifyWhile( [] { return true; }, std::forward<Fn>( fn ) );
        }

        template <typename Pred, typename Fn>
        void NotifyWhile( Pred &&pred, Fn &&fn ) const
        {
            if ( m_observers.empty() )
                return;

            if ( m_observers.size() == 1 )
            {
                if ( !pred() )
                    return;
                TObserver *observer = m_observers[0];
                fn( *observer );
                return;
            }

            auto snapshot = m_observers;
            for ( TObserver *observer : snapshot )
            {
                if ( !pred() )
                    return;
                if ( std::ranges::contains( m_observers, observer ) )
                    fn( *observer );
            }
        }

    private:
        std::vector<TObserver *> m_observers;
    };

}
