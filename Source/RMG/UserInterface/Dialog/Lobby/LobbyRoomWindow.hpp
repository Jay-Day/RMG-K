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
class QVBoxLayout;

namespace UserInterface
{
namespace Dialog
{

class PanelSplitter;

// The same checkbox keeps the room's state and permissions in each layout.
class RoomToggle : public ToggleSwitch
{
public:
    enum class Display { Switch, Icon, Label };
    RoomToggle(const QString& title, const QString& icon, const QString& shortTitle, QWidget* parent);
    void setDisplay(Display display);
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override { return sizeHint(); }

protected:
    void paintEvent(QPaintEvent* event) override;
    bool event(QEvent* event) override;

private:
    QString m_icon;
    QString m_shortTitle;
    Display m_display = Display::Switch;
};

// The room page is shared by the main lobby and the optional native window.
class RoomWindow : public QWidget
{
    Q_OBJECT

public:
    explicit RoomWindow(QWidget* parent = nullptr);

    // The title bar: the room's badge and name on the left; its state and
    // settings on the right, before the window buttons.
    QWidget* header() const { return m_header; }
    QHBoxLayout* titleLeft() const { return m_titleLeft; }
    QHBoxLayout* titleRight() const { return m_titleRight; }
    IconButton* closeButton() const { return m_close; }
    // Where the room goes in the lobby: over the room lists or a panel of its
    // own (RollbackLobbyDialog's menu, from this button).
    IconButton* placeButton() const { return m_place; }
    // seatRow holds the seats' cards, somewhere in the body, which scrolls.
    // The controls (delay, session switches, game settings) and then the
    // action bar stay outside the scroller, under the body and the chat.
    void setBody(QWidget* body, QWidget* seatRow, QWidget* controls, QWidget* actions);

    // The room's chat, on a side of the body (the seats and the settings
    // under them), with a divider between them that the player can drag.
    // The title and the action bar run across both. nullptr: none.
    void setChat(QWidget* chat, Qt::Edge side);
    QWidget* chat() const { return m_chat; }
    // Where the body and the chat share the room: a dragged room chat drops
    // on a side of it.
    QWidget* chatArea() const;
    // The chat's width beside the body, and its height above or below it.
    // An empty part: that part's default.
    QSize chatExtent() const;
    void setChatExtent(const QSize& extent);

    // List view: the seats a strip each, one under the other. Card view
    // otherwise. After setBody.
    bool isListMode() const { return m_list; }
    void setListMode(bool list);
    // Too narrow for the controls' columns side by side. Goes by the room's
    // whole width alone, as the controls run across it under the chat too.
    bool isNarrow() const { return m_narrow; }
    bool isWide() const { return m_wide; }
    // The least height at which the page doesn't scroll at this width, with the
    // view and seats it has. Right while it's hidden too, or was never shown.
    int fitHeight(int width);

    void setDocked(bool docked);
    bool isPoppedOut() const { return m_poppedOut; }
    void setPoppedOut(bool poppedOut);
    // In a panel of its own beside the room lists: no Back to lobby button,
    // as there's nothing it covers.
    void setApart(bool apart);

signals:
    void backToLobbyRequested();
    void popOutRequested(bool out);
    void widthClassChanged();
    // The player dragged the divider between the chat and the body.
    void chatExtentChanged();

protected:
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void updatePageMargins();
    void fitSeats();
    // The seats' mode for the width and height they'd have with no scrolling.
    PortCard::Mode seatMode(int viewWidth, int height, int shown) const;
    void setLayoutWidth(int width);
    void placeScrollBar();
    // What the chat takes of the room's width beside the body, or of its
    // height above or below it, divider included; 0 where it isn't.
    int chatBeside() const;
    int chatAbove() const;
    bool chatAcross() const { return m_chatSide == Qt::LeftEdge || m_chatSide == Qt::RightEdge; }
    // The chat at its width or height, the body taking the rest.
    void applyChatExtent();
    QWidget* m_header = nullptr;
    LobbyCard* m_card = nullptr;
    PanelSplitter* m_bodySplit = nullptr;
    QPointer<QWidget> m_chat;
    Qt::Edge m_chatSide = Qt::BottomEdge;
    int m_chatWidth = 0;  // 0: the default
    int m_chatHeight = 0;
    QScrollArea* m_scroll = nullptr;
    // Drawn over the page, so nothing on it moves when it shows.
    QScrollBar* m_scrollBar = nullptr;
    QScrollArea* m_listScroll = nullptr;
    QWidget* m_seatRow = nullptr;
    QHBoxLayout* m_titleLeft = nullptr;
    QHBoxLayout* m_titleRight = nullptr;
    IconButton* m_popOut = nullptr;
    IconButton* m_close = nullptr;
    IconButton* m_minimize = nullptr;
    IconButton* m_place = nullptr;
    QVBoxLayout* m_root = nullptr;
    QWidget* m_controls = nullptr;
    QWidget* m_actions = nullptr;
    bool m_docked = false;
    bool m_poppedOut = false;
    bool m_apart = false;
    bool m_fitQueued = false;
    bool m_list = false;
    bool m_narrow = false;
    bool m_wide = false;
    int m_cardGap = 0;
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
