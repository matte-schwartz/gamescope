#include <catch2/catch_test_macros.hpp>

#include "../src/rc.h"

namespace
{
    struct Counted : public gamescope::RcObject
    {
        static inline int s_nDestroyed = 0;
        ~Counted() { s_nDestroyed++; }
    };

    struct Hooked : public gamescope::RcObjectOverridable
    {
        int nFirstRefs = 0;
        int nLastRefs = 0;

        uint32_t AddRef() override
        {
            uint32_t uRefCount = gamescope::RcObjectOverridable::AddRef();
            if ( !uRefCount )
                nFirstRefs++;
            return uRefCount;
        }

        uint32_t Release() override
        {
            uint32_t uRefCount = gamescope::RcObjectOverridable::Release();
            if ( !uRefCount )
                nLastRefs++;
            return uRefCount;
        }
    };
}

TEST_CASE( "The last public ref drops the private ref it took", "[rc]" )
{
    Counted::s_nDestroyed = 0;
    {
        gamescope::Rc<Counted> pObject = new Counted;
        REQUIRE( pObject->GetRefCount() == 1 );
        REQUIRE( pObject->GetRefCountPrivate() == 1 );
        gamescope::Rc<Counted> pCopy = pObject;
        REQUIRE( pObject->GetRefCount() == 2 );
        REQUIRE( !( pCopy != pObject.get() ) );
        REQUIRE( pCopy == pObject.get() );
    }
    REQUIRE( Counted::s_nDestroyed == 1 );
}

TEST_CASE( "A private ref keeps the object alive without public refs", "[rc]" )
{
    Counted::s_nDestroyed = 0;
    gamescope::PrivateRc<Counted> pPrivate = new Counted;
    {
        gamescope::Rc<Counted> pPublic = pPrivate;
        REQUIRE( pPublic->HasLivePublicReferences() );
    }
    REQUIRE( Counted::s_nDestroyed == 0 );
    REQUIRE( !pPrivate->HasLivePublicReferences() );
    REQUIRE( pPrivate->HasLivePrivateReferences() );
    pPrivate = nullptr;
    REQUIRE( Counted::s_nDestroyed == 1 );
}

TEST_CASE( "Overrides see the first and last public ref", "[rc]" )
{
    gamescope::PrivateRc<Hooked> pKeep = new Hooked;
    {
        gamescope::Rc<Hooked> pA = pKeep;
        gamescope::Rc<Hooked> pB = pKeep;
    }
    {
        gamescope::Rc<Hooked> pC = pKeep;
    }
    REQUIRE( pKeep->nFirstRefs == 2 );
    REQUIRE( pKeep->nLastRefs == 2 );
}
