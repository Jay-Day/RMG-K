#ifndef LOBBYBROWSEPANELS_HPP
#define LOBBYBROWSEPANELS_HPP

#ifdef NETPLAY

#include "LobbyWidgets.hpp"

#include <QHash>
#include <QList>
#include <QPoint>

class QGridLayout;
class QLabel;
class QLineEdit;
class QScrollArea;
class QVBoxLayout;

namespace UserInterface
{
namespace Dialog
{

ToggleSwitch* makeListViewSwitch(QWidget* parent);

// In priority order. Smash puts the roster first, even when it's the only tag.
struct BrowseGameSettings
{
    struct Tag
    {
        QString text;
        StatusTag::Kind color;
        QString icon;
    };
    QList<Tag> tags;
    bool hasRoster = false;
    // Codes or patches that don't come with RMG-K: a wrench beside the name.
    bool modded = false;
    QString tip;
};

// What one running match looks like to this client. The dialog fills these in
// from the room list; the gallery only draws them and reports clicks.
struct LiveMatchView
{
    struct Player
    {
        QString name;
        QString country;    // empty when anonymous or unknown
        QString connection; // "wifi", "lan", ... or empty when unknown
    };

    quint64 roomId = 0;
    quint64 matchId = 0;      // 0 unless a live replay is streaming
    QString game;
    QString roomName;
    QString host;
    QString coverPath;
    qint64 startedAtMs = 0;
    int viewers = 0;
    int openSeats = 0;        // seats a late joiner may take
    int seatsNeeded = 1;      // seats this client's players take together
    bool hasRom = true;
    bool sameGame = false;    // matches the game selected in the picker
    bool watching = false;    // this client is watching this match
    bool watchingInWindow = false; // ...in a viewer window of its own
    bool watchingOther = false; // the main window is watching a different one
    bool inRoom = false;      // this client is seated in a room
    bool canSwitchRooms = false;
    bool mine = false;        // playing or joining this match
    QList<Player> players;
    BrowseGameSettings settings;
};

// What one joinable room looks like to this client.
struct RoomRowView
{
    quint64 roomId = 0;
    quint64 hostId = 0;
    QString name;
    QString host;
    QString hostCountry;
    QString game;
    int players = 0;
    int maxPlayers = 0;
    int pingMs = -1;
    bool pingMeasured = false;
    bool hasPassword = false;
    bool inGame = false;
    bool otherBuild = false;  // in game on another RMG-K build: joining waits for the next match
    bool mine = false;
    bool hasRom = true;
    bool sameGame = false;
    int seatsNeeded = 1;      // seats this client's players take together
    bool anyWifi = false;     // someone seated is on Wi-Fi
    // Who the room takes (0 / false: anyone), and whether this PC is one of them.
    int maxPing = 0;
    bool wiredOnly = false;
    enum class Refusal { None, WiredOnly, PingTooHigh };
    Refusal refusal = Refusal::None;
    bool measuring = false;   // joining waits on a ping check to the host
    BrowseGameSettings settings;
};

// What Watch does, everywhere a match can be watched from (its button, a
// double-click, the match's and a player's menus): true opens the live replay
// in a viewer window of its own, and the menus offer "Watch in Main Window".
// false is the earlier way round: Watch plays in the main window, with a second
// button and "Watch in New Window" for a window of its own.
inline constexpr bool kWatchOpensViewerWindow = true;

class LiveMatchBase;
class LiveMatchRow;
class FeaturedMatch;

// The Live list: every running match as a compact row, biggest audience first,
// with the most watched one featured above it when there's room. A row opens
// for the details. Rows are updated in place, so the list keeps its scroll
// position as matches come and go.
class LiveGallery : public LobbyCard
{
    Q_OBJECT

public:
    explicit LiveGallery(QWidget* parent = nullptr);

    void setMatches(const QList<LiveMatchView>& matches);
    void setThisGameAvailable(bool available);
    void setOffline(bool offline);
    // Ticks the durations. The room list only refreshes on events.
    void updateDurations();
    // Compact rows without a featured match. The chevron opens the full row.
    void setMinimal(bool minimal);

signals:
    void watchRequested(quint64 roomId);
    // Watch in a viewer window of its own (the button beside Watch, the
    // menu, Ctrl+double-click or a middle click).
    void watchInWindowRequested(quint64 roomId);
    void stopWatchingRequested(quint64 roomId);
    void joinRequested(quint64 roomId);
    void contextMenuRequested(quint64 roomId, const QPoint& globalPos);
    // A right-click on a player's name.
    void playerMenuRequested(const QString& name, const QPoint& globalPos);
    void filterOptionsChanged();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;

private:
    enum class Sort { MostWatched, Newest, Longest };

    bool wideEnoughToFeature() const;
    void showFilterMenu();
    void fitHeader();
    void rebuild();
    void setExpandedRoom(quint64 roomId);
    // Shows the note under a list short enough to leave room for it.
    QList<LiveMatchView> visibleMatches() const;
    void connectMatch(LiveMatchBase* match);

    QList<LiveMatchView> m_matches;
    QList<quint64> m_order;
    QHash<quint64, LiveMatchRow*> m_rows;
    FeaturedMatch* m_featured = nullptr;
    QWidget* m_featuredHolder = nullptr;
    quint64 m_featuredRoomId = 0;
    quint64 m_expandedRoomId = 0;
    bool m_builtWide = false;
    bool m_thisGameOnly = false;
    bool m_thisGameAvailable = false;
    Sort m_sort = Sort::MostWatched;
    bool m_offline = false;
    bool m_minimal = false;

    QLabel* m_countLabel = nullptr;
    IconButton* m_filterButton = nullptr;
    ToggleSwitch* m_compactButton = nullptr;
    QLineEdit* m_searchEdit = nullptr;
    QScrollArea* m_scroll = nullptr;
    QWidget* m_list = nullptr;
    QVBoxLayout* m_listLayout = nullptr;
    QWidget* m_note = nullptr;
    QLabel* m_noteTitle = nullptr;
    QLabel* m_noteBody = nullptr;
};

class RoomRow;

// The open rooms, in full or compact rows.
class RoomsColumn : public LobbyCard
{
    Q_OBJECT

public:
    explicit RoomsColumn(QWidget* parent = nullptr);

    void setRooms(const QList<RoomRowView>& rooms);
    void setRoomAlongside(bool alongside);
    void setThisGameAvailable(bool available);
    void setOffline(bool offline);
    // All compact rows wrap together. The chevron opens one full row.
    void setMinimal(bool minimal);

signals:
    void joinRequested(quint64 roomId);
    void returnRequested();
    void contextMenuRequested(quint64 roomId, const QPoint& globalPos);
    // A right-click on a host's name in a row.
    void playerMenuRequested(const QString& name, const QPoint& globalPos);

protected:
    void resizeEvent(QResizeEvent* event) override;

private:
    // The saved numbers are kept: Default (0) was "this game first", which is now
    // m_thisGameFirst over any of the others.
    enum class Sort { Default, Ping, Players, Name };

    void fitHeader();
    void rebuild();
    void showFilterMenu();
    void selectRow(quint64 roomId);
    bool filtering() const;
    void saveFilters() const;

    QList<RoomRowView> m_rooms;
    QHash<quint64, RoomRow*> m_rows;
    quint64 m_selectedRoomId = 0;
    quint64 m_expandedRoomId = 0; // the minimal list's open row
    bool m_roomAlongside = false;
    bool m_minimal = false;
    bool m_thisGameOnly = false;
    bool m_thisGameAvailable = false;
    bool m_offline = false;
    Sort m_sort = Sort::Ping;
    // The selected game's rooms above every other game's, each part in m_sort order.
    bool m_thisGameFirst = true;
    // The filters, kept between sessions. m_maxPing 0 shows every ping.
    bool m_inLibraryOnly = false;
    bool m_hideFull = false;
    bool m_hidePassword = false;
    bool m_hideWifi = false;
    int m_maxPing = 0;

    QLabel* m_countLabel = nullptr;
    QLabel* m_title = nullptr;
    IconButton* m_filterButton = nullptr;
    ToggleSwitch* m_compactButton = nullptr;
    QLineEdit* m_searchEdit = nullptr;
    QScrollArea* m_scroll = nullptr;
    QWidget* m_list = nullptr;
    QVBoxLayout* m_listLayout = nullptr;
    QWidget* m_note = nullptr;
    QLabel* m_noteTitle = nullptr;
    QLabel* m_noteBody = nullptr;
};

} // namespace Dialog
} // namespace UserInterface

#endif // NETPLAY
#endif // LOBBYBROWSEPANELS_HPP
