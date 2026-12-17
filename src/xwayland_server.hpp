#pragma once

#include <wayland-server-core.h>

#include <functional>
#include <memory>
#include <string>

struct XWaylandServerOptions
{
	bool no_touch_pointer_emulation = false;
	bool force_xrandr_emulation = false;
};

class CXWaylandServer
{
public:
	static std::unique_ptr<CXWaylandServer> Create(
		wl_display *display,
		const XWaylandServerOptions &options,
		std::function<void()> on_ready );

	~CXWaylandServer();

	CXWaylandServer( const CXWaylandServer & ) = delete;
	CXWaylandServer &operator=( const CXWaylandServer & ) = delete;

	wl_client *GetClient() const { return m_pClient; }
	const char *GetDisplayName() const { return m_szDisplayName; }
	int GetDisplay() const { return m_nDisplay; }
	bool IsReady() const { return m_bReady; }
	bool HasFailed() const { return m_bFailed; }
	bool UsesNoTouchPointerEmulation() const { return m_Options.no_touch_pointer_emulation; }

private:
	CXWaylandServer( wl_display *display, XWaylandServerOptions options, std::function<void()> on_ready );

	bool OpenDisplaySockets();
	void UnlinkDisplaySockets();
	bool Start();
	void FinishProcess();
	void FinishDisplay();
	void ReapIntermediateChild();
	[[noreturn]] void ExecXwayland( int notify_fd, const char *xwayland_path );

	int HandleReady( int fd, uint32_t mask );
	void HandleClientDestroy();
	void HandleDisplayDestroy();

	static int PipeSourceCallback( int fd, uint32_t mask, void *data );
	static void ClientDestroyCallback( wl_listener *listener, void *data );
	static void DisplayDestroyCallback( wl_listener *listener, void *data );

	wl_display *m_pDisplay = nullptr;
	XWaylandServerOptions m_Options = {};
	std::function<void()> m_OnReady;

	wl_client *m_pClient = nullptr;
	wl_event_source *m_pPipeSource = nullptr;
	wl_listener m_ClientDestroyListener = {};
	wl_listener m_DisplayDestroyListener = {};

	int m_WlFd[2] = { -1, -1 };
	int m_NotifyFd[2] = { -1, -1 };
	int m_XFd[2] = { -1, -1 };
	int m_nDisplay = -1;
	char m_szDisplayName[16] = {};
	pid_t m_nIntermediatePid = -1;
	bool m_bReady = false;
	bool m_bFailed = false;
};
