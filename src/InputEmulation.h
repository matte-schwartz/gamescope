#pragma once

#include "waitable.h"

#include <cstdint>
#include <unordered_map>
#include <vector>

struct eis;
struct eis_client;

namespace gamescope
{
    class GamescopeInputServer final : public IWaitable
    {
    public:
        GamescopeInputServer();
        ~GamescopeInputServer();

        bool Init( const char *pszSocketPath );

        virtual int GetFD() override;
        virtual void OnPollIn() override;
    private:
        void ReleaseClientKeys( eis_client *pClient );

        eis *m_pEis = nullptr;
        int m_nFd = -1;
        uint32_t m_uSequence = 0;

        double m_flScrollAccum[2]{};
        std::unordered_map<eis_client *, std::vector<uint32_t>> m_ClientPressedKeys;
        std::unordered_map<uint32_t, uint32_t> m_KeyRefCounts;
    };
}
