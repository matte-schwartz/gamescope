#pragma once

namespace gamescope::WaylandServer
{
    class WaylandResource;

    template <typename... Types>
	class WaylandProtocol;

    class LinuxDrmSyncobjManager;
    class LinuxDrmSyncobjSurface;
    class LinuxDrmSyncobjTimeline;
    using LinuxDrmSyncobj = WaylandProtocol<LinuxDrmSyncobjManager>;

    class ReshadeManager;
    using Reshade = WaylandProtocol<ReshadeManager>;

    class GamescopeActionBindingManager;
    using GamescopeActionBindingProtocol = WaylandProtocol<GamescopeActionBindingManager>;

    class GamescopeLimiter;
    using GamescopeLimiterProtocol = WaylandProtocol<GamescopeLimiter>;

}
