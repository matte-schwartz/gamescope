#pragma once

#include <Lilypad/Core/Assert.h>

#include <optional>
#include <string_view>

namespace lilypad
{

    class IWaylandSurfaceRole;
    class WlBuffer;

    class WaylandRoleHaver
    {
    public:
        ~WaylandRoleHaver();

        // Roles are permanent for the surface's lifetime once assigned.
        bool CanSetRole(const char *roleName) const
        {
            if (m_role || !roleName)
                return false;

            return !m_roleName || std::string_view{ m_roleName } == roleName;
        }

        // Stateless roles have no IWaylandSurfaceRole object and can be re-applied.
        bool SetStatelessRole(const char *roleName)
        {
            if (!CanSetRole(roleName))
                return false;

            m_roleName = roleName;
            return true;
        }

        bool SetSubRole(const char *subRoleName)
        {
            if (!subRoleName || (m_subRoleName && std::string_view{ m_subRoleName } != subRoleName))
                return false;

            m_subRoleName = subRoleName;
            return true;
        }

        bool HasRole() const { return m_roleName != nullptr; }
        bool HasRole(std::string_view roleName) const { return m_roleName && std::string_view{ m_roleName } == roleName; }
        bool HasSubRole(std::string_view subRoleName) const { return m_subRoleName && std::string_view{ m_subRoleName } == subRoleName; }

        template <typename T>
        T *TryGetRole()
        {
            if (!m_role || std::string_view{ m_roleName } != T::k_RoleName)
                return nullptr;
            return static_cast<T *>(m_role);
        }

        template <typename T>
        const T *TryGetRole() const
        {
            if (!m_role || std::string_view{ m_roleName } != T::k_RoleName)
                return nullptr;
            return static_cast<const T *>(m_role);
        }

    protected:
        friend class IWaylandSurfaceRole;
        IWaylandSurfaceRole *m_role = nullptr;
        const char *m_roleName = nullptr;
        const char *m_subRoleName = nullptr;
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

        virtual std::optional<WlBuffer *> GetCachedBuffer() const { return std::nullopt; }
        virtual bool OnClientCommit() { return false; }
        virtual void OnCommit() = 0;
        virtual void OnSurfaceDestroyed() {}

    protected:
        friend class WaylandRoleHaver;
        WaylandRoleHaver *m_haver = nullptr;
    };

    inline WaylandRoleHaver::~WaylandRoleHaver()
    {
        if (m_role && m_role->m_haver == this)
            m_role->m_haver = nullptr;
    }

}
