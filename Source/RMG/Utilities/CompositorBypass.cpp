#include "CompositorBypass.hpp"

#include <QGuiApplication>
#include <QWidget>
#include <QWindow>

#include <cstdint>
#include <cstdlib>
#include <cstring>

#include <xcb/xcb.h>

void Utilities::SetCompositorBypass(QWidget* window, bool bypass)
{
    static constexpr char name[] = "_NET_WM_BYPASS_COMPOSITOR";

    auto* x11 = qGuiApp->nativeInterface<QNativeInterface::QX11Application>();
    const QWindow* handle = window->windowHandle();
    if (x11 == nullptr || handle == nullptr || handle->handle() == nullptr)
    {
        return;
    }

    xcb_connection_t* connection = x11->connection();
    static const xcb_atom_t atom = [connection]()
    {
        xcb_intern_atom_reply_t* reply = xcb_intern_atom_reply(connection,
            xcb_intern_atom(connection, 0, std::strlen(name), name), nullptr);
        const xcb_atom_t value = reply != nullptr ? reply->atom : static_cast<xcb_atom_t>(XCB_ATOM_NONE);
        std::free(reply);
        return value;
    }();
    if (atom == XCB_ATOM_NONE)
    {
        return;
    }

    const xcb_window_t id = static_cast<xcb_window_t>(handle->winId());
    if (bypass)
    {
        const uint32_t value = 1;
        xcb_change_property(connection, XCB_PROP_MODE_REPLACE, id, atom, XCB_ATOM_CARDINAL, 32, 1, &value);
    }
    else
    {
        xcb_delete_property(connection, id, atom);
    }
    xcb_flush(connection);
}
