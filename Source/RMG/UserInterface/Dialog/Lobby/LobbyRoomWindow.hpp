#ifndef LOBBYROOMWINDOW_HPP
#define LOBBYROOMWINDOW_HPP

#ifdef NETPLAY

#include <QFrame>
#include <QPointer>
#include <QRect>

class QHBoxLayout;
class QScrollArea;
class QVBoxLayout;

namespace UserInterface
{
namespace Dialog
{

class IconButton;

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
    // seatRow holds the seats' cards, somewhere in the body.
    void setBody(QWidget* body, QVBoxLayout* roster, QWidget* seatRow);

    void setDocked(bool docked);
    bool isPoppedOut() const { return m_poppedOut; }
    void setPoppedOut(bool poppedOut);
    // How many seats the room has (1-4): the title stripe has a color for each.
    void setSeats(int seats);

signals:
    void backToLobbyRequested();
    void popOutRequested(bool out);

protected:
    void paintEvent(QPaintEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void updatePageMargins();
    void fitSeats();
    QWidget* m_header = nullptr;
    QVBoxLayout* m_roster = nullptr;
    QScrollArea* m_scroll = nullptr;
    QWidget* m_seatRow = nullptr;
    QHBoxLayout* m_titleLeft = nullptr;
    QHBoxLayout* m_titleRight = nullptr;
    IconButton* m_popOut = nullptr;
    IconButton* m_minimize = nullptr;
    QVBoxLayout* m_root = nullptr;
    bool m_docked = false;
    bool m_poppedOut = false;
    bool m_fitQueued = false;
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
