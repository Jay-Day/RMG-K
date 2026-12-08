#ifndef LOBBYROOMWINDOW_HPP
#define LOBBYROOMWINDOW_HPP

#ifdef NETPLAY

#include "LobbyWidgets.hpp"

#include <QFrame>
#include <QPointer>
#include <QRect>

class QHBoxLayout;
class QScrollArea;
class QScrollBar;
class QSpacerItem;
class QVBoxLayout;

namespace UserInterface
{
namespace Dialog
{

// The room page is shared by the main lobby and the optional native window.
class RoomWindow : public QWidget
{
    Q_OBJECT

public:
    explicit RoomWindow(QWidget* parent = nullptr);

    // The title bar: the room's badge and name on the left; its state and
    // settings on the right, before the window buttons.
    QHBoxLayout* titleLeft() const { return m_titleLeft; }
    QHBoxLayout* titleRight() const { return m_titleRight; }
    // seatRow holds the seats' cards, somewhere in the body, which scrolls.
    // actions stays under it.
    void setBody(QWidget* body, QWidget* seatRow, QWidget* actions);

    // List view: the seats a strip each, one under the other. Card view
    // otherwise. After setBody.
    bool isListMode() const { return m_list; }
    void setListMode(bool list);
    // Too narrow for the body's columns side by side. Goes by the width alone.
    bool isNarrow() const { return m_narrow; }
    // The least height at which the page doesn't scroll at this width, with the
    // view and seats it has. Right while it's hidden too, or was never shown.
    int fitHeight(int width);

    void setDocked(bool docked);
    bool isPoppedOut() const { return m_poppedOut; }
    void setPoppedOut(bool poppedOut);
    // How many seats the room has (1-4): the title stripe has a color for each.
    void setSeats(int seats);

signals:
    void backToLobbyRequested();
    void popOutRequested(bool out);
    void narrowChanged();

protected:
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void updatePageMargins();
    void fitSeats();
    // The seats' mode for the width and height they'd have with no scrolling.
    PortCard::Mode seatMode(int viewWidth, int height, int shown) const;
    void setNarrow(bool narrow);
    void placeScrollBar();
    QWidget* m_header = nullptr;
    LobbyCard* m_titleCard = nullptr; // around the header, when it isn't docked
    QSpacerItem* m_titleGap = nullptr;
    QSpacerItem* m_actionsGap = nullptr;
    QScrollArea* m_scroll = nullptr;
    // Drawn over the page, so nothing on it moves when it shows.
    QScrollBar* m_scrollBar = nullptr;
    QWidget* m_seatRow = nullptr;
    QHBoxLayout* m_titleLeft = nullptr;
    QHBoxLayout* m_titleRight = nullptr;
    IconButton* m_popOut = nullptr;
    IconButton* m_minimize = nullptr;
    QVBoxLayout* m_root = nullptr;
    bool m_docked = false;
    bool m_poppedOut = false;
    bool m_fitQueued = false;
    bool m_list = false;
    bool m_narrow = false;
    int m_cardGap = 0;
    int m_seats = 4;
};

// The room in a window of its own, from the room window's pop out button, so
// the lobby shows in full beside it. Closing it puts the room back.
class RoomPopout : public QWidget
{
    Q_OBJECT

public:
    explicit RoomPopout(QWidget* parent = nullptr);

    // Takes the room in, filling the window.
    void setRoom(RoomWindow* room);

signals:
    // Its close button: the room goes back into the lobby.
    void dockRequested();

protected:
    void closeEvent(QCloseEvent* event) override;

private:
    QVBoxLayout* m_layout = nullptr;
};

// A panel that drops down from a button, inside the button's window. It closes
// on a click anywhere else (not counting the popups its own controls open), on
// Escape, or when the button is pressed again.
class DropPanel : public QFrame
{
    Q_OBJECT

public:
    explicit DropPanel(QWidget* parent = nullptr);
    // Opens right-aligned under anchor, or closes if it's open.
    void toggleBelow(QWidget* anchor);

signals:
    void opened();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private:
    QPointer<QWidget> m_anchor;
};

} // namespace Dialog
} // namespace UserInterface

#endif // NETPLAY
#endif // LOBBYROOMWINDOW_HPP
