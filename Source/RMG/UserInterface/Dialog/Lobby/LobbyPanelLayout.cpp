#ifdef NETPLAY

#include "LobbyPanelLayout.hpp"
#include "LobbyRoomWindow.hpp"
#include "LobbySocialWidgets.hpp"
#include "LobbyTheme.hpp"

#include <QAbstractButton>
#include <QAbstractScrollArea>
#include <QAbstractSlider>
#include <QAbstractSpinBox>
#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLayout>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QSet>
#include <QSettings>
#include <QSplitter>
#include <QTabBar>
#include <QTimer>
#include <QVBoxLayout>

#include <QFontMetrics>

#include <algorithm>
#include <cmath>
#include <functional>
#include <numeric>
#include <utility>
#include <vector>

using namespace UserInterface::Dialog;
using LobbyTheme::Tokens;

// ── The tree ─────────────────────────────────────────────────────────

struct PanelLayout::Node
{
    int panel = -1; // PanelLayout::Panel or a private chat; -1 for a divided area
    QList<int> tabs; // separated chats sharing this leaf, keyed by the first
    Qt::Orientation orientation = Qt::Horizontal;
    std::vector<std::unique_ptr<Node>> children;
    QList<int> sizes; // the splitter's, when known
    Node* parent = nullptr;
    // Built: what sits in the parent (the panel, its cell, the splitter or
    // the splitter's frame), and the splitter of a divided area.
    QWidget* box = nullptr;
    QSplitter* splitter = nullptr;
    // Whether any of its panels is showing (refreshVisibility).
    bool shown = true;
};

namespace
{
    using Node = PanelLayout::Node;
    using NodePtr = std::unique_ptr<Node>;
    using Zone = PanelLayout::Zone;

    // The lobby's spacing, as RollbackLobbyDialog lays it out.
    struct Spacing
    {
        int outer;       // inside the window's edge
        int stageHandle; // a divider beside the stage
        int sideGap;     // a divider between two other panels
    };
    // The handle occupies the whole gap so its hover and drag target align.
    constexpr Spacing kCards = { 14, 14, 12 };
    constexpr Spacing kDocked = { 0, 2, 1 };
    // How far a docked divider grabs either side of its rule: 7 px in all.
    // Beside a rule that runs down, the panel on the left has its scroll bar
    // along it, so all but a pixel of that goes to the right.
    constexpr QMargins kDockedGrabAcross(1, 0, 5, 0);
    constexpr QMargins kDockedGrabAlong(0, 3, 0, 3);
    constexpr int kSnapReach    = 10; // a dragged divider holds this near where the room just fits
    constexpr int kDockedSlack  = 3;  // Live and Open rooms' drop targets reach this far past them
    constexpr int kSidebarWidth = 300;
    constexpr int kPlayersHeight = 256;
    constexpr int kChatHeight   = 400;
    constexpr int kSideMinWidth = 206; // the sidebar's 220 less the window's margin
    // A panel beside the stage or along the window: this wide, or this tall,
    // when the stage keeps room for the room window; never less than kLeast.
    constexpr int kPreferred[2] = { kSidebarWidth, kPlayersHeight };
    constexpr int kLeast[2] = { 220, 160 };
    // A panel split off another beside the stage: at least this wide, or tall.
    constexpr int kSplitOff[2] = { 260, 200 };
    constexpr int kEdgeBand = 22; // this close to the window's edge, a drop runs along all of it
    // Dragged over the room's seats, the room chat goes into the room; this
    // close to the room's sides it goes beside the room instead.
    constexpr int kRoomSideBand = 28;

    const char* const kLayoutSetting       = "RollbackLobby/PanelLayout";
    const char* const kMainSetting         = "RollbackLobby/MainSplitterState";
    const char* const kSidebarSetting      = "RollbackLobby/SidebarSplitterState";
    const char* const kBrowseLayoutSetting = "RollbackLobby/BrowseLayout";
    // Not "BrowseSplitterState": the classic lobby keeps its rooms / matches
    // splitter there, and both read the same settings.
    const char* const kSideBySideSetting   = "RollbackLobby/LiveRoomsSideBySide";
    const char* const kStackedSetting      = "RollbackLobby/LiveRoomsStacked";
    // Docked, the same divider's sizes ("340,500"). Not a splitter state: one
    // carries its 1 px handle, which a build without docking would take for
    // the gap between the cards.
    const char* const kSideBySideDockedSetting = "RollbackLobby/LiveRoomsSideBySideDocked";
    const char* const kStackedDockedSetting    = "RollbackLobby/LiveRoomsStackedDocked";
    const char* const kSideBySideJoinedSetting = "RollbackLobby/LiveRoomsSideBySideJoined";
    const char* const kStackedJoinedSetting    = "RollbackLobby/LiveRoomsStackedJoined";

    const char* browseSizesKey(bool stacked, bool docked)
    {
        if (docked)
            return stacked ? kStackedDockedSetting : kSideBySideDockedSetting;
        return stacked ? kStackedJoinedSetting : kSideBySideJoinedSetting;
    }

    constexpr int kLayoutVersion = 1;

    // Where the room chat is, in the saved arrangement: a side of the room's
    // seats, or "apart" (in the tree, or the main chat's tabs). None (a
    // build before it could be in the room): in the room, unless the tree
    // has it.
    const char* const kRoomChatKey = "roomChat";
    const char* const kRoomChatApart = "apart";
    const char* const kZoneNames[] = { "left", "top", "right", "bottom" };

    QString zoneName(Zone zone)
    {
        return zone == Zone::Center ? QString() : QString::fromLatin1(kZoneNames[int(zone)]);
    }

    bool zoneNamed(const QString& name, Zone* zone)
    {
        for (int i = 0; i < int(std::size(kZoneNames)); ++i)
        {
            if (name == QLatin1String(kZoneNames[i]))
            {
                *zone = Zone(i);
                return true;
            }
        }
        return false;
    }

    const char* const kPanelNames[] = { "stage", "room", "players", "chat", "live", "rooms",
                                       "serverChat", "roomChat", "spectatorChat" };
    // The arrangement with the room as a panel of its own. "tree" has it with
    // the room over the lists, for builds that can't have it apart.
    const char* const kRoomTreeKey = "roomTree";
    const char* const kRoomOverSetting = "RollbackLobby/RoomOverLists";
    static_assert(std::size(kPanelNames) == PanelLayout::PrivateChat);

    QString panelName(int panel)
    {
        return panel < PanelLayout::PrivateChat ? QString::fromLatin1(kPanelNames[panel])
            : QStringLiteral("pm%1").arg(panel - PanelLayout::PrivateChat);
    }

    void collectChats(const Node* node, QMap<int, QList<int>>& groups)
    {
        for (int id : node->tabs)
            groups[node->panel - PanelLayout::ServerChat].append(id - PanelLayout::ServerChat);
        for (const auto& child : node->children)
            collectChats(child.get(), groups);
    }

    Node* chatGroup(Node* node, int id)
    {
        if (node->tabs.contains(id))
            return node;
        for (const auto& child : node->children)
            if (Node* found = chatGroup(child.get(), id))
                return found;
        return nullptr;
    }
    const char* const kDefaultShape = "h(stage,v(players,chat))";
    // Whether Open rooms come first until the player moves them, side by side
    // and stacked: Live on the left, and Open rooms on top.
    constexpr bool kDefaultRoomsFirst[2] = { false, true };

    bool holds(const Node* node, int panel)
    {
        if (node->panel >= 0)
            return node->panel == panel;
        for (const auto& child : node->children)
        {
            if (holds(child.get(), panel))
                return true;
        }
        return false;
    }

    Node* findLeaf(Node* node, int panel)
    {
        if (node->panel >= 0)
            return node->panel == panel ? node : nullptr;
        for (const auto& child : node->children)
        {
            if (Node* found = findLeaf(child.get(), panel))
                return found;
        }
        return nullptr;
    }

    int indexIn(const Node* parent, const Node* child)
    {
        for (size_t i = 0; i < parent->children.size(); ++i)
        {
            if (parent->children[i].get() == child)
                return int(i);
        }
        return -1;
    }

    bool sized(const Node* node)
    {
        return node->sizes.size() == qsizetype(node->children.size());
    }

    const Spacing& spacingFor(bool docked)
    {
        return docked ? kDocked : kCards;
    }

    // Beside the stage, or the room's panel: the heavier divider.
    bool structural(const Node* split)
    {
        return holds(split, PanelLayout::Stage) || holds(split, PanelLayout::RoomPanel);
    }

    int handleOf(const Node* split, const Spacing& spacing)
    {
        return structural(split) ? spacing.stageHandle : spacing.sideGap;
    }

    // A panel's share of edges along a divided area beside the stage: none
    // on a side where another panel shows, as the divider there is the gap.
    QMargins innerEdges(QMargins edges, Qt::Orientation orientation, bool before, bool after)
    {
        const bool horizontal = orientation == Qt::Horizontal;
        if (before)
            horizontal ? edges.setLeft(0) : edges.setTop(0);
        if (after)
            horizontal ? edges.setRight(0) : edges.setBottom(0);
        return edges;
    }

    void adopt(Node* parent)
    {
        for (const auto& child : parent->children)
            child->parent = parent;
    }

    NodePtr makeLeaf(int panel)
    {
        auto node = std::make_unique<Node>();
        node->panel = panel;
        if (panel >= PanelLayout::ServerChat)
            node->tabs.append(panel);
        return node;
    }

    NodePtr makeSplit(Qt::Orientation orientation, NodePtr a, NodePtr b, const QList<int>& sizes)
    {
        auto node = std::make_unique<Node>();
        node->orientation = orientation;
        node->children.push_back(std::move(a));
        node->children.push_back(std::move(b));
        node->sizes = sizes;
        adopt(node.get());
        return node;
    }

    // A copy that still knows where the original's widgets are, for their sizes.
    NodePtr clone(const Node* node)
    {
        auto copy = std::make_unique<Node>();
        copy->panel = node->panel;
        copy->tabs = node->tabs;
        copy->orientation = node->orientation;
        copy->sizes = node->sizes;
        copy->box = node->box;
        for (const auto& child : node->children)
            copy->children.push_back(clone(child.get()));
        adopt(copy.get());
        return copy;
    }

    QString shape(const Node* node)
    {
        if (node->tabs.size() > 1)
        {
            QStringList tabs;
            for (int id : node->tabs)
                tabs.append(panelName(id));
            return QStringLiteral("tabs(%1)").arg(tabs.join(QLatin1Char(',')));
        }
        if (node->panel >= 0)
            return panelName(node->panel);
        QStringList parts;
        for (const auto& child : node->children)
            parts << shape(child.get());
        return QString(node->orientation == Qt::Horizontal ? QStringLiteral("h(%1)") : QStringLiteral("v(%1)"))
            .arg(parts.join(QLatin1Char(',')));
    }

    int axisOf(Qt::Orientation orientation)
    {
        return orientation == Qt::Horizontal ? 0 : 1;
    }

    int extent(const Node* node, Qt::Orientation orientation)
    {
        if (!node->box)
            return 0;
        return orientation == Qt::Horizontal ? node->box->width() : node->box->height();
    }

    bool across(Zone zone)
    {
        return zone == Zone::Left || zone == Zone::Right;
    }

    bool leading(Zone zone)
    {
        return zone == Zone::Left || zone == Zone::Top;
    }

    // What a panel gets of size pixels it shares with the stage: as much as a
    // sidebar, unless the stage would no longer hold the room window (stageNeed).
    int stageShare(int size, int axis, int handle, int stageNeed, int most)
    {
        return std::clamp(size - handle - stageNeed, kLeast[axis], std::max(kLeast[axis], most));
    }

    // What the room's panel gets of size pixels it shares with the room
    // lists: the height it fits in above or below them (roomNeed, when
    // known), half across. The lists keep their least either way.
    int roomShare(int size, int axis, int handle, const QSize& roomNeed)
    {
        const int want = axis == 1 && roomNeed.height() > 0 ? roomNeed.height() : (size - handle) / 2;
        return std::clamp(want, kLeast[axis], std::max(kLeast[axis], size - handle - kLeast[axis]));
    }

    // Puts with where old is, and hands old back.
    NodePtr replaceNode(NodePtr& root, Node* old, NodePtr with)
    {
        Node* parent = old->parent;
        with->parent = parent;
        if (!parent)
        {
            NodePtr previous = std::move(root);
            root = std::move(with);
            return previous;
        }
        for (auto& child : parent->children)
        {
            if (child.get() == old)
            {
                NodePtr previous = std::move(child);
                child = std::move(with);
                return previous;
            }
        }
        return nullptr;
    }

    // A divided area inside one divided the same way becomes part of it.
    void flattenAt(Node* parent, int index)
    {
        Node* child = parent->children[size_t(index)].get();
        if (child->panel >= 0 || child->orientation != parent->orientation)
            return;
        NodePtr owned = std::move(parent->children[size_t(index)]);
        parent->children.erase(parent->children.begin() + index);
        const bool keepSizes = parent->sizes.size() == qsizetype(parent->children.size()) + 1 && sized(owned.get());
        if (keepSizes)
            parent->sizes.removeAt(index);
        else
            parent->sizes.clear();
        for (size_t k = 0; k < owned->children.size(); ++k)
        {
            parent->children.insert(parent->children.begin() + index + int(k), std::move(owned->children[k]));
            if (keepSizes)
                parent->sizes.insert(index + int(k), owned->sizes.at(qsizetype(k)));
        }
        adopt(parent);
    }

    void normalize(Node* node)
    {
        if (node->panel >= 0)
            return;
        for (int i = 0; i < int(node->children.size()); ++i)
        {
            normalize(node->children[size_t(i)].get());
            if (node->children[size_t(i)]->panel < 0 && node->children[size_t(i)]->orientation == node->orientation)
            {
                flattenAt(node, i);
                i = -1; // start over: the children moved
            }
        }
    }

    // Takes a panel out; the space it had goes to the stage's side, or a neighbor.
    NodePtr takeLeaf(NodePtr& root, int panel, const Spacing& spacing)
    {
        Node* leaf = findLeaf(root.get(), panel);
        if (!leaf || !leaf->parent)
            return nullptr;
        Node* parent = leaf->parent;
        const int index = indexIn(parent, leaf);
        const bool hadSizes = sized(parent);
        NodePtr taken = std::move(parent->children[size_t(index)]);
        parent->children.erase(parent->children.begin() + index);
        taken->parent = nullptr;
        if (hadSizes)
        {
            const int freed = parent->sizes.takeAt(index) + handleOf(parent, spacing);
            int to = -1;
            for (int k = 0; k < int(parent->children.size()); ++k)
            {
                if (holds(parent->children[size_t(k)].get(), PanelLayout::Stage))
                    to = k;
            }
            if (to < 0)
                to = std::min(index, int(parent->children.size()) - 1);
            parent->sizes[to] += freed;
        }
        if (parent->children.size() == 1)
        {
            NodePtr only = std::move(parent->children.front());
            parent->children.clear();
            Node* grandparent = parent->parent;
            Node* onlyNode = only.get();
            replaceNode(root, parent, std::move(only));
            if (grandparent)
                flattenAt(grandparent, indexIn(grandparent, onlyNode));
        }
        return taken;
    }

    // Extract one tab without relocating its neighbors. The first remaining
    // tab becomes the leaf's key when its original one moves out.
    NodePtr takeChat(NodePtr& root, int id, const Spacing& spacing)
    {
        Node* group = chatGroup(root.get(), id);
        if (!group)
            return makeLeaf(id);
        if (group->tabs.size() == 1)
            return takeLeaf(root, id, spacing);
        group->tabs.removeOne(id);
        group->panel = group->tabs.first();
        return makeLeaf(id);
    }

    // Puts moving beside the target panel, on the zone's side of it. need is
    // the room the stage keeps where it can: the room window, and its padding.
    // roomNeed: what the room's panel would like (PanelLayout::roomNeed).
    void insertBeside(NodePtr& root, int targetPanel, NodePtr moving, Zone zone, const QSize& need, const QSize& roomNeed,
                      const Spacing& spacing)
    {
        Node* target = findLeaf(root.get(), targetPanel);
        if (!target)
            return;
        const Qt::Orientation orientation = across(zone) ? Qt::Horizontal : Qt::Vertical;
        const int axis = axisOf(orientation);
        const int stageNeed = axis == 0 ? need.width() : need.height();
        const bool before = leading(zone);
        Node* parent = target->parent;
        const bool movingStage = moving->panel == PanelLayout::Stage;
        const bool movingRoom = moving->panel == PanelLayout::RoomPanel;
        // The room's panel shares like the stage does: a side panel beside
        // it gets a sidebar's share, and it gets the rest beside one.
        const bool withStage = movingStage || movingRoom || targetPanel == PanelLayout::Stage ||
                               targetPanel == PanelLayout::RoomPanel;
        // The room and its neighbor should get the same shares whichever
        // one was dragged. The old splitter may have just freed the room's space.
        const int size = movingStage && parent && parent->orientation == orientation && sized(parent)
            ? parent->sizes.at(indexIn(parent, target)) : extent(target, orientation);
        const auto movingShare = [&](int handle) {
            if (movingRoom && targetPanel == PanelLayout::Stage)
                return roomShare(size, axis, handle, roomNeed);
            const int side = stageShare(size, axis, handle, stageNeed, std::min(kPreferred[axis], size / 2));
            return movingStage || movingRoom ? std::max(1, size - handle - side) : side;
        };

        if (parent && parent->orientation == orientation)
        {
            const int index = indexIn(parent, target);
            const int at = before ? index : index + 1;
            if (sized(parent) && size > 0)
            {
                const int handle = movingStage || movingRoom ? spacing.stageHandle : handleOf(parent, spacing);
                int share = 0;
                int rest = 0;
                if (withStage)
                {
                    share = movingShare(handle);
                    rest = size - share - handle;
                }
                else
                {
                    // Room for both, out of the stage's part when it takes
                    // more, as long as the stage keeps what the room window needs.
                    share = std::max((size - handle) / 2, kSplitOff[axis]);
                    rest = std::max(size - share - handle, kSplitOff[axis]);
                    const int deficit = share + rest + handle - size;
                    for (int k = 0; deficit > 0 && k < int(parent->children.size()); ++k)
                    {
                        if (holds(parent->children[size_t(k)].get(), PanelLayout::Stage))
                        {
                            const int stage = parent->sizes[k];
                            const int spare = std::max(0, stage - stageNeed);
                            parent->sizes[k] = stage - std::min(deficit, spare);
                        }
                    }
                }
                parent->sizes[index] = std::max(0, rest);
                parent->sizes.insert(at, share);
            }
            else
            {
                parent->sizes.clear();
            }
            moving->parent = parent;
            parent->children.insert(parent->children.begin() + at, std::move(moving));
            return;
        }

        // A new divider between the two, where the target was.
        auto split = std::make_unique<Node>();
        split->orientation = orientation;
        Node* splitNode = split.get();
        NodePtr targetNode = replaceNode(root, target, std::move(split));
        if (size > 0)
        {
            const int handle = withStage ? spacing.stageHandle : spacing.sideGap;
            const int share = withStage ? movingShare(handle) : (size - handle) / 2;
            const int rest = std::max(0, size - share - handle);
            splitNode->sizes = before ? QList<int>{ share, rest } : QList<int>{ rest, share };
        }
        if (before)
        {
            splitNode->children.push_back(std::move(moving));
            splitNode->children.push_back(std::move(targetNode));
        }
        else
        {
            splitNode->children.push_back(std::move(targetNode));
            splitNode->children.push_back(std::move(moving));
        }
        adopt(splitNode);
    }

    // Puts moving along a whole edge of the window.
    void insertAtEdge(NodePtr& root, NodePtr moving, Zone zone, const QSize& host, const QSize& need,
                      const QSize& roomNeed, const Spacing& spacing)
    {
        const Qt::Orientation orientation = across(zone) ? Qt::Horizontal : Qt::Vertical;
        const int axis = axisOf(orientation);
        const int stageNeed = axis == 0 ? need.width() : need.height();
        const bool before = leading(zone);
        const int total = axis == 0 ? host.width() : host.height();
        const int most = std::min(kPreferred[axis], total * 2 / 5);
        // The room's panel takes from the stage what it would beside it.
        const bool room = moving->panel == PanelLayout::RoomPanel;
        const auto share = [&](int size) {
            return room ? roomShare(size, axis, spacing.stageHandle, roomNeed)
                        : stageShare(size, axis, spacing.stageHandle, stageNeed, most);
        };

        if (moving->panel == PanelLayout::Stage)
        {
            // The remaining tree contains only side panels. Keep the room's
            // current span where it fits and scale the others proportionally.
            const bool sameAxis = root->panel < 0 && root->orientation == orientation;
            const int count = sameAxis ? int(root->children.size()) : 1;
            const int available = total - count * spacing.stageHandle;
            const int mostRoom = std::max(1, available - count * kLeast[axis]);
            const int share = std::min(mostRoom, std::max(stageNeed, extent(moving.get(), orientation)));
            const int rest = std::max(1, available - share);
            if (sameAxis && sized(root.get()))
            {
                const int sum = std::max(1, std::accumulate(root->sizes.begin(), root->sizes.end(), 0));
                for (int& size : root->sizes)
                    size = std::max(1, qRound(double(size) * rest / sum));
            }
            NodePtr old = std::move(root);
            root = before ? makeSplit(orientation, std::move(moving), std::move(old), { share, rest })
                          : makeSplit(orientation, std::move(old), std::move(moving), { rest, share });
            if (sameAxis)
                flattenAt(root.get(), before ? 1 : 0);
            return;
        }

        if (root->panel < 0 && root->orientation == orientation)
        {
            if (sized(root.get()))
            {
                int taken = kLeast[axis];
                for (int k = 0; k < int(root->children.size()); ++k)
                {
                    if (holds(root->children[size_t(k)].get(), PanelLayout::Stage))
                    {
                        taken = share(root->sizes[k]);
                        root->sizes[k] = std::max(0, root->sizes[k] - taken - spacing.stageHandle);
                    }
                }
                root->sizes.insert(before ? 0 : root->sizes.size(), taken);
            }
            moving->parent = root.get();
            root->children.insert(before ? root->children.begin() : root->children.end(), std::move(moving));
            return;
        }

        const int taken = share(total);
        const int rest = std::max(0, total - taken - spacing.stageHandle);
        NodePtr old = std::move(root);
        root = before ? makeSplit(orientation, std::move(moving), std::move(old), { taken, rest })
                      : makeSplit(orientation, std::move(old), std::move(moving), { rest, taken });
    }

    // How much of its divider a panel has in an arrangement, or 0 when unknown.
    int sizeAfter(Node* root, int panel)
    {
        const Node* leaf = findLeaf(root, panel);
        if (!leaf || !leaf->parent || !sized(leaf->parent))
            return 0;
        return leaf->parent->sizes.at(indexIn(leaf->parent, leaf));
    }

    void swapLeaves(Node* root, int a, int b)
    {
        Node* first = findLeaf(root, a);
        Node* second = findLeaf(root, b);
        if (first && second)
        {
            std::swap(first->panel, second->panel);
            first->tabs.swap(second->tabs);
        }
    }

    // ── Saving ──

    QJsonValue toJson(const Node* node)
    {
        if (node->tabs.size() > 1)
        {
            QJsonArray tabs;
            for (int id : node->tabs)
                tabs.append(panelName(id));
            return tabs;
        }
        if (node->panel >= 0)
            return panelName(node->panel);
        QJsonObject object;
        object[QStringLiteral("split")] = node->orientation == Qt::Horizontal ? QStringLiteral("h") : QStringLiteral("v");
        QJsonArray children;
        for (const auto& child : node->children)
            children.append(toJson(child.get()));
        object[QStringLiteral("children")] = children;
        if (sized(node))
        {
            QJsonArray sizes;
            for (int size : node->sizes)
                sizes.append(size);
            object[QStringLiteral("sizes")] = sizes;
        }
        return object;
    }

    // nullptr for anything this build didn't write: an unknown or repeated
    // panel, a split of one, a nonsense size.
    NodePtr fromJson(const QJsonValue& value, int depth, QSet<int>& seen)
    {
        constexpr int maxLeaves = 7; // stage, room, players, tabs and the three channels
        if (depth >= maxLeaves)
            return nullptr;
        if (value.isArray())
        {
            const auto tabs = value.toArray();
            if (tabs.size() < 2 || tabs.size() > 3)
                return nullptr;
            auto group = std::make_unique<Node>();
            for (const auto& name : tabs)
            {
                if (!name.isString())
                    return nullptr;
                auto tab = fromJson(name, depth, seen);
                if (!tab || tab->panel < PanelLayout::ServerChat)
                    return nullptr;
                group->tabs.append(tab->panel);
            }
            group->panel = group->tabs.first();
            return group;
        }
        if (value.isString())
        {
            for (int panel : { PanelLayout::Stage, PanelLayout::RoomPanel, PanelLayout::Players, PanelLayout::Chat,
                               PanelLayout::ServerChat, PanelLayout::RoomChat, PanelLayout::SpectatorChat })
            {
                if (value.toString() == QLatin1String(kPanelNames[panel]))
                {
                    if (seen.contains(panel))
                        return nullptr;
                    seen.insert(panel);
                    return makeLeaf(panel);
                }
            }
            return nullptr;
        }
        if (!value.isObject())
            return nullptr;
        const QJsonObject object = value.toObject();
        const QString split = object.value(QStringLiteral("split")).toString();
        if (split != QLatin1String("h") && split != QLatin1String("v"))
            return nullptr;
        const QJsonArray children = object.value(QStringLiteral("children")).toArray();
        if (children.size() < 2 || children.size() > maxLeaves)
            return nullptr;
        auto node = std::make_unique<Node>();
        node->orientation = split == QLatin1String("h") ? Qt::Horizontal : Qt::Vertical;
        for (const QJsonValue& child : children)
        {
            NodePtr built = fromJson(child, depth + 1, seen);
            if (!built)
                return nullptr;
            node->children.push_back(std::move(built));
        }
        adopt(node.get());
        const QJsonArray sizes = object.value(QStringLiteral("sizes")).toArray();
        if (sizes.size() == children.size())
        {
            QList<int> list;
            for (const QJsonValue& size : sizes)
            {
                const double pixels = size.toDouble(-1);
                if (!size.isDouble() || pixels < 0 || pixels > 100000)
                {
                    list.clear();
                    break;
                }
                list.append(int(pixels));
            }
            node->sizes = list;
        }
        return node;
    }

    NodePtr parseLayout(const QString& text, bool* roomsFirst, QString* roomChat)
    {
        if (text.isEmpty())
            return nullptr;
        QJsonParseError error{};
        const QJsonDocument document = QJsonDocument::fromJson(text.toUtf8(), &error);
        if (error.error != QJsonParseError::NoError || !document.isObject())
            return nullptr;
        const QJsonObject object = document.object();
        if (object.value(QStringLiteral("version")).toInt(-1) != kLayoutVersion)
            return nullptr;
        QSet<int> seen;
        // The room as a panel of its own when this build saved it so; builds
        // that can't have that read "tree", which has it over the lists.
        NodePtr tree = fromJson(object.value(QLatin1String(kRoomTreeKey)), 0, seen);
        if (!tree || !seen.contains(PanelLayout::RoomPanel))
        {
            seen.clear();
            tree = fromJson(object.value(QStringLiteral("tree")), 0, seen);
        }
        if (!tree || !seen.contains(PanelLayout::Stage) || !seen.contains(PanelLayout::Players) ||
            !seen.contains(PanelLayout::Chat))
            return nullptr;
        normalize(tree.get());
        const QJsonObject first = object.value(QStringLiteral("roomsFirst")).toObject();
        roomsFirst[0] = first.value(QStringLiteral("side")).toBool(kDefaultRoomsFirst[0]);
        roomsFirst[1] = first.value(QStringLiteral("stacked")).toBool(kDefaultRoomsFirst[1]);
        *roomChat = object.value(QLatin1String(kRoomChatKey)).toString();
        return tree;
    }

    // Players over chat, to the right of the stage: the lobby as it always was.
    NodePtr defaultTree(int width, const Spacing& spacing)
    {
        NodePtr side = makeSplit(Qt::Vertical, makeLeaf(PanelLayout::Players), makeLeaf(PanelLayout::Chat),
                                 { kPlayersHeight, kChatHeight });
        return makeSplit(Qt::Horizontal, makeLeaf(PanelLayout::Stage), std::move(side),
                         { width - kSidebarWidth - spacing.stageHandle, kSidebarWidth });
    }

    // Sizes saved as "340,500", or none when they don't fit count panes.
    QList<int> parseSizes(const QString& text, int count)
    {
        QList<int> sizes;
        for (const QString& part : text.split(QLatin1Char(','), Qt::SkipEmptyParts))
        {
            bool ok = false;
            const int size = part.trimmed().toInt(&ok);
            if (!ok || size <= 0 || size > 100000)
                return {};
            sizes.append(size);
        }
        return sizes.size() == count ? sizes : QList<int>();
    }

    QString sizesText(const QList<int>& sizes)
    {
        QStringList parts;
        for (int size : sizes)
            parts << QString::number(size);
        return parts.join(QLatin1Char(','));
    }

    // A splitter state the lobby saved before panels could move. One whose
    // direction doesn't match is someone else's: the defaults stay. Docked,
    // the divider keeps its own width: a state carries the cards' gap.
    void restoreSplitterState(QSplitter* splitter, const QByteArray& state, const QList<int>& defaults, bool docked)
    {
        if (!splitter || state.isEmpty())
            return;
        const Qt::Orientation orientation = splitter->orientation();
        const int handleWidth = splitter->handleWidth();
        if (!splitter->restoreState(state) || splitter->orientation() != orientation)
        {
            splitter->setOrientation(orientation);
            splitter->setHandleWidth(handleWidth);
            splitter->setChildrenCollapsible(false);
            splitter->setSizes(defaults);
        }
        else if (docked && splitter->handleWidth() != handleWidth)
        {
            splitter->setHandleWidth(handleWidth);
        }
    }

    // Where the pointer is in rect: nearest an edge, or in the middle.
    Zone zoneIn(const QRect& rect, const QPoint& pos, bool middle)
    {
        const double x = (pos.x() - rect.left()) / double(std::max(1, rect.width()));
        const double y = (pos.y() - rect.top()) / double(std::max(1, rect.height()));
        if (middle && std::abs(x - 0.5) < 0.2 && std::abs(y - 0.5) < 0.2)
            return Zone::Center;
        const double left = x, right = 1 - x, top = y, bottom = 1 - y;
        const double nearest = std::min({ left, right, top, bottom });
        return nearest == left ? Zone::Left : nearest == right ? Zone::Right : nearest == top ? Zone::Top : Zone::Bottom;
    }

    // The zone's side of rect, share pixels of it (half, less half the gap,
    // when share is 0).
    QRect sideOf(const QRect& rect, Zone zone, int share, int gap)
    {
        const int width = share > 0 ? std::min(share, rect.width()) : (rect.width() - gap) / 2;
        const int height = share > 0 ? std::min(share, rect.height()) : (rect.height() - gap) / 2;
        switch (zone)
        {
        case Zone::Left:
            return QRect(rect.left(), rect.top(), width, rect.height());
        case Zone::Right:
            return QRect(rect.right() + 1 - width, rect.top(), width, rect.height());
        case Zone::Top:
            return QRect(rect.left(), rect.top(), rect.width(), height);
        case Zone::Bottom:
            return QRect(rect.left(), rect.bottom() + 1 - height, rect.width(), height);
        case Zone::Center:
            break;
        }
        return rect;
    }

    // A press on one of these is the control's. Anything else in a header that
    // takes clicks can say so with the "lobbyNoPanelDrag" property.
    bool isControl(QWidget* widget, const QPoint& pos)
    {
        if (qobject_cast<QAbstractButton*>(widget) || qobject_cast<QComboBox*>(widget) ||
            qobject_cast<QLineEdit*>(widget) || qobject_cast<QAbstractSpinBox*>(widget) ||
            qobject_cast<QAbstractSlider*>(widget) || qobject_cast<QAbstractScrollArea*>(widget) ||
            qobject_cast<QSplitterHandle*>(widget) ||
            widget->property("lobbyNoPanelDrag").toBool())
            return true;
        if (auto* tabs = qobject_cast<QTabBar*>(widget))
            return tabs->tabAt(pos) >= 0;
        return false;
    }
} // namespace

// ── The drop indicator ───────────────────────────────────────────────

namespace UserInterface
{
namespace Dialog
{

// Drawn over the panels while one is dragged: the panel fading where it is,
// where it would land, and its name at the pointer. It takes no clicks.
class PanelDropOverlay : public QWidget
{
public:
    struct Scene
    {
        QRect source;        // the panel being moved
        QString sourceLabel; // for a swap: the panel that would go there instead
        QRect indicator;     // where it would land
        QRect outline;       // the panel it would split or swap with
        QString label;       // the panel's name
        QPoint cursor;
        bool allowed = false;
    };

    explicit PanelDropOverlay(QWidget* parent)
        : QWidget(parent)
    {
        setObjectName("PanelDropOverlay");
        setAttribute(Qt::WA_TransparentForMouseEvents);
        hide();
    }

    void setScene(const Scene& scene)
    {
        m_scene = scene;
        update();
    }

    const Scene& scene() const { return m_scene; }

    // Square, like the docked panels it's drawn over.
    void setDocked(bool docked) { m_docked = docked; }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const Tokens& t = LobbyTheme::tokens();
        const auto rounded = [](const QRectF& rect, qreal radius) {
            QPainterPath path;
            path.addRoundedRect(rect, radius, radius);
            return path;
        };
        // A card's corner, and the corner just inside it.
        const qreal corner = m_docked ? 0 : 12;
        const qreal inner = m_docked ? 0 : 11;

        if (!m_scene.source.isEmpty())
        {
            const QRectF rect = QRectF(m_scene.source).adjusted(0.5, 0.5, -0.5, -0.5);
            QColor wash = t.bg;
            wash.setAlpha(t.dark ? 160 : 140);
            painter.fillPath(rounded(rect, corner), wash);
            painter.setPen(QPen(t.line2, 1.5, Qt::DashLine));
            painter.setBrush(Qt::NoBrush);
            painter.drawPath(rounded(rect.adjusted(1, 1, -1, -1), inner));
            if (!m_scene.sourceLabel.isEmpty())
                drawTag(painter, rect.center(), m_scene.sourceLabel);
        }

        if (!m_scene.outline.isEmpty() && m_scene.outline != m_scene.indicator)
        {
            QColor ring = t.accent;
            ring.setAlpha(120);
            painter.setPen(QPen(ring, 1.0));
            painter.setBrush(Qt::NoBrush);
            painter.drawPath(rounded(QRectF(m_scene.outline).adjusted(0.5, 0.5, -0.5, -0.5), corner));
        }

        if (!m_scene.indicator.isEmpty())
        {
            const QRectF rect = QRectF(m_scene.indicator).adjusted(1, 1, -1, -1);
            QColor fill = t.accent;
            fill.setAlphaF(t.dark ? 0.24 : 0.17);
            painter.fillPath(rounded(rect, inner), fill);
            painter.setPen(QPen(t.accent, 2.0));
            painter.setBrush(Qt::NoBrush);
            painter.drawPath(rounded(rect, inner));
        }

        // The panel's name at the pointer, off to the side so the drop shows.
        if (!m_scene.label.isEmpty())
        {
            const QSize size = tagSize(m_scene.label);
            QRect chip(m_scene.cursor + QPoint(16, 18), size);
            if (chip.right() > width() - 4)
                chip.moveRight(m_scene.cursor.x() - 12);
            if (chip.bottom() > height() - 4)
                chip.moveBottom(m_scene.cursor.y() - 12);
            painter.setPen(Qt::NoPen);
            for (int i = 6; i >= 1; --i)
            {
                const qreal strength = 1.0 - qreal(i) / 7;
                painter.setBrush(QColor(0, 0, 0, int((t.dark ? 60 : 28) * strength * strength)));
                painter.drawPath(rounded(QRectF(chip).adjusted(-i, -i + 2, i, i + 2), 8 + i));
            }
            drawChip(painter, chip, m_scene.label, m_scene.allowed ? t.ink : t.muted, m_scene.allowed ? t.line2 : t.line,
                     t.raise, m_scene.allowed ? t.muted : t.faint);
        }
    }

private:
    QFont tagFont() const { return LobbyTheme::pixelFont(11, 1.0); }

    QSize tagSize(const QString& text) const
    {
        const int textWidth = QFontMetrics(tagFont()).horizontalAdvance(text.toUpper());
        return QSize(10 + 14 + 6 + textWidth + 12, 28);
    }

    // A name in the middle of a panel: the one that would take its place.
    void drawTag(QPainter& painter, const QPointF& center, const QString& text)
    {
        if (text.isEmpty())
            return;
        const Tokens& t = LobbyTheme::tokens();
        QRect chip(QPoint(), tagSize(text));
        chip.moveCenter(center.toPoint());
        drawChip(painter, chip, text, t.ink2, t.line2, t.panel2, t.muted);
    }

    void drawChip(QPainter& painter, const QRect& chip, const QString& text, const QColor& ink, const QColor& border,
                  const QColor& fill, const QColor& iconColor)
    {
        QPainterPath path;
        path.addRoundedRect(QRectF(chip).adjusted(0.5, 0.5, -0.5, -0.5), 8, 8);
        painter.fillPath(path, fill);
        painter.setPen(QPen(border, 1.0));
        painter.setBrush(Qt::NoBrush);
        painter.drawPath(path);
        painter.drawPixmap(chip.left() + 10, chip.center().y() - 7,
                           LobbyTheme::icon(QStringLiteral("draggable"), iconColor, 14, devicePixelRatioF()));
        painter.setFont(tagFont());
        painter.setPen(ink);
        painter.drawText(QRectF(chip.adjusted(30, 0, -8, 0)).translated(0, LobbyTheme::pixelTextDrop(tagFont())),
                         Qt::AlignLeft | Qt::AlignVCenter, text.toUpper());
    }

    Scene m_scene;
    bool m_docked = false;
};

// As cards, the style sheet's gap. Docked, a 1 px rule in its contents rect:
// the margins either side are grab area over the panels' edges, which takes
// the mouse (Qt::WA_MouseNoMask) but isn't drawn (the mask).
class PanelSplitterHandle : public QSplitterHandle
{
public:
    PanelSplitterHandle(Qt::Orientation orientation, PanelSplitter* parent)
        : QSplitterHandle(orientation, parent)
    {
        if (parent->isDocked())
            applyDocked();
    }

    void applyDocked()
    {
        const bool docked = isDocked();
        setAttribute(Qt::WA_MouseNoMask, docked);
        if (docked)
        {
            setGrabMargins();
            setMask(QRegion(contentsRect()));
        }
        else
        {
            setContentsMargins(0, 0, 0, 0);
            clearMask();
        }
        update();
    }

protected:
    bool isDocked() const
    {
        auto* owner = qobject_cast<PanelSplitter*>(splitter());
        return owner != nullptr && owner->isDocked();
    }

    // Across the divider, whichever way it runs (the splitter can turn).
    void setGrabMargins()
    {
        const QMargins margins = orientation() == Qt::Horizontal ? kDockedGrabAcross : kDockedGrabAlong;
        if (contentsMargins() != margins)
            setContentsMargins(margins);
    }

    void resizeEvent(QResizeEvent* event) override
    {
        if (!isDocked())
        {
            QSplitterHandle::resizeEvent(event);
            return;
        }
        // QSplitter sizes a handle to the divider plus its margins, either
        // side, and lays out again when they change.
        setGrabMargins();
        setMask(QRegion(contentsRect()));
        QWidget::resizeEvent(event);
    }

    void paintEvent(QPaintEvent* event) override
    {
        if (!isDocked())
        {
            QSplitterHandle::paintEvent(event);
            return;
        }
        QPainter painter(this);
        const Tokens& t = LobbyTheme::tokens();
        // The accent while it's dragged, a step toward it under the pointer.
        // Beside the stage the rule is heavier and a step darker.
        auto* owner = qobject_cast<PanelSplitter*>(splitter());
        const QColor rule = owner && owner->isStructural() ? t.line2 : t.line;
        const QColor color = m_pressed ? t.accent : underMouse() ? LobbyTheme::mix(t.accent, rule, 0.5) : rule;
        painter.fillRect(contentsRect(), color);
    }

    void enterEvent(QEnterEvent* event) override
    {
        QSplitterHandle::enterEvent(event);
        if (isDocked())
            update();
    }

    void leaveEvent(QEvent* event) override
    {
        QSplitterHandle::leaveEvent(event);
        if (isDocked())
            update();
    }

    void mousePressEvent(QMouseEvent* event) override
    {
        if (event->button() == Qt::LeftButton)
        {
            m_pressed = true;
            auto* owner = qobject_cast<PanelSplitter*>(splitter());
            const int position = owner ? owner->snapPosition(owner->indexOf(this)) : -1;
            // Only where the divider can go.
            m_snap = position >= 0 && closestLegalPosition(position) == position ? position : -1;
            m_grab = event->position().toPoint().y() - (isDocked() ? contentsMargins().top() : 0);
        }
        if (!isDocked())
        {
            QSplitterHandle::mousePressEvent(event);
            return;
        }
        // QSplitterHandle keeps where in it the press was, and places the
        // divider at the pointer less that: from the rule, not from the edge
        // of the grab area, or the divider would jump by the margin.
        const QMargins margins = contentsMargins();
        QMouseEvent fromRule(event->type(), event->position() - QPointF(margins.left(), margins.top()),
                             event->scenePosition(), event->globalPosition(), event->button(), event->buttons(),
                             event->modifiers(), event->pointingDevice());
        QSplitterHandle::mousePressEvent(&fromRule);
        update();
    }

    // Near the snap position it holds there. By where the pointer is alone, so
    // it lets go the same way it caught.
    void mouseMoveEvent(QMouseEvent* event) override
    {
        const int position = parentWidget()->mapFromGlobal(event->globalPosition().toPoint()).y() - m_grab;
        if (m_snap < 0 || !m_pressed || std::abs(position - m_snap) > kSnapReach)
        {
            QSplitterHandle::mouseMoveEvent(event);
            return;
        }
        const QPointF shift(0, m_snap - position);
        QMouseEvent held(event->type(), event->position() + shift, event->scenePosition() + shift,
                         event->globalPosition() + shift, event->button(), event->buttons(), event->modifiers(),
                         event->pointingDevice());
        QSplitterHandle::mouseMoveEvent(&held);
    }

    void mouseReleaseEvent(QMouseEvent* event) override
    {
        if (event->button() == Qt::LeftButton)
            m_pressed = false;
        QSplitterHandle::mouseReleaseEvent(event);
        if (isDocked())
            update();
    }

private:
    bool m_pressed = false;
    int m_snap = -1; // the position it holds at while dragged
    int m_grab = 0;  // where in the divider the press was
};

} // namespace Dialog
} // namespace UserInterface

// ── PanelSplitter ────────────────────────────────────────────────────

PanelSplitter::PanelSplitter(Qt::Orientation orientation, QWidget* parent)
    : QSplitter(orientation, parent)
{
}

void PanelSplitter::setDocked(bool docked, int cardsGap, bool structural)
{
    const bool changed = docked != m_docked;
    m_docked = docked;
    m_structural = structural;
    if (changed)
    {
        for (int i = 0; i < count(); ++i)
        {
            if (auto* handle = dynamic_cast<PanelSplitterHandle*>(this->handle(i)))
                handle->applyDocked();
        }
    }
    setHandleWidth(docked ? (structural ? kDocked.stageHandle : kDocked.sideGap) : cardsGap);
    // The handles' margins changed, even where their width didn't.
    if (changed)
        refresh();
}

void PanelSplitter::setStageSnap(QWidget* stage, std::function<int()> height)
{
    m_stage = stage;
    m_stageSnap = std::move(height);
}

int PanelSplitter::snapPosition(int index) const
{
    if (orientation() != Qt::Vertical || !m_stage || !m_stageSnap)
        return -1;
    int holder = 0;
    while (holder < count() && widget(holder) != m_stage && !widget(holder)->isAncestorOf(m_stage))
        ++holder;
    // The stage's own edges: the divider under it, or the one over it.
    if (holder == count() || (index != holder && index != holder + 1))
        return -1;
    const int height = m_stageSnap();
    if (height <= 0)
        return -1;
    // What's around the stage keeps its height: the stage takes up the rest.
    const QRect box = widget(holder)->geometry();
    const int boxHeight = box.height() + height - m_stage->height();
    return index == holder ? box.bottom() + 1 - boxHeight - handleWidth() : box.top() + boxHeight;
}

QSplitterHandle* PanelSplitter::createHandle()
{
    return new PanelSplitterHandle(orientation(), this);
}

// ── PanelLayout ──────────────────────────────────────────────────────

PanelLayout::PanelLayout(QWidget* parent)
    : QWidget(parent)
{
    setObjectName("LobbyPanels");
    m_layout = new QVBoxLayout(this);
    m_layout->setContentsMargins(0, 0, 0, 0);
    m_layout->setSpacing(0);
    m_overlay = new PanelDropOverlay(this);
}

PanelLayout::~PanelLayout()
{
    if (m_dragActive)
        QApplication::restoreOverrideCursor();
    if (m_filtering)
        qApp->removeEventFilter(this);
}

void PanelLayout::setStage(QWidget* stage, QLayout* padding, QWidget* roomHeader)
{
    m_stage = stage;
    m_roomHeader = roomHeader;
    m_stagePadding = padding;
    if (padding)
        m_stageMargins = padding->contentsMargins();
}

void PanelLayout::setBrowse(QSplitter* browse, QWidget* live, QWidget* rooms)
{
    m_browse = browse;
    m_live = live;
    m_rooms = rooms;
}

// Before the first restore it only sets how restore builds. After, the
// panels are rebuilt where they are, at the sizes they have.
void PanelLayout::setDocked(bool docked)
{
    if (docked == m_docked)
        return;
    if (m_dragActive)
        endDrag(QPoint(), false);
    m_docked = docked;
    m_overlay->setDocked(docked);
    if (!m_root)
        return;
    captureSizes(m_root.get());
    rebuild();
    finishChange();
}

void PanelLayout::setSidePanel(Panel panel, QWidget* card)
{
    if (panel == Players)
        m_players = card;
    else if (panel == Chat)
        m_chat = card;
    else
        return;
    // Beside another panel, never narrower than the sidebar could get.
    card->setMinimumWidth(std::max(card->minimumWidth(), kSideMinWidth));
}

void PanelLayout::setChatPanel(int tab, QWidget* card)
{
    const int panel = ServerChat + tab;
    if (!card)
    {
        m_chatPanels.remove(panel);
        return;
    }
    card->setMinimumWidth(kSideMinWidth);
    m_chatPanels.insert(panel, card);
}

void PanelLayout::setChatOrder(QWidget* card, const QList<int>& tabs)
{
    const int id = m_chatPanels.key(card, -1);
    if (id < ServerChat || tabs.isEmpty())
        return;
    const auto previous = m_chatGroups.value(id - ServerChat);
    if (!std::is_permutation(previous.cbegin(), previous.cend(), tabs.cbegin(), tabs.cend()))
        return;
    auto* group = findLeaf(m_root.get(), id);
    if (!group) // the room chat in the room: a group of one, in no splitter here
        return;
    group->tabs.clear();
    for (int tab : tabs)
        group->tabs.append(ServerChat + tab);
    group->panel = group->tabs.first();
    m_chatPanels.remove(id);
    m_chatPanels.insert(group->panel, card);
    m_chatGroups.remove(id - ServerChat);
    m_chatGroups.insert(tabs.first(), tabs);
    finishChange();
}

void PanelLayout::dragChatTab(int tab, QWidget* page, const QString& label, const QPoint& globalPos, bool lastInBar)
{
    if (!m_root || m_dragActive || tab < 0 || !page)
        return;
    if (page->window() != window() && (ServerChat + tab != RoomChat || !m_roomChatInRoom ||
                                      !m_roomChatArea || !m_roomChatArea->isAncestorOf(page)))
        return;
    m_pressPanel = -1;
    m_dragPanel = lastInBar ? Chat : ServerChat + tab;
    m_dragTab = ServerChat + tab;
    m_dragSource = chatSourceOf(ServerChat + tab);
    m_dragChatPage = page;
    m_dragTabLabel = label;
    beginDrag(globalPos);
}

int PanelLayout::chatSourceOf(int panel) const
{
    if (panel == RoomChat && m_roomChatInRoom)
        return RoomChat;
    const auto* group = m_root ? chatGroup(m_root.get(), panel) : nullptr;
    return group ? group->panel : Chat;
}

QWidget* PanelLayout::hostedRoomChat() const
{
    return m_roomChatInRoom ? m_chatPanels.value(RoomChat).data() : nullptr;
}

bool PanelLayout::draggingRoomChat() const
{
    if (!m_dragActive)
        return false;
    // By its tab, wherever it is, or by its header in the room.
    if (m_dragTab == RoomChat)
        return true;
    // By the header of a panel of its own: not one it shares with other tabs.
    if (m_dragPanel != RoomChat || m_dragSource >= 0 || !m_root)
        return false;
    const Node* group = chatGroup(m_root.get(), RoomChat);
    return group && group->tabs.size() == 1;
}

void PanelLayout::setRoomChatHost(QWidget* area, std::function<void(QWidget*, Zone)> host)
{
    m_roomChatArea = area;
    m_roomChatHost = std::move(host);
}

void PanelLayout::releaseRoomChat()
{
    m_roomChatInRoom = false;
}

void PanelLayout::setRoomPanel(QWidget* host, std::function<void(bool)> place, std::function<void(LobbyMenu&)> menu)
{
    m_roomHost = host;
    m_roomPlace = std::move(place);
    m_roomMenu = std::move(menu);
}

bool PanelLayout::roomApart() const
{
    return !m_roomOver && m_root && m_roomHost && holds(m_root.get(), RoomPanel);
}

void PanelLayout::setRoomApart(bool apart)
{
    if (!m_root || !m_roomHost || apart == roomApart())
        return;
    if (m_dragActive)
        endDrag(QPoint(), false);
    captureSizes(m_root.get());
    const Spacing& spacing = spacingFor(m_docked);
    // Keep a hidden slot so restoring the panel also restores its neighbors and divider sizes.
    if (apart && !holds(m_root.get(), RoomPanel))
        insertBeside(m_root, Stage, makeLeaf(RoomPanel), Zone::Right, stageNeed(), roomNeed(), spacing);
    m_roomOver = !apart;
    rebuild();
    finishChange();
}

void PanelLayout::flashRoom()
{
    if (m_dragActive || !roomApart())
        return;
    const QRect area = panelRect(RoomPanel);
    if (area.isEmpty())
        return;
    // The drop indicator's look, where the room is, and nothing else.
    PanelDropOverlay::Scene scene;
    scene.indicator = area;
    m_overlay->setGeometry(rect());
    m_overlay->setScene(scene);
    m_overlay->raise();
    m_overlay->show();
    const int flash = ++m_flash;
    QTimer::singleShot(700, this, [this, flash]() {
        if (flash != m_flash || m_dragActive)
            return;
        m_overlay->hide();
        m_overlay->setScene(PanelDropOverlay::Scene());
    });
}

QSize PanelLayout::roomNeed() const
{
    // The height the stage holds at when a divider is dragged: the room's,
    // at the width it has where it is.
    return QSize(0, m_stageSnap ? std::max(0, m_stageSnap()) : 0);
}

void PanelLayout::putRoomChatInRoom(Zone side)
{
    if (!m_root || side == Zone::Center)
        return;
    if (m_dragActive)
        endDrag(QPoint(), false);
    if (m_roomChatInRoom)
    {
        if (side == m_roomChatSide)
            return;
        m_roomChatSide = side;
        if (m_roomChatHost)
            m_roomChatHost(hostedRoomChat(), side);
        finishChange();
        return;
    }
    captureSizes(m_root.get());
    // Out of the tree (or the main chat's tabs), the space it had to its neighbors.
    if (chatGroup(m_root.get(), RoomChat))
        takeChat(m_root, RoomChat, spacingFor(m_docked));
    m_roomChatSide = side;
    m_roomChatInRoom = true;
    rebuild();
    finishChange();
}

void PanelLayout::splitChat(int tab, bool beside)
{
    if (!m_root || tab < 0)
        return;
    captureSizes(m_root.get());
    const Spacing& spacing = spacingFor(m_docked);
    const int panel = ServerChat + tab;
    if (panel == RoomChat && m_roomChatInRoom)
    {
        // Out of the room, a panel of its own beside (or under) the chat.
        releaseRoomChat();
        insertBeside(m_root, Chat, makeLeaf(RoomChat), beside ? Zone::Right : Zone::Bottom, stageNeed(), QSize(), spacing);
        rebuild();
        finishChange();
        return;
    }
    const auto* group = chatGroup(m_root.get(), panel);
    const int neighbor = group && group->tabs.size() > 1
        ? group->tabs.at(group->panel == panel ? 1 : 0) : Chat;
    NodePtr moving = takeChat(m_root, panel, spacing);
    insertBeside(m_root, neighbor, std::move(moving), beside ? Zone::Right : Zone::Bottom, stageNeed(), QSize(), spacing);
    rebuild();
    finishChange();
}

void PanelLayout::groupChat(int tab, int withTab)
{
    // New conversations start in the main chat. Only a split destination
    // needs a layout change.
    Node* group = m_root ? chatGroup(m_root.get(), ServerChat + withTab) : nullptr;
    if (!group || chatGroup(m_root.get(), ServerChat + tab))
        return;
    captureSizes(m_root.get());
    group->tabs.append(ServerChat + tab);
    rebuild();
    finishChange();
}

void PanelLayout::mergeChat(int tab)
{
    if (m_root && ServerChat + tab == RoomChat && m_roomChatInRoom)
    {
        // Out of the room, into the main chat's tabs.
        captureSizes(m_root.get());
        releaseRoomChat();
        rebuild(tab);
        finishChange();
        return;
    }
    Node* group = m_root ? chatGroup(m_root.get(), ServerChat + tab) : nullptr;
    if (!group)
        return;
    captureSizes(m_root.get());
    // If the other channels have closed, keep the sole chat where it is.
    if (m_chat->isHidden() && group->tabs.size() == 1)
        swapLeaves(m_root.get(), Chat, ServerChat + tab);
    takeChat(m_root, ServerChat + tab, spacingFor(m_docked));
    rebuild(tab);
    finishChange();
}

QWidget* PanelLayout::panelWidget(int panel) const
{
    switch (panel)
    {
    case Stage:
        return m_stage;
    case RoomPanel:
        return m_roomHost;
    case Players:
        return m_players;
    case Chat:
        return m_chat;
    case Live:
        return m_live;
    case Rooms:
        return m_rooms;
    default:
        return m_chatPanels.value(panel);
    }
}

QString PanelLayout::panelTitle(int panel) const
{
    switch (panel)
    {
    case Stage:
    case RoomPanel:
        return tr("Room");
    case Players:
        return tr("Players");
    case Chat:
        return tr("Chat");
    case Live:
        return tr("Playing");
    case Rooms:
        return tr("Open rooms");
    default:
        return panelWidget(panel) ? panelWidget(panel)->accessibleName() : QString();
    }
}

// ── Building ─────────────────────────────────────────────────────────

void PanelLayout::restore()
{
    QSettings settings("RMG-K", "n02");
    bool roomsFirst[2] = { kDefaultRoomsFirst[0], kDefaultRoomsFirst[1] };
    QString roomChat;
    NodePtr tree = parseLayout(settings.value(kLayoutSetting).toString(), roomsFirst, &roomChat);
    const bool saved = tree != nullptr;
    if (!saved)
    {
        tree = defaultTree(window()->width(), spacingFor(m_docked));
        roomsFirst[0] = kDefaultRoomsFirst[0];
        roomsFirst[1] = kDefaultRoomsFirst[1];
        roomChat.clear();
    }
    // With nowhere to put the room's panel, it's over the lists.
    if (!m_roomHost && holds(tree.get(), RoomPanel))
        takeLeaf(tree, RoomPanel, spacingFor(m_docked));
    m_root = std::move(tree);
    m_roomOver = holds(m_root.get(), RoomPanel) && settings.value(kRoomOverSetting, false).toBool();
    if (m_browse)
        m_browse->setOrientation(settings.value(kBrowseLayoutSetting).toString() == QLatin1String("side")
                                     ? Qt::Horizontal : Qt::Vertical);
    m_roomsFirst[0] = roomsFirst[0];
    m_roomsFirst[1] = roomsFirst[1];
    // In the room on the side saved, or below the seats; apart, it's wherever the
    // tree has it (the main chat's tabs when that's nowhere).
    m_roomChatSide = kDefaultRoomChatSide;
    m_roomChatInRoom = (saved ? roomChat != QLatin1String(kRoomChatApart) : true) &&
                       !chatGroup(m_root.get(), RoomChat);
    if (m_roomChatInRoom && !zoneNamed(roomChat, &m_roomChatSide))
        m_roomChatSide = kDefaultRoomChatSide;
    rebuild();
    if (!saved)
        applyLegacySizes();
    restoreBrowseSplit();
}

// Today's arrangement keeps the splitter settings it always had, so a lobby
// that never moved a panel opens exactly as before.
void PanelLayout::applyLegacySizes()
{
    if (!m_root || shape(m_root.get()) != QLatin1String(kDefaultShape))
        return;
    QSettings settings("RMG-K", "n02");
    Node* side = m_root->children[1].get();
    restoreSplitterState(m_root->splitter, settings.value(kMainSetting).toByteArray(), m_root->sizes, m_docked);
    restoreSplitterState(side->splitter, settings.value(kSidebarSetting).toByteArray(), side->sizes, m_docked);
}

void PanelLayout::rebuild(int returnedTab)
{
    if (!m_root || !m_stage || !m_players || !m_chat)
        return;

    // Reparenting a widget drops its focus: put it back afterwards, so a
    // half-typed chat line keeps its caret. The window's own focus child, as
    // the lobby needn't be the active window.
    QPointer<QWidget> focus = window()->focusWidget();
    if (focus && !isAncestorOf(focus))
        focus = nullptr;

    // Out of the old dividers before they go, keeping whether each is hidden.
    // Until the new ones are up, the tree points at widgets on their way out.
    m_rebuilding = true;
    QMap<int, QList<int>> groups;
    collectChats(m_root.get(), groups);
    // The room chat in the room is a chat panel of its own too, in no
    // splitter. One the tree has is where the tree has it.
    if (m_roomChatInRoom && chatGroup(m_root.get(), RoomChat))
        m_roomChatInRoom = false;
    if (m_roomChatInRoom && m_roomChatHost)
        groups.insert(RoomChat - ServerChat, { RoomChat - ServerChat });
    if (groups != m_chatGroups)
    {
        m_chatGroups = groups;
        m_chatPanels.clear();
        emit chatPanelsChanged(groups, returnedTab);
    }
    // The room window into its panel or over the lists (the dialog shows its
    // panel only while there's a room in it), out of the old dividers too.
    if (m_roomPlace)
        m_roomPlace(roomApart());
    QWidget* hosted = hostedRoomChat();
    QList<QWidget*> panels = { m_stage, m_players, m_chat };
    if (m_roomHost)
        panels.append(m_roomHost);
    for (const auto& card : std::as_const(m_chatPanels))
        if (card && card != hosted)
            panels.append(card);
    QSet<QWidget*> hidden;
    for (QWidget* panel : panels)
    {
        if (panel->isHidden() && panel->testAttribute(Qt::WA_WState_ExplicitShowHide))
            hidden.insert(panel);
        panel->setParent(this);
    }
    // The room chat into the room (or the room told it has none), out of the
    // old dividers before they go.
    if (m_roomChatHost)
    {
        const bool hostedHidden = hosted && hosted->isHidden() && hosted->testAttribute(Qt::WA_WState_ExplicitShowHide);
        m_roomChatHost(hosted, m_roomChatSide);
        if (hosted)
            hosted->setVisible(!hostedHidden);
    }
    if (m_rootBox)
    {
        m_layout->removeWidget(m_rootBox);
        m_rootBox->hide();
        m_rootBox->deleteLater();
        m_rootBox = nullptr;
    }

    const int outer = spacingFor(m_docked).outer;
    m_rootBox = build(m_root.get(), QMargins(outer, outer, outer, outer));
    m_layout->addWidget(m_rootBox);
    for (QWidget* panel : panels)
        panel->setVisible(!hidden.contains(panel));
    m_rootBox->show();
    m_rebuilding = false;
    refreshVisibility();
    m_overlay->raise();

    if (focus && focus->isVisibleTo(this))
        focus->setFocus(Qt::OtherFocusReason);
}

// edges: the space to leave on each side, the window's margin on an outer edge
// or this panel's part of the gap at a divider.
QWidget* PanelLayout::build(Node* node, const QMargins& edges, bool padded)
{
    node->splitter = nullptr;
    if (node->panel == Stage)
    {
        m_stageMargins = edges;
        if (m_stagePadding)
            m_stagePadding->setContentsMargins(edges);
        node->box = m_stage;
        return m_stage;
    }
    if (node->panel >= 0)
    {
        QWidget* card = panelWidget(node->panel);
        if (edges.isNull() && !padded)
        {
            node->box = card;
            return card;
        }
        auto* cell = new QWidget(this);
        cell->setObjectName("PanelCell");
        auto* cellLayout = new QVBoxLayout(cell);
        cellLayout->setContentsMargins(edges);
        cellLayout->setSpacing(0);
        cellLayout->addWidget(card);
        node->box = cell;
        return cell;
    }

    const bool stageHere = holds(node, Stage);
    const bool roomHere = holds(node, RoomPanel);
    auto* splitter = new PanelSplitter(node->orientation, this);
    splitter->setObjectName("PanelSplitter");
    splitter->setChildrenCollapsible(false);
    splitter->setDocked(m_docked, structural(node) ? kCards.stageHandle : kCards.sideGap, structural(node));
    // A divider holds where the room just fits: its panel's, or the stage's
    // while the room is over the lists.
    const auto snap = [this]() { return m_stageSnap ? m_stageSnap() : 0; };
    if (roomHere && roomApart())
        splitter->setStageSnap(m_roomHost, snap);
    else if (stageHere && !roomApart())
        splitter->setStageSnap(m_stage, snap);
    node->splitter = splitter;
    const bool horizontal = node->orientation == Qt::Horizontal;
    const int count = int(node->children.size());
    // Beside the stage, a panel with no margin now can have one once its
    // neighbor hides: it keeps a cell for it.
    const bool padChildren = stageHere && spacingFor(m_docked).outer > 0;
    for (int i = 0; i < count; ++i)
    {
        Node* child = node->children[size_t(i)].get();
        const QMargins childEdges = stageHere ? innerEdges(edges, node->orientation, i > 0, i + 1 < count) : QMargins();
        splitter->addWidget(build(child, childEdges, padChildren));
        // Beside the stage, the room's panel grows across but keeps the
        // height it fits in.
        const bool grows = stageHere ? holds(child, Stage) || (horizontal && holds(child, RoomPanel))
                                     : child->panel != Players;
        splitter->setStretchFactor(i, grows ? 1 : 0);
    }
    if (sized(node))
        splitter->setSizes(node->sizes);

    if (!stageHere && (!edges.isNull() || padded))
    {
        auto* frame = new QWidget(this);
        frame->setObjectName("PanelCell");
        auto* frameLayout = new QVBoxLayout(frame);
        frameLayout->setContentsMargins(edges);
        frameLayout->setSpacing(0);
        frameLayout->addWidget(splitter);
        node->box = frame;
        return frame;
    }
    node->box = splitter;
    return splitter;
}

// A divided area whose panels are all hidden takes no room.
void PanelLayout::refreshVisibility()
{
    const std::function<bool(Node*)> visit = [&](Node* node) -> bool {
        bool shown = false;
        if (node->panel >= 0)
        {
            QWidget* panel = panelWidget(node->panel);
            shown = panel && !(panel->isHidden() && panel->testAttribute(Qt::WA_WState_ExplicitShowHide));
        }
        else
        {
            for (const auto& child : node->children)
                shown = visit(child.get()) || shown;
        }
        if (node->box && node->box != panelWidget(node->panel) && node->box->isHidden() == shown)
            node->box->setVisible(shown);
        node->shown = shown;
        return shown;
    };
    if (!m_root || m_rebuilding)
        return;
    visit(m_root.get());
    const int outer = spacingFor(m_docked).outer;
    fitEdges(m_root.get(), QMargins(outer, outer, outer, outer));
}

// A divider before or after a hidden panel hides with it, and with it the
// gap it made: the panel that was beside it then reaches the window's edge
// (or the next divider out), and needs the margin build left off that side.
// The room's panel hides whenever there's no room, or it's popped out.
void PanelLayout::fitEdges(Node* node, const QMargins& edges)
{
    if (node->panel == Stage)
    {
        m_stageMargins = edges;
        if (m_stagePadding && m_stagePadding->contentsMargins() != edges)
            m_stagePadding->setContentsMargins(edges);
        return;
    }
    if (!holds(node, Stage))
    {
        // A panel's cell, or a divided area's frame: none when build gave it no margin.
        QWidget* box = node->box;
        if (box && box != panelWidget(node->panel) && box != node->splitter && box->layout() &&
            box->layout()->contentsMargins() != edges)
            box->layout()->setContentsMargins(edges);
        return;
    }
    const int count = int(node->children.size());
    for (int i = 0; i < count; ++i)
    {
        bool before = false;
        bool after = false;
        for (int k = 0; k < count; ++k)
        {
            if (k != i && node->children[size_t(k)]->shown)
                (k < i ? before : after) = true;
        }
        fitEdges(node->children[size_t(i)].get(), innerEdges(edges, node->orientation, before, after));
    }
}

void PanelLayout::captureSizes(Node* node) const
{
    if (!node || node->panel >= 0)
        return;
    // Preserve the share of a hidden room or spectator chat while remembering
    // divider adjustments between the panels that are still on screen.
    if (node->splitter && node->splitter->count() == int(node->children.size()))
    {
        const QList<int> sizes = node->splitter->sizes();
        if (std::all_of(sizes.begin(), sizes.end(), [](int size) { return size > 0; }))
            node->sizes = sizes;
        else if (sized(node) && node->orientation == Qt::Horizontal && m_roomHost && m_roomHost->isHidden() &&
                 holds(node, Stage) && holds(node, RoomPanel))
        {
            // The stage fills the hidden room's space. Preserve their split
            // and keep fixed-width neighbors at their actual widths.
            for (int i = 0; i < sizes.size(); ++i)
            {
                const Node* child = node->children[size_t(i)].get();
                if (sizes[i] > 0 && !structural(child))
                    node->sizes[i] = sizes[i];
            }
        }
        else if (sized(node))
        {
            int before = 0, now = 0;
            for (int i = 0; i < sizes.size(); ++i)
            {
                if (sizes[i] > 0)
                {
                    before += node->sizes[i];
                    now += sizes[i];
                }
            }
            if (before > 0 && now > 0)
                for (int i = 0; i < sizes.size(); ++i)
                    if (sizes[i] > 0)
                        node->sizes[i] = std::max(1, qRound(double(sizes[i]) * before / now));
        }
    }
    for (const auto& child : node->children)
        captureSizes(child.get());
}

void PanelLayout::save()
{
    if (!m_root)
        return;
    captureSizes(m_root.get());
    QSettings settings("RMG-K", "n02");
    const bool defaultShape = shape(m_root.get()) == QLatin1String(kDefaultShape);
    // Docked, a divider's state would carry its 1 px width to a build that
    // only has cards: the arrangement below keeps the sizes instead.
    if (defaultShape && !m_docked)
    {
        // What the lobby saved before panels could move, so older builds and
        // this one agree about it.
        if (m_root->splitter)
            settings.setValue(kMainSetting, m_root->splitter->saveState());
        if (QSplitter* side = m_root->children[1]->splitter)
            settings.setValue(kSidebarSetting, side->saveState());
    }
    settings.setValue(kRoomOverSetting, m_roomOver);
    const bool roomChatDefault = m_roomChatInRoom && m_roomChatSide == kDefaultRoomChatSide;
    if (defaultShape && !m_docked && m_roomsFirst[0] == kDefaultRoomsFirst[0] && m_roomsFirst[1] == kDefaultRoomsFirst[1] &&
        roomChatDefault)
    {
        settings.remove(kLayoutSetting);
    }
    else
    {
        QJsonObject object;
        object[QStringLiteral("version")] = kLayoutVersion;
        // Private tab ids are only meaningful for this connection.
        auto tree = clone(m_root.get());
        for (const auto& tabs : std::as_const(m_chatGroups))
            for (int tab : tabs)
                if (ServerChat + tab >= PrivateChat)
                    takeChat(tree, ServerChat + tab, spacingFor(m_docked));
        // The room as a panel of its own; and for builds that can't have
        // that (they'd drop the whole arrangement), the rest with it over
        // the lists.
        if (holds(tree.get(), RoomPanel))
        {
            object[QLatin1String(kRoomTreeKey)] = toJson(tree.get());
            takeLeaf(tree, RoomPanel, spacingFor(m_docked));
        }
        object[QStringLiteral("tree")] = toJson(tree.get());
        QJsonObject first;
        first[QStringLiteral("side")] = m_roomsFirst[0];
        first[QStringLiteral("stacked")] = m_roomsFirst[1];
        object[QStringLiteral("roomsFirst")] = first;
        object[QLatin1String(kRoomChatKey)] = m_roomChatInRoom ? zoneName(m_roomChatSide) : QString::fromLatin1(kRoomChatApart);
        settings.setValue(kLayoutSetting, QString::fromUtf8(QJsonDocument(object).toJson(QJsonDocument::Compact)));
    }
    saveBrowseSplit(settings);
}

// Save sizes only. Older builds must never restore a thin divider as the
// gap between two separate cards.
void PanelLayout::saveBrowseSplit(QSettings& settings) const
{
    if (!m_browse)
        return;
    const bool stacked = m_browse->orientation() == Qt::Vertical;
    const QList<int> sizes = m_browse->sizes();
    if (std::all_of(sizes.begin(), sizes.end(), [](int size) { return size > 0; }))
        settings.setValue(browseSizesKey(stacked, m_docked), sizesText(sizes));
}

void PanelLayout::reset()
{
    if (m_dragActive)
        endDrag(QPoint(), false);
    QSettings settings("RMG-K", "n02");
    for (const char* key : { kLayoutSetting, kMainSetting, kSidebarSetting, kSideBySideSetting, kStackedSetting,
                             kSideBySideDockedSetting, kStackedDockedSetting, kSideBySideJoinedSetting, kStackedJoinedSetting })
        settings.remove(key);
    m_roomsFirst[0] = kDefaultRoomsFirst[0];
    m_roomsFirst[1] = kDefaultRoomsFirst[1];
    m_roomOver = false;
    // The room chat back in the room, below the seats.
    m_roomChatInRoom = true;
    m_roomChatSide = kDefaultRoomChatSide;
    m_root = defaultTree(width() > 0 && isVisible() ? width() : window()->width(), spacingFor(m_docked));
    if (m_browse)
        m_browse->setOrientation(Qt::Vertical);
    settings.remove(kBrowseLayoutSetting);
    rebuild();
    restoreBrowseSplit();
    finishChange();
    emit layoutReset();
}

// Once the new arrangement is laid out: keep it, and let the room window refit.
void PanelLayout::finishChange()
{
    if (m_saveQueued)
        return;
    m_saveQueued = true;
    QTimer::singleShot(0, this, [this]() {
        m_saveQueued = false;
        if (QLayout* top = window()->layout())
            top->activate();
        save();
        emit arrangementChanged();
    });
}

QString PanelLayout::arrangementText() const
{
    if (!m_root)
        return QString();
    const bool stacked = browseStacked();
    return QStringLiteral("%1 %2 %3 room-chat:%4").arg(shape(m_root.get()), stacked ? QStringLiteral("stacked") : QStringLiteral("side"),
                                          m_roomsFirst[stacked ? 1 : 0] ? QStringLiteral("rooms-first") : QStringLiteral("live-first"),
                                          m_roomChatInRoom ? zoneName(m_roomChatSide) : QString::fromLatin1(kRoomChatApart));
}

// ── Live and Open rooms ──────────────────────────────────────────────

bool PanelLayout::browseStacked() const
{
    return m_browse && m_browse->orientation() == Qt::Vertical;
}

void PanelLayout::applyBrowseOrder()
{
    if (!m_browse || !m_live || !m_rooms)
        return;
    QWidget* first = m_roomsFirst[browseStacked() ? 1 : 0] ? m_rooms.data() : m_live.data();
    if (m_browse->indexOf(first) != 0)
        m_browse->insertWidget(0, first);
}

// The divider where the player left it in this direction. A saved state
// carries its own orientation, and the direction wins: one that disagrees is
// dropped.
void PanelLayout::restoreBrowseSplit()
{
    if (!m_browse)
        return;
    applyBrowseOrder();
    const Qt::Orientation orientation = m_browse->orientation();
    const int handleWidth = m_browse->handleWidth();
    QSettings settings("RMG-K", "n02");
    // Fall back to the separate cards' state on first use.
    const QList<int> sizes = parseSizes(
        settings.value(browseSizesKey(orientation == Qt::Vertical, m_docked)).toString(), m_browse->count());
    if (!sizes.isEmpty())
    {
        m_browse->setSizes(sizes);
        return;
    }
    const QByteArray state = settings.value(orientation == Qt::Vertical ? kStackedSetting : kSideBySideSetting).toByteArray();
    if (state.isEmpty() || !m_browse->restoreState(state) || m_browse->orientation() != orientation)
    {
        // A rejected state has already set its own handle width and collapsing.
        m_browse->setOrientation(orientation);
        m_browse->setHandleWidth(handleWidth);
        m_browse->setChildrenCollapsible(false);
        const bool liveFirst = m_browse->indexOf(m_live) == 0;
        if (orientation == Qt::Horizontal)
            m_browse->setSizes(liveFirst ? QList<int>{ 340, 500 } : QList<int>{ 500, 340 });
        else
            m_browse->setSizes({ 1, 1 });
    }
    else if (m_browse->handleWidth() != handleWidth)
    {
        // The saved split can come from either separate or joined cards.
        m_browse->setHandleWidth(handleWidth);
    }
}

// Live beside the open rooms, or one above the other. Each way keeps its own
// divider.
void PanelLayout::setBrowseStacked(bool stacked)
{
    const Qt::Orientation orientation = stacked ? Qt::Vertical : Qt::Horizontal;
    if (!m_browse || m_browse->orientation() == orientation)
        return;
    QSettings settings("RMG-K", "n02");
    saveBrowseSplit(settings);
    m_browse->setOrientation(orientation);
    restoreBrowseSplit();
    settings.setValue(kBrowseLayoutSetting, stacked ? QStringLiteral("stacked") : QStringLiteral("side"));
}

// ── Menus ────────────────────────────────────────────────────────────

void PanelLayout::addMenuItems(LobbyMenu& menu)
{
    QAction* reset = menu.addItem(QStringLiteral("arrow-go-back-line"), tr("Reset layout"));
    reset->setObjectName("ResetLayoutAction");
    // Queued: the panels are rebuilt once the menu has closed.
    connect(reset, &QAction::triggered, this, &PanelLayout::reset, Qt::QueuedConnection);
}

void PanelLayout::showHeaderMenu(int panel, const QPoint& globalPos)
{
    LobbyMenu menu(this);
    // The room's title bar: where the room goes, too.
    if (panel == RoomPanel && m_roomMenu)
    {
        m_roomMenu(menu);
        menu.addSeparator();
    }
    addMenuItems(menu);
    menu.exec(globalPos);
}

// ── Dragging ─────────────────────────────────────────────────────────

QRect PanelLayout::headerRect(QWidget* card) const
{
    // A panel's header is the first thing in its layout (the title row), or
    // what its "lobbyPanelHeader" property says (the chat's tabs): that high,
    // the card's whole width.
    if (auto* header = card->property("lobbyPanelHeader").value<QWidget*>())
        return QRect(0, 0, card->width(), header->mapTo(card, QPoint(0, header->height())).y());
    QLayout* layout = card->layout();
    if (!layout || layout->count() == 0)
        return QRect();
    return QRect(0, 0, card->width(), layout->itemAt(0)->geometry().bottom() + 1);
}

int PanelLayout::headerPanelAt(QWidget* widget, const QPoint& pos) const
{
    for (QWidget* ancestor = widget; ancestor && ancestor != this && !ancestor->isWindow();
         ancestor = ancestor->parentWidget())
    {
        // The room's title bar moves the room: out of the stage to a panel
        // of its own, or that panel elsewhere.
        int panel = ancestor == m_roomHeader ? (m_roomHost ? RoomPanel : Stage) : -1;
        for (int candidate : { Players, Chat, Live, Rooms })
        {
            if (ancestor == panelWidget(candidate))
                panel = candidate;
        }
        if (panel < 0)
            panel = m_chatPanels.key(ancestor, -1);
        if (panel < 0)
            continue;
        if ((panel == Live || panel == Rooms) && !m_browse)
            return -1;
        const QRect header = panel == Stage || panel == RoomPanel ? ancestor->rect() : headerRect(ancestor);
        if (!ancestor->isEnabled() || !header.contains(widget->mapTo(ancestor, pos)))
            return -1;
        for (QWidget* inner = widget; inner != ancestor; inner = inner->parentWidget())
        {
            if (isControl(inner, widget->mapTo(inner, pos)))
                return -1;
        }
        return panel;
    }
    return -1;
}

QRect PanelLayout::panelRect(int panel) const
{
    // Over the lists, the room is where the stage is.
    if (panel == RoomPanel && !roomApart())
        return panelRect(Stage);
    QWidget* widget = panelWidget(panel);
    if (!widget || !widget->isVisible() || !isAncestorOf(widget))
        return QRect();
    const QRect rect(widget->mapTo(this, QPoint(0, 0)), widget->size());
    return panel == Stage ? rect.marginsRemoved(m_stageMargins) : rect;
}

QRect PanelLayout::panelBox(int panel) const
{
    if (!m_root)
        return QRect();
    const Node* leaf = findLeaf(m_root.get(), panel);
    if (!leaf || !leaf->box || !leaf->box->isVisible())
        return QRect();
    return QRect(leaf->box->mapTo(this, QPoint(0, 0)), leaf->box->size());
}

bool PanelLayout::eventFilter(QObject* watched, QEvent* event)
{
    const QEvent::Type type = event->type();
    switch (type)
    {
    case QEvent::ShowToParent:
    case QEvent::HideToParent:
        if (watched == m_players || watched == m_chat || watched == m_stage || watched == m_roomHost ||
            (watched->isWidgetType() && m_chatPanels.key(static_cast<QWidget*>(watched), -1) >= 0))
            refreshVisibility();
        return false;
    case QEvent::ApplicationDeactivate:
        m_pressPanel = -1;
        if (m_dragActive)
            endDrag(QPoint(), false);
        return false;
    case QEvent::KeyPress:
        if (m_dragActive && static_cast<QKeyEvent*>(event)->key() == Qt::Key_Escape)
        {
            endDrag(QPoint(), false);
            return true;
        }
        return false;
    case QEvent::ContextMenu:
    {
        if (m_dragActive || !watched->isWidgetType())
            return false;
        auto* widget = static_cast<QWidget*>(watched);
        auto* menuEvent = static_cast<QContextMenuEvent*>(event);
        if (menuEvent->reason() != QContextMenuEvent::Mouse || widget->window() != window())
            return false;
        const int panel = headerPanelAt(widget, menuEvent->pos());
        if (panel < 0)
            return false;
        showHeaderMenu(panel, menuEvent->globalPos());
        return true;
    }
    case QEvent::MouseButtonPress:
    case QEvent::MouseButtonDblClick:
    case QEvent::MouseButtonRelease:
    case QEvent::MouseMove:
        break;
    default:
        return false;
    }

    if (!watched->isWidgetType())
        return false;
    auto* widget = static_cast<QWidget*>(watched);
    auto* mouse = static_cast<QMouseEvent*>(event);
    const QPoint global = mouse->globalPosition().toPoint();

    // While a panel is in the air, nothing under it takes the pointer.
    if (m_dragActive)
    {
        if (type == QEvent::MouseMove)
            moveDrag(global);
        else if (type == QEvent::MouseButtonRelease && mouse->button() == Qt::LeftButton)
            endDrag(global, true);
        return true;
    }
    if (widget->window() != window())
    {
        auto* chat = hostedRoomChat();
        if (!chat || (widget != chat && !chat->isAncestorOf(widget)))
            return false;
    }

    switch (type)
    {
    case QEvent::MouseButtonPress:
        // The press goes on to whatever is under it; only moving far enough
        // makes it a drag. Called again for each parent it propagates to.
        if (mouse->button() == Qt::LeftButton)
        {
            const int panel = headerPanelAt(widget, mouse->position().toPoint());
            if (panel >= 0)
            {
                m_pressPanel = panel;
                m_pressGlobal = global;
            }
        }
        return false;
    case QEvent::MouseButtonRelease:
        m_pressPanel = -1;
        return false;
    case QEvent::MouseMove:
        if (m_pressPanel >= 0)
        {
            if (!(mouse->buttons() & Qt::LeftButton))
            {
                m_pressPanel = -1;
                return false;
            }
            if ((global - m_pressGlobal).manhattanLength() < QApplication::startDragDistance())
                return false;
            m_dragPanel = m_pressPanel;
            m_pressPanel = -1;
            if (m_dragPanel == RoomChat && m_roomChatInRoom)
            {
                // The room chat by its header in the room: as its tab would.
                m_dragTab = RoomChat;
                m_dragSource = RoomChat;
                m_dragChatPage = hostedRoomChat();
            }
            beginDrag(global);
            return true;
        }
        // An open hand over the parts of a header that drag.
        if (mouse->buttons() == Qt::NoButton && widget == QApplication::widgetAt(global))
        {
            setHover(headerPanelAt(widget, mouse->position().toPoint()) >= 0 ? widget : nullptr);
        }
        return false;
    default:
        return false;
    }
}

void PanelLayout::setHover(QWidget* widget)
{
    if (widget == m_hover)
        return;
    if (m_hover && m_hoverSetCursor)
        m_hover->unsetCursor();
    m_hover = widget;
    m_hoverSetCursor = false;
    if (widget && !widget->testAttribute(Qt::WA_SetCursor))
    {
        widget->setCursor(Qt::OpenHandCursor);
        m_hoverSetCursor = true;
    }
}

void PanelLayout::beginDrag(const QPoint& globalPos)
{
    captureSizes(m_root.get());
    m_dragRoomNeed = m_dragPanel == RoomPanel ? roomNeed() : QSize();
    m_dragActive = true;
    m_target = Target();
    setHover(nullptr);
    QApplication::setOverrideCursor(Qt::ClosedHandCursor);
    m_overlay->setGeometry(rect());
    m_overlay->raise();
    m_overlay->show();
    moveDrag(globalPos);
}

void PanelLayout::moveDrag(const QPoint& globalPos)
{
    if (!m_dragActive)
        return;
    const QPoint pos = mapFromGlobal(globalPos);
    const bool browse = m_dragPanel == Live || m_dragPanel == Rooms;
    // A popped-out room may overlap the lobby or be on another monitor. Hit-test
    // its own window first and paint the drop preview in that window's coordinates.
    QWidget* popout = m_roomChatArea ? m_roomChatArea->window() : nullptr;
    const bool overPopout = popout && popout != window() && m_roomChatArea->isVisible() &&
                            popout->rect().contains(popout->mapFromGlobal(globalPos)) &&
                            QApplication::topLevelAt(globalPos) == popout;
    if (overPopout)
    {
        const QRect area(m_roomChatArea->mapTo(popout, QPoint()), m_roomChatArea->size());
        m_target = draggingRoomChat() ? roomChatTarget(area, popout->mapFromGlobal(globalPos)) : Target();
    }
    else
        m_target = browse ? browseTargetAt(pos) : targetAt(pos);
    const bool allowed = m_target.kind != Target::Kind::None;
    QApplication::changeOverrideCursor(allowed ? Qt::ClosedHandCursor : Qt::ForbiddenCursor);

    PanelDropOverlay::Scene scene;
    const auto* group = m_dragSource >= ServerChat ? findLeaf(m_root.get(), m_dragSource) : nullptr;
    const bool fromRoom = m_dragSource == RoomChat && m_roomChatInRoom;
    if (m_dragSource < 0 || m_dragPanel == Chat || (group && group->tabs.size() == 1) || fromRoom)
        scene.source = panelRect(m_dragPanel);
    scene.label = m_dragTabLabel.isEmpty() ? panelTitle(m_dragPanel) : m_dragTabLabel;
    scene.indicator = m_target.indicator;
    scene.outline = m_target.outline;
    scene.cursor = pos;
    scene.allowed = allowed;
    if (allowed && m_target.zone == Zone::Center && m_target.kind != Target::Kind::Merge &&
        m_target.kind != Target::Kind::Over)
        scene.sourceLabel = panelTitle(m_target.panel);
    if (overPopout)
    {
        if (!m_popoutOverlay)
            m_popoutOverlay = new PanelDropOverlay(popout);
        m_popoutOverlay->setDocked(m_docked);
        m_popoutOverlay->setGeometry(popout->rect());
        m_popoutOverlay->raise();
        scene.cursor = popout->mapFromGlobal(globalPos);
        scene.source = QRect();
        m_popoutOverlay->setScene(scene);
        m_popoutOverlay->show();
        m_overlay->setScene(PanelDropOverlay::Scene());
    }
    else
    {
        if (m_popoutOverlay)
            m_popoutOverlay->hide();
        m_overlay->setScene(scene);
    }
}

void PanelLayout::endDrag(const QPoint& globalPos, bool drop)
{
    if (!m_dragActive)
        return;
    if (drop)
        moveDrag(globalPos);
    const Target target = m_target;
    const int panel = m_dragPanel;
    const int source = std::exchange(m_dragSource, -1);
    const int tab = std::exchange(m_dragTab, -1);
    const auto page = m_dragChatPage;
    m_dragChatPage.clear();
    m_dragTabLabel.clear();
    m_dragActive = false;
    m_dragPanel = -1;
    m_target = Target();
    QApplication::restoreOverrideCursor();
    m_overlay->hide();
    if (m_popoutOverlay)
        m_popoutOverlay->hide();
    m_overlay->setScene(PanelDropOverlay::Scene());
    if (!drop || target.kind == Target::Kind::None)
        return;

    // After the release has been delivered: the widget that took it moves.
    QTimer::singleShot(0, this, [this, target, panel, source, tab, page]() {
        // The room, stream or private conversation could have closed mid-drag.
        if ((panel == Stage || panel == RoomPanel) &&
            (!m_roomHeader || !m_roomHeader->isVisible() || !isAncestorOf(m_roomHeader)))
            return;
        const bool fromRoom = source == RoomChat && m_roomChatInRoom;
        if (source >= 0 && (!page || !page->isVisible() ||
            !(fromRoom ? m_roomChatArea && m_roomChatArea->isAncestorOf(page) : isAncestorOf(page))))
            return;
        if (source >= 0 && panel >= ServerChat && chatSourceOf(panel) != source)
            return;
        if (target.kind == Target::Kind::Room)
        {
            // The room chat into the room, from wherever it was: by its tab, or
            // by the header of a panel of its own.
            if (tab == RoomChat || (source < 0 && panel == RoomChat))
                putRoomChatInRoom(target.zone);
            return;
        }
        if (target.kind == Target::Kind::Over)
        {
            setRoomApart(false);
            return;
        }
        if (target.kind == Target::Kind::Merge)
        {
            if (target.panel == source || panelRect(target.panel).isEmpty())
                return;
            if (target.panel == Chat)
            {
                mergeChat(panel - ServerChat);
                return;
            }
            if (!holds(m_root.get(), target.panel))
                return;
            if (panel == Chat)
            {
                // Moving the final main tab carries the main bar with it.
                swapLeaves(m_root.get(), Chat, target.panel);
                takeLeaf(m_root, target.panel, spacingFor(m_docked));
            }
            else
            {
                if (fromRoom)
                    releaseRoomChat();
                takeChat(m_root, panel, spacingFor(m_docked));
                findLeaf(m_root.get(), target.panel)->tabs.append(panel);
            }
            rebuild();
            finishChange();
            return;
        }
        if (target.kind == Target::Kind::Browse)
        {
            bool stacked = false;
            bool roomsFirst = false;
            const int saved = m_dragPanel;
            m_dragPanel = panel;
            const bool changes = browseChangeFor(target, &stacked, &roomsFirst);
            m_dragPanel = saved;
            if (!changes)
                return;
            m_roomsFirst[stacked ? 1 : 0] = roomsFirst;
            if (stacked != browseStacked())
                setBrowseStacked(stacked);
            else
                applyBrowseOrder();
        }
        else
        {
            const int saved = m_dragPanel;
            const int savedSource = m_dragSource;
            m_dragSource = source;
            m_dragPanel = panel;
            NodePtr next = arrangementFor(target);
            m_dragPanel = saved;
            m_dragSource = savedSource;
            if (!next)
                return;
            if (fromRoom)
                releaseRoomChat();
            if (panel == RoomPanel)
                m_roomOver = false;
            m_root = std::move(next);
            rebuild();
        }
        finishChange();
    });
}

PanelLayout::Target PanelLayout::roomChatTarget(const QRect& area, const QPoint& pos) const
{
    if (!area.contains(pos))
        return Target();
    Target room;
    room.kind = Target::Kind::Room;
    room.panel = Stage;
    room.zone = zoneIn(area, pos, false);
    if (m_roomChatInRoom && room.zone == m_roomChatSide)
        return Target();
    const bool beside = across(room.zone);
    const QSize extent = RoomWindow::kDefaultChatExtent;
    const int size = beside ? std::min(extent.width(), area.width() / 2) : std::min(extent.height(), area.height() / 2);
    room.outline = area;
    room.indicator = sideOf(area, room.zone, size, 0);
    return room;
}

std::unique_ptr<PanelLayout::Node> PanelLayout::arrangementFor(const Target& target) const
{
    if (!m_root || m_dragPanel < 0 || target.kind == Target::Kind::None || target.kind == Target::Kind::Browse ||
        target.kind == Target::Kind::Room || target.kind == Target::Kind::Merge)
        return nullptr;
    NodePtr tree = clone(m_root.get());
    const Spacing& spacing = spacingFor(m_docked);
    if (target.kind == Target::Kind::Panel && target.zone == Zone::Center)
    {
        swapLeaves(tree.get(), m_dragPanel, target.panel);
    }
    else
    {
        // The room chat in the room comes out of it, a panel of its own; so
        // does the room from over the lists.
        const bool fromRoom = m_dragPanel == RoomChat && m_roomChatInRoom;
        const bool roomOut = m_dragPanel == RoomPanel && !holds(tree.get(), RoomPanel);
        NodePtr moving = fromRoom ? makeLeaf(RoomChat) : roomOut ? makeLeaf(RoomPanel)
            : m_dragSource >= 0 && m_dragPanel >= ServerChat ? takeChat(tree, m_dragPanel, spacing)
                                                              : takeLeaf(tree, m_dragPanel, spacing);
        if (!moving)
            return nullptr;
        if (target.kind == Target::Kind::Panel && !holds(tree.get(), target.panel))
            return nullptr;
        const QSize room = m_dragActive ? m_dragRoomNeed : roomNeed();
        if (target.kind == Target::Kind::Edge)
            insertAtEdge(tree, std::move(moving), target.zone, size(), stageNeed(), room, spacing);
        else
            insertBeside(tree, target.panel, std::move(moving), target.zone, stageNeed(), room, spacing);
    }
    if (!(m_dragPanel == RoomPanel && m_roomOver) && shape(tree.get()) == shape(m_root.get()))
        return nullptr;
    return tree;
}

// Prefer enough space for the room controls when arranging the side panels.
QSize PanelLayout::stageNeed() const
{
    const Spacing& spacing = spacingFor(m_docked);
    return QSize(620 + spacing.outer, 470 + spacing.outer);
}

bool PanelLayout::browseChangeFor(const Target& target, bool* stacked, bool* roomsFirst) const
{
    const bool nowStacked = browseStacked();
    if (target.zone == Zone::Center)
    {
        *stacked = nowStacked;
        *roomsFirst = !m_roomsFirst[nowStacked ? 1 : 0];
    }
    else
    {
        *stacked = !across(target.zone);
        *roomsFirst = (m_dragPanel == Rooms) == leading(target.zone);
    }
    return *stacked != nowStacked || *roomsFirst != m_roomsFirst[nowStacked ? 1 : 0];
}

PanelLayout::Target PanelLayout::targetAt(const QPoint& pos) const
{
    const QRect host = rect();
    if (!host.contains(pos))
        return Target();
    const Spacing& spacing = spacingFor(m_docked);

    // A tab strip can be flush against the edge of a docked layout.
    // Returning a tab there takes precedence over a full-width split.
    const bool tabDrag = m_dragSource >= 0;
    QList<int> panels = { Stage, Players, Chat };
    if (roomApart())
        panels.append(RoomPanel);
    panels.append(m_chatPanels.keys());
    // The room chat in the room is part of the room here: the stage.
    if (m_roomChatInRoom)
        panels.removeAll(int(RoomChat));
    // Only the main-window chat groups accept tabs. Never merge other
    // conversations into a standalone Room tab or its in-room card.
    const auto acceptsTab = [this](int panel) {
        return panel == Chat || (panel >= ServerChat && !m_chatGroups.value(panel - ServerChat).contains(RoomChat - ServerChat));
    };
    if (tabDrag)
    {
        for (int panel : panels)
        {
            if (!acceptsTab(panel))
                continue;
            const QRect area = panelRect(panel);
            if (!area.contains(pos))
                continue;
            const QRect header = headerRect(panelWidget(panel)).translated(area.topLeft());
            if (header.contains(pos))
                return panel == m_dragSource ? Target() : Target{ Target::Kind::Merge, panel, Zone::Center, header, area };
        }
    }

    // Along a whole edge of the window, when that's somewhere new.
    const int left = pos.x() - host.left(), right = host.right() - pos.x();
    const int top = pos.y() - host.top(), bottom = host.bottom() - pos.y();
    const int nearest = std::min({ left, right, top, bottom });
    if (nearest < kEdgeBand)
    {
        Target edge;
        edge.kind = Target::Kind::Edge;
        edge.zone = nearest == left ? Zone::Left : nearest == right ? Zone::Right : nearest == top ? Zone::Top : Zone::Bottom;
        if (NodePtr next = arrangementFor(edge))
        {
            const QRect inner = host.adjusted(spacing.outer, spacing.outer, -spacing.outer, -spacing.outer);
            edge.indicator = sideOf(inner, edge.zone, std::max(1, sizeAfter(next.get(), m_dragPanel) - spacing.outer),
                                    spacing.sideGap);
            return edge;
        }
    }

    if (draggingRoomChat() && m_roomChatArea && m_roomChatArea->isVisible() && isAncestorOf(m_roomChatArea))
    {
        const QRect area(m_roomChatArea->mapTo(this, QPoint()), m_roomChatArea->size());
        if (area.adjusted(kRoomSideBand, 0, -kRoomSideBand, 0).contains(pos))
            return roomChatTarget(area, pos);
    }

    for (int panel : panels)
    {
        if (!panelBox(panel).contains(pos))
            continue;
        Target target;
        target.kind = Target::Kind::Panel;
        target.panel = panel;
        target.outline = panelRect(panel);
        const bool newPanel = tabDrag && m_dragPanel != Chat &&
            (m_dragSource == Chat || m_chatGroups.value(m_dragSource - ServerChat).size() > 1);
        if (panel == m_dragPanel)
        {
            if (!newPanel)
                return Target();
            // The second tab will identify this panel once the first leaves.
            target.panel = ServerChat + m_chatGroups.value(panel - ServerChat).at(1);
        }
        // Drop onto the middle of another chat to combine the tabs.
        if (tabDrag && panel >= ServerChat && panel != m_dragSource && !acceptsTab(panel) &&
            zoneIn(target.outline, pos, true) == Zone::Center)
            return Target();
        const bool canMerge = tabDrag && acceptsTab(panel) && panel != m_dragSource;
        bool middle = canMerge || (panel != Stage && !newPanel);
        // The room: on the lists' middle, back over them (over them already,
        // nothing); on another panel's, the two swap once it's a panel.
        const bool roomDrag = m_dragPanel == RoomPanel;
        if (roomDrag)
            middle = panel == Stage || roomApart();
        target.zone = zoneIn(target.outline, pos, middle);
        if (roomDrag && panel == Stage && target.zone == Zone::Center)
        {
            if (!roomApart())
                return Target();
            target.kind = Target::Kind::Over;
            target.indicator = target.outline;
            return target;
        }
        if (canMerge && target.zone == Zone::Center)
        {
            target.kind = Target::Kind::Merge;
            target.zone = Zone::Center;
            target.indicator = target.outline;
            return target;
        }
        const NodePtr next = arrangementFor(target);
        if (!next)
            return Target();
        if (target.zone == Zone::Center)
            target.indicator = target.outline;
        else if (panel == Stage || panel == RoomPanel)
            target.indicator = sideOf(target.outline, target.zone,
                                      std::max(1, sizeAfter(next.get(), m_dragPanel)), spacing.sideGap);
        else
            target.indicator = sideOf(target.outline, target.zone, 0, spacing.sideGap);
        return target;
    }
    // On a divider: keep showing what was there.
    return m_target;
}

PanelLayout::Target PanelLayout::browseTargetAt(const QPoint& pos) const
{
    const int other = m_dragPanel == Live ? Rooms : Live;
    const QRect otherRect = panelRect(other);
    const QRect both = panelRect(Live) | panelRect(Rooms);
    // Half the gap between them, or about what a docked divider grabs.
    const int slack = m_docked ? kDockedSlack : 6;
    if (otherRect.isEmpty() || !both.adjusted(-slack, -slack, slack, slack).contains(pos))
        return Target();
    if (!otherRect.adjusted(-slack, -slack, slack, slack).contains(pos))
        return panelRect(m_dragPanel).contains(pos) ? Target() : m_target;

    Target target;
    target.kind = Target::Kind::Browse;
    target.panel = other;
    target.zone = zoneIn(otherRect, pos, true);
    target.outline = otherRect;
    bool stacked = false;
    bool roomsFirst = false;
    if (!browseChangeFor(target, &stacked, &roomsFirst))
        return Target();
    target.indicator = target.zone == Zone::Center ? otherRect : sideOf(both, target.zone, 0, spacingFor(m_docked).sideGap);
    return target;
}

// ── Events ───────────────────────────────────────────────────────────

void PanelLayout::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    m_overlay->setGeometry(rect());
}

void PanelLayout::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    // Headers are found from every press in the window, so the filter only
    // runs while the lobby is on screen.
    if (!m_filtering)
    {
        qApp->installEventFilter(this);
        m_filtering = true;
    }
    refreshVisibility();
}

void PanelLayout::hideEvent(QHideEvent* event)
{
    QWidget::hideEvent(event);
    if (m_dragActive)
        endDrag(QPoint(), false);
    m_pressPanel = -1;
    setHover(nullptr);
    if (m_filtering)
    {
        qApp->removeEventFilter(this);
        m_filtering = false;
    }
}

#endif // NETPLAY
