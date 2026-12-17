#pragma once

#include <Lilypad/Core/Assert.h>

#include <string_view>

namespace lilypad
{

    class WaylandRoleHaver;
    class IWaylandSurfaceRole;

    class WaylandRoleHaver
    {
    public:
        WaylandRoleHaver()
        {
        }
        ~WaylandRoleHaver()
        {
        }

        // Roles are permanent for the surface's lifetime once assigned.
        bool CanSetRole(const char *roleName) const
        {
            if (m_role || !roleName)
                return false;

            return !m_roleName || std::string_view{ m_roleName } == roleName;
        }

        // Stateless roles attach no IWaylandSurfaceRole object and may be re-applied cleanly.
        bool SetStatelessRole(const char *roleName)
        {
            if (!CanSetRole(roleName))
                return false;

            m_roleName = roleName;
            return true;
        }

        IWaylandSurfaceRole *GetRole() const { return m_role; }
        const char *GetRoleName() const { return m_roleName; }

    protected:
        friend class IWaylandSurfaceRole;
        IWaylandSurfaceRole *m_role = nullptr;
        const char *m_roleName = nullptr;
    };

    class IWaylandSurfaceRole
    {
    public:
        IWaylandSurfaceRole(WaylandRoleHaver *haver, const char *roleName)
            : m_haver{ haver }
        {
            assert(m_haver && m_haver->CanSetRole(roleName));
            m_haver->m_roleName = roleName;
            m_haver->m_role = this;
        }

        virtual ~IWaylandSurfaceRole()
        {
            DetachRole();
        }

        void DetachRole()
        {
            if (m_haver && m_haver->m_role == this)
                m_haver->m_role = nullptr;
            m_haver = nullptr;
        }

        virtual bool OnClientCommit() { return false; }
        virtual void OnCommit() = 0;
        virtual void OnSurfaceDestroyed() {}

    protected:
        WaylandRoleHaver *m_haver = nullptr;
    };

}
