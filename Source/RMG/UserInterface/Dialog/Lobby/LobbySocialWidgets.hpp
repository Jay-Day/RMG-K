#ifndef LOBBYSOCIALWIDGETS_HPP
#define LOBBYSOCIALWIDGETS_HPP

#ifdef NETPLAY

#include "LobbyWidgets.hpp"

#include <QFrame>
#include <QHash>
#include <QList>
#include <QMenu>
#include <QPoint>
#include <QString>
#include <QTabBar>
#include <QTextEdit>

#include <functional>

class QActionGroup;
class QLabel;
class QTimer;
class QToolButton;
class QVariantAnimation;

namespace UserInterface
{
namespace Dialog
{

// A presence state's colour, for its dot.
QColor presenceColor(const QString& state);

// A tooltip that says what the label already shows comes up only while the
// label is too narrow for it.
void tipOnlyWhenElided(ElidedLabel* label);

// The lobby's menus: a real QMenu, so keyboard use and screen readers work, drawn
// by hand because a stylesheet can't colour single items or show a note beside one.
class LobbyMenu : public QMenu
{
    Q_OBJECT

public:
    explicit LobbyMenu(QWidget* parent = nullptr);
    void execBelow(QAbstractButton* button, Qt::Alignment alignment = Qt::AlignLeft);

    QAction* addItem(const QString& iconName, const QString& text);
    // Red, for what can't be taken back.
    QAction* addDangerItem(const QString& iconName, const QString& text);
    // Greyed out, saying why.
    void setItemNote(QAction* action, const QString& note);
    QAction* addDisabledItem(const QString& iconName, const QString& text, const QString& why);
    LobbyMenu* addSubmenu(const QString& iconName, const QString& text);
    // Small heading over the items that follow.
    void addHeading(const QString& iconName, const QString& text, bool moderator);
    // A widget shown at the top, or anywhere; it takes no clicks.
    void addHeaderWidget(QWidget* widget);
    // A widget that keeps the menu open while it's used.
    void addLiveWidget(QWidget* widget);
    // A check box, or one of a group of choices when group is set. Ticking it
    // leaves the menu open, so several can be set in one go.
    QAction* addCheckItem(const QString& iconName, const QString& text, bool checked,
                          QActionGroup* group = nullptr);
    // The same, with the signal bars of a ping limit for its icon (0: none).
    QAction* addPingItem(int maxPingMs, const QString& text, bool checked, QActionGroup* group);
    // The same, with a swatch of a color for its icon.
    QAction* addSwatchItem(const QColor& color, const QString& text, bool checked, QActionGroup* group);

protected:
    void paintEvent(QPaintEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;

private:
    void fitActionsToWindow();
    void restoreOverflow();
    LobbyMenu* m_overflow = nullptr;
};

// The chat tabs. An icon-only tab is only as wide as its icon and badge; left to
// itself, QTabBar reserves room for text it doesn't have. A tab can have a face
// instead of text: a widget it's sized by and that covers it. The current tab
// keeps its label as the others shrink toward their icons or player tiles. A
// face specifies its selected minimum with chatTabFaceCurrentMinimum. Past that,
// the last tabs that still don't fit leave the row, never the current one, and a
// "⋯" button at its end lists them. The bar never scrolls. With two tabs or more
// in the row, dragging one moves it.
class ChatTabBar : public QTabBar
{
    Q_OBJECT

public:
    explicit ChatTabBar(PanelHeader* header);
    ~ChatTabBar() override;

    bool equalWidthTabs() const { return m_equalWidth; }
    void setEqualWidthTabs(bool equal);

    // A tab's index is its place in the bar, which dragging changes. Its id is
    // for good: 0 for the first tab added, 1 for the next. -1: no such tab.
    int tabId(int index) const;
    int tabIndex(int id) const;
    int currentTab() const { return tabId(currentIndex()); }
    void setCurrentTab(int id) { setCurrentIndex(tabIndex(id)); }
    // The tabs' ids as they're ordered. Ones setTabOrder isn't given go after
    // the ones it is, in the order they're in.
    QList<int> tabOrder() const;
    void setTabOrder(const QList<int>& ids);

    // Use this, not setTabVisible: that, given a tab's current visibility,
    // also drops a relayout an earlier call still owes, so a hidden tab could
    // leave a gap where it was.
    void showTab(int index, bool visible);

    // The tab takes the face's size; give it no text. The bar owns the face
    // from here, and deletes it with its tab.
    void setTabFace(int index, QWidget* face);
    QWidget* tabFace(int index) const;
    // A face's tab has something unread. The "⋯" button says so while it's out of the row.
    void setTabAttention(int index, bool attention);
    // Lays the tabs out again after a tab's face changed size.
    void refreshTab(int index);

    // Never wider than a tab or two: the column's width decides how many fit.
    QSize minimumSizeHint() const override;

signals:
    // A right click on a tab. A middle click on one with a face asks to close
    // it (tabCloseRequested).
    void tabMenuRequested(int index, const QPoint& globalPos);
    // A drag left the tabs in another order.
    void tabsReordered();
    void panelDragStarted(int id, const QPoint& globalPos);
    void equalWidthTabsChanged(bool equal);

protected:
    bool event(QEvent* event) override;
    QSize tabSizeHint(int index) const override;
    QSize minimumTabSizeHint(int index) const override;
    void initStyleOption(QStyleOptionTab* option, int index) const override;
    void tabLayoutChange() override;
    void paintEvent(QPaintEvent* event) override;
    void tabInserted(int index) override;
    void tabRemoved(int index) override;
    void hideEvent(QHideEvent* event) override;
    void childEvent(QChildEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void contextMenuEvent(QContextMenuEvent* event) override;

private:
    void updateDivider();
    void positionBadges();
    // Puts a tab's face and badge where they go, which QTabBar doesn't know.
    void placeTabButtons(int index);
    // A tab's width with room to spare, and the least it gives way to.
    int naturalWidth(int index) const;
    int leastWidth(int index) const;
    // Every tab's width as the bar lays them out now: 0 for one out of the row.
    QList<int> fittedWidths() const;
    QList<int> equalWidths() const;
    QRect channelTextRect(int index) const;
    void showOverflowMenu();
    // What the tabs out of the row have unread. A lobby mention alone is the
    // quieter of the two, as its badge is.
    enum class HiddenUnread { None, Mention, Message };
    HiddenUnread unreadOutOfRow() const;

    // Dragging a tab. It's drawn where the pointer holds it, on top of the
    // others (LiftedTab); the tabs change places as it passes them, and slide
    // there. The bar itself lays each out at its place all along: drawnShift is
    // how far from it a tab is drawn.
    class LiftedTab;
    void beginDrag();
    void dragTo(int x);
    void endDrag();
    // The tabs' order with the dragged tab at a place among the ones in the row.
    QList<int> dragOrder(int slot) const;
    QList<int> rowTabs() const; // by id
    int drawnShift(int index) const;
    void paintTab(QPainter& painter, int index, int shift);
    // Where each tab in the row is drawn; and sliding them home from there.
    QHash<int, int> drawnLefts() const;
    void slideFrom(const QHash<int, int>& lefts);
    void endSlide();
    void refreshHand();

    PanelHeader* m_header;
    QToolButton* m_overflow = nullptr;
    bool m_equalWidth = false;
    LiftedTab* m_lifted = nullptr;
    int m_liftedTab = -1;       // dragged, or sliding home after it
    int m_pressedTab = -1;      // a press on it can turn into a drag
    QPoint m_pressPos;
    int m_dragTab = -1;
    int m_dragGrab = 0;         // where on the tab the pointer holds it
    int m_dragLeft = 0;         // where it's drawn
    int m_dragSlot = 0;         // its place in the row, and the tabs' order,
    QList<int> m_dragOrder;     // as the drag began
    QVariantAnimation* m_slide = nullptr; // from 1 to 0
    QHash<int, int> m_slideFrom;          // tab id -> its shift at 1
    bool m_hand = false;
};

// A player's initial on a tile in the color scheme's color.
class PlayerTile : public QWidget
{
    Q_OBJECT

public:
    explicit PlayerTile(int side, QWidget* parent = nullptr);

    void setPlayer(const QString& name);
    void setDimmed(bool dimmed);

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    QString m_name;
    bool m_dimmed = false;
};

// One chat log. Player names and @mentions in it are links: left or right clicking
// one reports the player, and the dialog opens their menu. Only a name whose
// player can still be found (setUserResolver) shows the pointer and reacts.
class ChatView : public QTextEdit
{
    Q_OBJECT

public:
    explicit ChatView(QWidget* parent = nullptr);

    // Adds one finished line of chat.
    void addLine(const QString& html);
    // The href a player's name links to. The name lets a line still find a
    // player who came back under a new id.
    static QString userHref(quint64 userId, const QString& name = QString());
    // Who a name in the log is now, from the id and name it was written with:
    // their id, or 0 when no menu can open (they left, or they're on this PC).
    // Unset, every linked name is taken as it was written.
    void setUserResolver(std::function<quint64(quint64 userId, const QString& name)> resolver);

signals:
    void userActivated(quint64 userId, const QPoint& globalPos);

protected:
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void contextMenuEvent(QContextMenuEvent* event) override;

private:
    // The player whose name is under pos, as resolved now; 0 for none.
    quint64 userAt(const QPoint& pos) const;

    QPoint m_pressPos;
    std::function<quint64(quint64, const QString&)> m_resolver;
};

// A short confirmation over the stage's corner, for what can still be undone.
class UndoToast : public QFrame
{
    Q_OBJECT

public:
    explicit UndoToast(QWidget* parent = nullptr);

    // The Undo button shows only when canUndo is set.
    void showMessage(const QString& text, bool canUndo);

signals:
    void undoClicked();

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    void tick();

    QLabel* m_text;
    QWidget* m_meter;
    LobbyButton* m_undo;
    QTimer* m_timer;
    qint64 m_shownAtMs = 0;
};

// One name @ can complete to.
struct MentionCandidate
{
    QString name;
    QString state;      // presence state, for the dot
    QString country;
    QString note;       // right-hand word: "P3", "Online"
};

// The list above the message box while typing a name. It never takes keyboard
// focus; the box keeps typing and forwards the keys that drive this.
class MentionPopup : public QFrame
{
    Q_OBJECT

public:
    explicit MentionPopup(QWidget* parent = nullptr);

    // typed is how much of each name is highlighted. heading goes over the list.
    void setCandidates(const QList<MentionCandidate>& candidates, int typed, const QString& heading);
    void moveSelection(int delta);
    QString selectedName() const;
    int rowCount() const { return int(m_rows.size()); }

    QSize sizeHint() const override;

signals:
    void picked(const QString& name);

protected:
    void paintEvent(QPaintEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;

private:
    int rowAt(const QPoint& pos) const;
    int rowsTop() const;

    QList<MentionCandidate> m_rows;
    int m_typed = 0;
    int m_selected = 0;
    QString m_heading;
};

} // namespace Dialog
} // namespace UserInterface

#endif // NETPLAY
#endif // LOBBYSOCIALWIDGETS_HPP
