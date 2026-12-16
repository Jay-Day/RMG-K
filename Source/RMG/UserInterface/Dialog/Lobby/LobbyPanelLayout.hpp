#ifndef LOBBYPANELLAYOUT_HPP
#define LOBBYPANELLAYOUT_HPP

#ifdef NETPLAY

#include <QMargins>
#include <QMap>
#include <QPointer>
#include <QRect>
#include <QSplitter>
#include <QWidget>

#include <functional>
#include <memory>

class QLayout;
class QSettings;
class QVBoxLayout;

namespace UserInterface
{
namespace Dialog
{

class LobbyMenu;
class PanelDropOverlay;

// A divider between the lobby's panels. As cards, its handle is the gap
// between them, drawn by the style sheet. Docked, the handle is a rule that
// still grabs a few pixels either side of it, over the panels' edges: 1 px
// between panels of one group, a heavier 2 px where the stage meets the rest.
class PanelSplitter : public QSplitter
{
    Q_OBJECT

public:
    explicit PanelSplitter(Qt::Orientation orientation, QWidget* parent = nullptr);

    // cardsGap: the handle's width as cards. structural: a divider beside the
    // stage, drawn heavier when docked.
    void setDocked(bool docked, int cardsGap, bool structural = false);
    bool isDocked() const { return m_docked; }
    bool isStructural() const { return m_structural; }
    // Dragged, a divider above or below stage holds where stage gets this
    // height; 0: nowhere. Asked as a drag starts.
    void setStageSnap(QWidget* stage, std::function<int()> height);
    // Where that puts the divider index, or -1.
    int snapPosition(int index) const;

protected:
    QSplitterHandle* createHandle() override;

private:
    bool m_docked = false;
    bool m_structural = false;
    QPointer<QWidget> m_stage;
    std::function<int()> m_stageSnap;
};

// Docked, the width of a divider beside the stage and of the rule under the
// top bar, and their color (LobbyTheme's line2, a step stronger than the 1 px
// rules' line).
inline constexpr int kDockedStructuralRule = 2;

// The lobby's panels, which the player arranges by dragging them by their
// headers. Two groups of them:
//
//   - The stage: Live and Open rooms (the launcher is in the top bar, and
//     doesn't move). A room opens as a
//     window over it, so the stage moves as one piece and its two lists only
//     move within it: beside each other or one above the other, in either order.
//   - Players and Chat go anywhere around the stage, beside each other, or
//     along a whole edge of the window.
//
// The arrangement is a small tree of splitters, rebuilt whenever a panel is
// dropped somewhere new, so every divider stays draggable. Today's arrangement
// (players over chat to the right of the stage) builds the same widgets the
// lobby always had and keeps using its splitter settings; only another
// arrangement is saved in a setting of its own, and one this build can't use
// falls back to today's.
class PanelLayout : public QWidget
{
    Q_OBJECT

public:
    enum Panel
    {
        Stage,
        Players,
        Chat,
        Live,
        Rooms,
        // The first tab identifies a grouped chat panel. Private
        // conversations have session-only ids starting at PrivateChat.
        ServerChat,
        RoomChat,
        SpectatorChat,
        PrivateChat
    };

    explicit PanelLayout(QWidget* parent = nullptr);
    ~PanelLayout() override;

    // The stage, and the layout that pads it: the padding is set to fit where
    // the stage sits, so the gaps between panels stay even.
    void setStage(QWidget* stage, QLayout* padding);
    // The stage height a dragged divider holds at (PanelSplitter::setStageSnap).
    void setStageSnap(std::function<int()> height) { m_stageSnap = std::move(height); }
    // Live and Open rooms, the two children of browse.
    void setBrowse(QSplitter* browse, QWidget* live, QWidget* rooms);
    void setSidePanel(Panel panel, QWidget* card);
    void setChatPanel(int tab, QWidget* card);
    void setChatOrder(QWidget* card, const QList<int>& tabs);
    void dragChatTab(int tab, QWidget* page, const QString& label, const QPoint& globalPos, bool lastInBar);
    void splitChat(int tab, bool beside);
    void mergeChat(int tab);
    // Builds the saved arrangement, or today's when there's none or it can't be used.
    void restore();
    void save();
    // Today's arrangement, sizes and order of Live and Open rooms, side by side.
    void reset();

    // Live and Open rooms beside each other or one above the other, as they
    // were last dropped (by their headers). Each way keeps its divider and
    // the order the lists were dropped in.
    bool browseStacked() const;
    void setBrowseStacked(bool stacked);

    // The account menu's "Cards" / "Docked": the panels float as cards with
    // gaps around them, or meet each other and the window's edges with a 1 px
    // divider between them. Either way keeps the arrangement and its sizes.
    bool docked() const { return m_docked; }
    void setDocked(bool docked);

    // Adds the layout items (Reset layout) to a menu.
    void addMenuItems(LobbyMenu& menu);

    // For tests and the overlay.
    bool dragging() const { return m_dragActive; }
    QString arrangementText() const;

signals:
    // A panel moved or the layout was reset; it has its new place by now.
    void arrangementChanged();
    // Reset layout: what the panels keep of their own layout goes back too.
    void layoutReset();
    // Before rebuilding the splitters, give the dialog a chance to move
    // the actual chat pages into or out of the requested cards.
    void chatPanelsChanged(const QMap<int, QList<int>>& groups, int returnedTab);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

public:
    struct Node;
    enum class Zone { Left, Top, Right, Bottom, Center };
    struct Target
    {
        enum class Kind { None, Panel, Edge, Browse, Merge } kind = Kind::None;
        int panel = -1; // the panel dropped on (Panel, Browse)
        Zone zone = Zone::Center;
        QRect indicator;
        QRect outline;
        bool operator==(const Target& other) const
        {
            return kind == other.kind && panel == other.panel && zone == other.zone;
        }
    };

private:
    void rebuild(int returnedTab = -1);
    QWidget* build(Node* node, const QMargins& edges);
    void refreshVisibility();
    void captureSizes(Node* node) const;
    void applyLegacySizes();
    void finishChange();

    void restoreBrowseSplit();
    void saveBrowseSplit(QSettings& settings) const;
    void applyBrowseOrder();

    // Which movable panel's header is at pos in widget, or -1. A press on a
    // control there (a button, a tab, a search box) is the control's own.
    int headerPanelAt(QWidget* widget, const QPoint& pos) const;
    QRect headerRect(QWidget* card) const;
    QWidget* panelWidget(int panel) const;
    QRect panelRect(int panel) const;  // the panel's card, in this widget's coordinates
    QRect panelBox(int panel) const;   // the card with the room around it that's its own
    QString panelTitle(int panel) const;

    void beginDrag(const QPoint& globalPos);
    void moveDrag(const QPoint& globalPos);
    void endDrag(const QPoint& globalPos, bool drop);
    Target targetAt(const QPoint& pos) const;
    Target browseTargetAt(const QPoint& pos) const;
    // The arrangement a drop on target would give, or nullptr when it's the one shown.
    std::unique_ptr<Node> arrangementFor(const Target& target) const;
    bool browseChangeFor(const Target& target, bool* stacked, bool* roomsFirst) const;
    QSize stageNeed() const;
    void setHover(QWidget* widget);
    void showHeaderMenu(const QPoint& globalPos);

    QVBoxLayout* m_layout = nullptr;
    QWidget* m_rootBox = nullptr;
    std::unique_ptr<Node> m_root;
    PanelDropOverlay* m_overlay = nullptr;

    QPointer<QWidget> m_stage;
    QLayout* m_stagePadding = nullptr;
    std::function<int()> m_stageSnap;
    QMargins m_stageMargins;
    bool m_docked = false;
    QPointer<QSplitter> m_browse;
    int m_browseGap = 0; // the browse divider's width as cards
    QPointer<QWidget> m_live;
    QPointer<QWidget> m_rooms;
    QPointer<QWidget> m_players;
    QPointer<QWidget> m_chat;
    QMap<int, QPointer<QWidget>> m_chatPanels;
    QMap<int, QList<int>> m_chatGroups;
    // Open rooms first (left of or above Live), for side by side and stacked.
    // Until the player moves them: Live on the left, Open rooms on top.
    bool m_roomsFirst[2] = { false, true };

    bool m_rebuilding = false;
    bool m_filtering = false;
    int m_pressPanel = -1;
    QPoint m_pressGlobal;
    bool m_dragActive = false;
    int m_dragPanel = -1;
    QString m_dragTabLabel;
    QPointer<QWidget> m_dragChatPage;
    int m_dragSource = -1;
    Target m_target;
    QPointer<QWidget> m_hover; // a header widget showing the open hand
    bool m_hoverSetCursor = false;
    bool m_saveQueued = false;
};

} // namespace Dialog
} // namespace UserInterface

#endif // NETPLAY
#endif // LOBBYPANELLAYOUT_HPP
