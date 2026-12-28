/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 3.
 *
 * The lobby uses LobbyTheme and custom panels from LobbyWidgets and
 * LobbyBrowsePanels. The room browser and the current room share a stage.
 * Both keep their action bar on the same edge, outside the scrolling area.
 * A popped-out room leaves the browser available in the main window.
 */
#ifdef NETPLAY

#include "RollbackLobbyDialog.hpp"
#include "CustomContentDialog.hpp"
#include "LobbyBrowsePanels.hpp"
#include "LobbyConnectDialog.hpp"
#include "LobbyTheme.hpp"
#include "LobbyWidgets.hpp"
#include "CreateRoomDialog.hpp"
#include "LagStatsDialog.hpp"
#include "LobbyRegions.hpp"
#include "LobbyPrivateChats.hpp"
#include "LobbyPanelLayout.hpp"
#include "LobbyRoomWindow.hpp"
#include "LobbySocialDialogs.hpp"
#include "LobbySocialWidgets.hpp"
#include "NetplaySaveDialogs.hpp"
#include "GameSettingsDialog.hpp"
#include "LobbyWatchTracker.hpp"
#include "UserInterface/StreamViewer/StreamViewerHost.hpp"
#include "UserInterface/AppTheme.hpp"
#include "StageListDialog.hpp"
#include "UserInterface/Dialog/UnifiedInputDialog.hpp"
#include "UserInterface/Widget/RomBrowser/RomLibrary.hpp"

#include <RMG-Core/Callback.hpp>
#include <RMG-Core/Cheats.hpp>
#include <RMG-Core/Emulation.hpp>
#include <RMG-Core/Volume.hpp>
#include <RMG-Core/Directories.hpp>
#include <RMG-Core/Error.hpp>
#include <RMG-Core/Settings.hpp>
#include <RMG-Core/Plugins.hpp>
#include <RMG-Core/Kaillera.hpp>
#include <RMG-Core/NetplaySave.hpp>
#include <RMG-Core/NetplayControllers.hpp>
#include <RMG-Core/GameOptions.hpp>
#include <RMG-Core/GameFixes.hpp>
#include <RMG-Core/Version.hpp>
#include <RMG-Core/rmgk_gekko.hpp> // request_disconnect_player (instant peer drop)
#include <RMG-Core/rmgk_matchreport.hpp>

#include "n02_client.h" // setRecordingStreamSink (broadcast tee)

#include <QRegularExpression>
#include <QRegularExpressionValidator>
#include <QKeyEvent>
#include <QSignalBlocker>

#include <QApplication>
#include <QCoreApplication>
#include <QAbstractItemView>
#include <QAction>
#include <QCursor>
#include <QStyle>
#include <QPalette>
#include <QStyledItemDelegate>
#include <QStyleOptionComboBox>
#include <QPainter>
#include <QPainterPath>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QSplitter>
#include <QStackedWidget>
#include <QTabBar>
#include <QTreeWidget>
#include <QTextDocument>
#include <QLineEdit>
#include <QJsonArray>
#include <QPushButton>
#include <QLabel>
#include <QLinearGradient>
#include <QFrame>
#include <QComboBox>
#include <QListView>
#include <QScreen>
#include <QSortFilterProxyModel>
#include <QStandardItemModel>
#include <QCheckBox>
#include <QActionGroup>
#include <QButtonGroup>
#include <QScopedValueRollback>
#include <QSettings>
#include <QMessageBox>
#include <QInputDialog>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QSignalBlocker>
#include <QShowEvent>
#include <QCloseEvent>
#include <QMouseEvent>
#include <QGraphicsDropShadowEffect>
#include <QPixmap>
#include <QTimer>
#include <QFont>
#include <QUrl>
#include <QDebug>
#include <QVariant>
#include <QIcon>
#include <QFile>
#include <QFileInfo>
#include <QFontMetrics>
#include <QLocale>
#include <QMenu>
#include <QElapsedTimer>
#include <QWindow>
#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <limits>
#include <memory>
#include <utility>
#include <vector>
#include <cstdio>
#include <cstring>

using namespace UserInterface::Dialog;
using LobbyTheme::Role;
using LobbyTheme::Tokens;

// Recording globals live in the n02 static library (exported from RMG-Core).
// Declared at global scope on purpose: a block-scope `extern` inside a
// RollbackLobbyDialog member binds to a phantom UserInterface::Dialog::<name>
// and fails to link, so these mirror p2p_core.cpp's file-scope declarations.
extern bool n02_kaillera_recording_enabled;
extern char recording_player_names[4][32];

namespace {
// Auto input-delay buckets by ping, migrated from the P2P rollback tab.
// Ping < 0 (unknown) falls back to the default. Automatic selection remains at
// least one frame; zero delay is an explicit low-latency choice.
int autoFrameDelayForPing(int ping)
{
    if (ping < 0)    return 2;   // default when ping is unknown
    if (ping <= 50)  return 1;
    if (ping <= 100) return 2;
    if (ping <= 150) return 3;
    if (ping <= 220) return 4;
    return 5;
}

// The host-controlled room prediction defaults to the earlier configurable
// lobby behavior and Slippi's traditional default.
constexpr int kDefaultPredictionWindow = 7;

} // namespace

// ──────────────────────────────────────────────────────────────────────
// Standardized sizes — keep all paddings/heights/font deltas going through
// these so the dialog visually balances and any future tweak only happens
// in one place.
// ──────────────────────────────────────────────────────────────────────
namespace
{
    const char* const CHANNEL_LOBBY = "lobby";
    const char* const CHANNEL_ROOM  = "room";
    // Viewers of one live replay; the server never relays it to the players.
    const char* const CHANNEL_SPECTATE = "spectate";
    // Lines a stream's spectator chat keeps while another's is on screen.
    constexpr int kSpectateChatKeep = 500;

    // How often a running match is looked at. While a notice over the game
    // shows, that's every frame, so it's gone as soon as the game goes on.
    constexpr int kMatchWatchMs = 250;
    constexpr int kMatchWatchNoticeMs = 16;

    constexpr int MARGIN_STAGE       = 14;  // around the stage and the sidebar

    constexpr int MARQUEE_HEIGHT     = 52;
    constexpr int LAUNCHER_HEIGHT    = 36;
    constexpr int ROOM_BAR_HEIGHT    = 48;
    constexpr int ROOM_ACTION_GAP    = 8;
    constexpr int PICKER_MIN_WIDTH   = 120;
    // The header ticket's words at most: a long room or game name elides
    // there rather than widening the centered group.
    constexpr int TICKET_WORDS_MAX   = 320;

    bool isDarkTheme()
    {
        return LobbyTheme::isDark();
    }

    // A split requested with only one tab waits for a second. Once placed,
    // channels and dividers are saved as part of the overall panel layout.
    const char* const kChatSplitSetting = "RollbackLobby/ChatSplit";
    const char* const kChatSplitBesideSetting = "RollbackLobby/ChatSplitBeside";
    const char* const kChatSplitSizesSettings[] = { "RollbackLobby/ChatSplitSizes", "RollbackLobby/ChatSplitBesideSizes" };
    const char* const kChatTabOrderSetting = "RollbackLobby/ChatTabOrder";
    const char* const kChatTabNames[] = { "lobby", "room", "spectators" }; // in it, by ChatTab
    const char* const kRoomListSetting = "RollbackLobby/RoomList"; // the room in list view, not card view
    const char* const kBrowseLayoutSetting = "RollbackLobby/BrowseLayout";
    // Cards or Docked: "cards" or "docked". Absent (never picked) is Docked;
    // builds before Docked was the default read anything but "docked" as Cards.
    const char* const kPanelStyleSetting = "RollbackLobby/PanelStyle";
    // The room chat's width beside the seats and its height above or below
    // them, as "300,200". Where it is goes with the panel layout.
    const char* const kRoomChatSizeSetting = "RollbackLobby/RoomChatSize";
    // Where the room's controls and the launcher went before the launcher
    // moved to the app header for good, and how the room's controls were laid
    // out before they had one layout. Removed on sight.
    const char* const kRetiredRoomBarSettings[] = { "RollbackLobby/RoomBarPosition", "RollbackLobby/RoomBarAtTop",
                                                    "Lobby/RoomControls" };

    // Follows the pointer for a seat drag, installed on the application so it
    // sees every mouse event: a room update can hide the handle that took the
    // press, and the release then lands somewhere else.
    class SeatDragTracker : public QObject
    {
    public:
        SeatDragTracker(std::function<void(const QPoint&)> moved, std::function<void(const QPoint&, bool)> ended,
                        QObject* parent)
            : QObject(parent), m_moved(std::move(moved)), m_ended(std::move(ended))
        {
        }

    protected:
        bool eventFilter(QObject* watched, QEvent* event) override
        {
            if (event->type() == QEvent::ApplicationDeactivate)
            {
                m_ended(QPoint(), false);
                return false;
            }
            if (!watched->isWidgetType())
                return false;
            switch (event->type())
            {
            case QEvent::MouseMove:
                m_moved(static_cast<QMouseEvent*>(event)->globalPosition().toPoint());
                return true;
            case QEvent::MouseButtonRelease:
                m_ended(static_cast<QMouseEvent*>(event)->globalPosition().toPoint(), true);
                return true;
            case QEvent::MouseButtonPress:
            case QEvent::MouseButtonDblClick:
                return true;
            case QEvent::KeyPress:
                if (static_cast<QKeyEvent*>(event)->key() == Qt::Key_Escape)
                {
                    m_ended(QPoint(), false);
                    return true;
                }
                return false;
            default:
                return false;
            }
        }

    private:
        std::function<void(const QPoint&)> m_moved;
        std::function<void(const QPoint&, bool)> m_ended;
    };

    QString formatMatchDuration(qint64 startedAtMs)
    {
        if (startedAtMs <= 0)
            return QStringLiteral("—");

        const qint64 elapsedMs = QDateTime::currentMSecsSinceEpoch() - startedAtMs;
        const qint64 totalSecs = elapsedMs > 0 ? elapsedMs / 1000 : 0;
        const qint64 h = totalSecs / 3600;
        const qint64 m = (totalSecs % 3600) / 60;
        const qint64 s = totalSecs % 60;
        if (h > 0)
            return QString("%1:%2:%3").arg(h).arg(m, 2, 10, QChar('0')).arg(s, 2, 10, QChar('0'));
        return QString("%1:%2").arg(m).arg(s, 2, 10, QChar('0'));
    }

    // Wi-Fi, or anything else wireless, as far as a room's limits go.
    bool isWireless(const QString& connection)
    {
        return connection == QLatin1String("wifi") || connection == QLatin1String("cellular");
    }

    bool liveReplayPreference()
    {
        QSettings settings("RMG-K", "n02");
        return settings.value("RollbackLobby/LiveReplayEnabled", true).toBool();
    }

    // Color for a presence/room state string (the values stateGlyph maps).
    QString stateHex(const QString& state, bool /*dark*/)
    {
        const Tokens& t = LobbyTheme::tokens();
        if (state == "idle")                                return t.ok.name();
        // A room between matches: news, not a go-ahead.
        if (state == "waiting")                             return t.stateWaiting.name();
        if (state == "hosting" || state == "in_room")       return t.stateRoom.name();
        if (state == "searching" || state == "starting" ||
            state == "connecting")                          return t.warn.name();
        if (state == "playing" || state == "in_game")       return t.live.name();
        if (state == "spectating")                          return t.stateWatch.name();
        return t.muted.name();
    }

    // Roles backing the painted players list (see PlayersItemDelegate).
    // Qt::UserRole itself carries the user id.
    constexpr int kGroupRole          = Qt::UserRole + 1; // this row heads a group
    constexpr int kGroupCountRole     = Qt::UserRole + 2;
    constexpr int kSelfRole           = Qt::UserRole + 3;
    constexpr int kStateRole          = Qt::UserRole + 4;
    constexpr int kCountryRole        = Qt::UserRole + 5;
    constexpr int kPingMsRole         = Qt::UserRole + 6; // int; -1 = unknown
    constexpr int kPingEstimateRole   = Qt::UserRole + 7; // value is a region estimate
    constexpr int kConnectionTypeRole = Qt::UserRole + 8; // "wifi", "lan", ...
    constexpr int kSocialRole         = Qt::UserRole + 9; // can be challenged and messaged
    constexpr int kRegionRole         = Qt::UserRole + 10; // the lobby's region bucket
    constexpr int kNoChallengesRole   = Qt::UserRole + 11; // their PC turned challenges off
    constexpr int kNoMessagesRole     = Qt::UserRole + 12; // we can't write to them right now

    QString countryTooltip(const QString& country)
    {
        if (country.isEmpty())
            return QString();
        const QLocale::Territory territory = QLocale::codeToTerritory(country);
        const QString countryName = territory != QLocale::AnyTerritory
            ? QLocale::territoryToString(territory)
            : country;
        return countryName;
    }

    // Paints the players list: group headings, and for each player a state
    // dot, name, flag, signal bars and connection symbol on one line. Hovering a
    // row swaps the bars and symbol for Challenge and Message buttons, since a
    // right-click menu is easy to never find.
    class PlayersItemDelegate : public QStyledItemDelegate
    {
    public:
        using QStyledItemDelegate::QStyledItemDelegate;

        std::function<void(quint64)> onChallenge;
        std::function<void(quint64)> onMessage;

        QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override
        {
            return QSize(option.rect.width(), index.data(kGroupRole).toBool() ? 22 : 24);
        }

    protected:
        void paint(QPainter* painter, const QStyleOptionViewItem& option,
                   const QModelIndex& index) const override
        {
            const Tokens& t = LobbyTheme::tokens();
            const QRect r = option.rect;
            painter->save();
            painter->setRenderHint(QPainter::Antialiasing);

            if (index.data(kGroupRole).toBool())
            {
                QFont font = LobbyTheme::uiFont(9, QFont::DemiBold);
                font.setLetterSpacing(QFont::AbsoluteSpacing, 0.9);
                painter->setFont(font);
                painter->setPen(t.muted);
                const QString title = index.data(Qt::DisplayRole).toString().toUpper();
                QRect area = r.adjusted(7, 5, -7, 0);
                painter->drawText(area, Qt::AlignLeft | Qt::AlignVCenter, title);
                area.setLeft(area.left() + QFontMetrics(font).horizontalAdvance(title) + 5);
                painter->drawText(area, Qt::AlignLeft | Qt::AlignVCenter,
                                  QString::number(index.data(kGroupCountRole).toInt()));
                painter->restore();
                return;
            }

            const bool isSelf = index.data(kSelfRole).toBool();
            const QRectF box = QRectF(r).adjusted(0.5, 0.5, -0.5, -0.5);
            if (!isSelf && (option.state & (QStyle::State_Selected | QStyle::State_MouseOver)))
            {
                painter->setPen(Qt::NoPen);
                painter->setBrush(option.state & QStyle::State_Selected ? t.raise : t.tint);
                painter->drawRoundedRect(box, 7, 7);
            }

            const bool quickButtons = showsQuickButtons(option, index);
            const qreal centerY = box.center().y();
            painter->setPen(Qt::NoPen);
            painter->setBrush(QColor(stateHex(index.data(kStateRole).toString(), t.dark)));
            painter->drawEllipse(QPointF(r.left() + 10.5, centerY), 3.5, 3.5);

            // Right side, from the edge inward: connection symbol, bars.
            int right = r.right() - 6;
            const QString connection = index.data(kConnectionTypeRole).toString();
            if (quickButtons)
            {
                const QPoint cursor = option.widget
                    ? static_cast<const QAbstractItemView*>(option.widget)->viewport()->mapFromGlobal(QCursor::pos())
                    : QPoint();
                const qreal dpr = option.widget ? option.widget->devicePixelRatioF() : 1.0;
                const auto paintButton = [&](const QRect& button, const QString& icon, bool enabled) {
                    const bool hot = enabled && button.contains(cursor);
                    painter->setPen(Qt::NoPen);
                    painter->setBrush(hot ? t.accent : t.tint);
                    painter->drawRoundedRect(QRectF(button), 5, 5);
                    painter->drawPixmap(button.center().x() - 6, button.center().y() - 6,
                                        LobbyTheme::icon(icon, hot ? t.onAccent : enabled ? t.ink2 : t.faint, 13, dpr));
                };
                paintButton(challengeRect(r), QStringLiteral("sword-fill"), !index.data(kNoChallengesRole).toBool());
                paintButton(messageRect(r), QStringLiteral("mail-line"), !index.data(kNoMessagesRole).toBool());
                right = challengeRect(r).left() - 5;
            }
            else if (!connection.isEmpty())
                ConnectionGlyph::paintSymbol(*painter, QRectF(right - 15, r.top(), 16, r.height()), connection, t.muted);
            if (!quickButtons)
                right -= 16 + 5;
            if (!isSelf && !quickButtons)
            {
                LobbyTheme::paintPingBars(*painter, QPointF(right - 13, centerY + 6),
                                          index.data(kPingMsRole).toInt(),
                                          index.data(kPingEstimateRole).toBool());
                right -= 13 + 7;
            }

            const qreal ratio = option.widget ? option.widget->devicePixelRatioF() : 1.0;
            const QPixmap flag = LobbyTheme::flag(index.data(kCountryRole).toString(), ratio);
            const QSize flagSize = flag.deviceIndependentSize().toSize();
            const int flagRoom = flag.isNull() ? 0 : flagSize.width() + 5;

            const int nameLeft = r.left() + 21;
            QFont nameFont = LobbyTheme::uiFont(12, isSelf ? QFont::DemiBold : QFont::Normal);
            const QFontMetrics fm(nameFont);
            const QString you = isSelf ? QStringLiteral(" ") + QCoreApplication::translate("RollbackLobbyDialog", "(you)") : QString();
            const QFont youFont = LobbyTheme::uiFont(11);
            const int youWidth = you.isEmpty() ? 0 : QFontMetrics(youFont).horizontalAdvance(you);
            const int nameRoom = std::max(0, right - nameLeft - flagRoom - youWidth);
            const QString name = fm.elidedText(index.data(Qt::DisplayRole).toString(), Qt::ElideRight, nameRoom);
            const int nameWidth = fm.horizontalAdvance(name);

            painter->setFont(nameFont);
            painter->setPen(t.ink);
            painter->drawText(QRect(nameLeft, r.top(), nameWidth + 1, r.height()), Qt::AlignLeft | Qt::AlignVCenter, name);
            int x = nameLeft + nameWidth;
            if (!you.isEmpty())
            {
                painter->setFont(youFont);
                painter->setPen(t.muted);
                painter->drawText(QRect(x, r.top(), youWidth + 1, r.height()), Qt::AlignLeft | Qt::AlignVCenter, you);
                x += youWidth;
            }
            if (!flag.isNull())
                painter->drawPixmap(QPointF(x + 5, centerY - flagSize.height() / 2.0), flag);

            painter->restore();
        }

        bool editorEvent(QEvent* event, QAbstractItemModel* model, const QStyleOptionViewItem& option,
                         const QModelIndex& index) override
        {
            const auto type = event->type();
            if (index.data(kSocialRole).toBool() &&
                (type == QEvent::MouseMove || type == QEvent::MouseButtonPress ||
                 type == QEvent::MouseButtonRelease || type == QEvent::MouseButtonDblClick))
            {
                auto* mouse = static_cast<QMouseEvent*>(event);
                const QPoint pos = mouse->position().toPoint();
                const bool onChallengeButton = challengeRect(option.rect).contains(pos);
                const bool onMessageButton = messageRect(option.rect).contains(pos);
                if (type == QEvent::MouseMove)
                {
                    if (option.widget)
                        static_cast<const QAbstractItemView*>(option.widget)->viewport()->update(option.rect);
                }
                else if (onChallengeButton || onMessageButton)
                {
                    if (type == QEvent::MouseButtonRelease && mouse->button() == Qt::LeftButton)
                    {
                        const quint64 userId = index.data(Qt::UserRole).toULongLong();
                        // Shown, but greyed out: they turned challenges or messages off.
                        if (onChallengeButton && onChallenge && !index.data(kNoChallengesRole).toBool())
                            onChallenge(userId);
                        else if (onMessageButton && onMessage && !index.data(kNoMessagesRole).toBool())
                            onMessage(userId);
                    }
                    return true;
                }
            }
            return QStyledItemDelegate::editorEvent(event, model, option, index);
        }

    private:
        static QRect messageRect(const QRect& row)
        {
            return QRect(row.right() - 3 - 22, row.top() + 2, 22, row.height() - 4);
        }

        static QRect challengeRect(const QRect& row)
        {
            return messageRect(row).translated(-24, 0);
        }

        static bool showsQuickButtons(const QStyleOptionViewItem& option, const QModelIndex& index)
        {
            return (option.state & QStyle::State_MouseOver) && index.data(kSocialRole).toBool();
        }
    };

    constexpr int kBrowseGameSearchRole = Qt::UserRole + 1;
    // The game is one of the library's favorites (its star in the ROM list).
    constexpr int kBrowseGameFavoriteRole = Qt::UserRole + 2;

    // A game picker row: a favorite carries the ROM list's star at its right.
    class BrowseGameDelegate : public QStyledItemDelegate
    {
    public:
        using QStyledItemDelegate::QStyledItemDelegate;

        void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override
        {
            QStyledItemDelegate::paint(painter, option, index);
            if (!index.data(kBrowseGameFavoriteRole).toBool())
                return;

            constexpr int side = 14;
            constexpr int margin = 10;
            const QPixmap star = LobbyTheme::icon(QStringLiteral(":/icons/white/svg/star-fill.svg"),
                LobbyTheme::tokens().port3, side, painter->device()->devicePixelRatioF());
            const QSizeF size = star.deviceIndependentSize();
            painter->drawPixmap(QPointF(option.rect.right() - margin - size.width() + 1,
                                        option.rect.top() + (option.rect.height() - size.height()) / 2.0), star);
        }

    protected:
        void initStyleOption(QStyleOptionViewItem* option, const QModelIndex& index) const override
        {
            QStyledItemDelegate::initStyleOption(option, index);
            // a long name elides before the star, not under it
            if (index.data(kBrowseGameFavoriteRole).toBool())
            {
                const int room = option->rect.width() - 14 - 10 - 6 - 16;
                option->text = option->fontMetrics.elidedText(option->text, Qt::ElideRight, std::max(room, 0));
            }
        }
    };

    QString browseGameSearchText(QString text)
    {
        text.removeIf([](QChar ch) { return ch.isSpace(); });
        return text;
    }

    class BrowseGameCombo : public QComboBox
    {
    public:
        BrowseGameCombo(const QString& searchPlaceholder, const QString& emptyText, QWidget* parent)
            : QComboBox(parent)
        {
            setCursor(Qt::PointingHandCursor);
            m_popup = new LobbyCard(this);
            m_popup->setWindowFlags(Qt::Popup | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint);
            m_popup->setObjectName("BrowseGamePopup");
            m_popup->setAttribute(Qt::WA_TranslucentBackground);
            m_popup->setMouseTracking(true);
            m_popup->setFont(LobbyTheme::uiFont(12));
            auto* layout = new QVBoxLayout(m_popup);
            layout->setContentsMargins(7, 7, 7, 7);
            layout->setSpacing(6);

            m_search = new QLineEdit(m_popup);
            m_search->setPlaceholderText(searchPlaceholder);
            m_search->setAccessibleName(searchPlaceholder);
            m_search->setClearButtonEnabled(true);
            m_search->setMinimumHeight(32);
            m_search->installEventFilter(this);
            layout->addWidget(m_search);

            m_filter = new QSortFilterProxyModel(m_popup);
            m_filter->setSourceModel(model());
            m_filter->setFilterRole(kBrowseGameSearchRole);
            m_filter->setFilterCaseSensitivity(Qt::CaseInsensitive);
            m_results = new QListView(m_popup);
            m_results->setModel(m_filter);
            m_results->setItemDelegate(new BrowseGameDelegate(m_results));
            m_results->setFont(LobbyTheme::uiFont(13, QFont::DemiBold));
            m_results->setFocusPolicy(Qt::NoFocus);
            m_results->setMouseTracking(true);
            m_results->viewport()->setCursor(Qt::PointingHandCursor);
            m_results->setEditTriggers(QAbstractItemView::NoEditTriggers);
            m_results->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
            m_results->setUniformItemSizes(true);
            m_empty = new QLabel(emptyText, m_popup);
            m_empty->setAlignment(Qt::AlignCenter);
            m_empty->setProperty("role", "muted");
            m_pages = new QStackedWidget(m_popup);
            m_pages->addWidget(m_results);
            m_pages->addWidget(m_empty);
            layout->addWidget(m_pages, 1);

            connect(m_results, &QListView::clicked, this, &BrowseGameCombo::choose);
            // A long game's name, whole, while its row cuts it off.
            m_results->viewport()->installEventFilter(this);
            connect(m_search, &QLineEdit::textChanged, this, [this](const QString& text) {
                m_filter->setFilterFixedString(browseGameSearchText(text));
                selectResult();
            });
            m_popup->installEventFilter(this);
        }

        void showPopup() override
        {
            if (!isEnabled() || count() == 0 || m_popup->isVisible())
                return;

            m_search->clear();
            selectResult();

            const QRect available = lobbyPopupBounds(this);
            const QPoint anchor = mapToGlobal(QPoint(0, 0));
            // The picker can get quite narrow in a stacked browser. Give the
            // search field and game names more room when the list opens.
            const int popupWidth = std::min(std::max(width(), 280), available.width());
            const QLayout* layout = m_popup->layout();
            const QMargins margins = layout->contentsMargins();
            const int rowHeight = std::max(m_results->sizeHintForRow(0), m_results->fontMetrics().height());
            const int desiredHeight = margins.top() + margins.bottom() + layout->spacing()
                + m_search->sizeHint().expandedTo(m_search->minimumSize()).height()
                + rowHeight * std::clamp(count(), 2, 10);
            const int popupHeight = std::min(desiredHeight, available.height());
            constexpr int gap = 4;
            const int below = anchor.y() + height() + gap;
            const int y = below + popupHeight <= available.bottom() + 1
                ? below : anchor.y() - popupHeight - gap;
            m_popup->setGeometry(fitLobbyPopup(QRect(anchor.x(), y, popupWidth, popupHeight), available));
            m_popup->show();
            m_popup->setCursor(rect().contains(mapFromGlobal(QCursor::pos()))
                ? Qt::PointingHandCursor : Qt::ArrowCursor);
            m_results->scrollTo(m_results->currentIndex());
            m_search->setFocus(Qt::PopupFocusReason);
        }

        void hidePopup() override
        {
            if (m_popup->isVisible())
                m_popup->hide();
            else
                QComboBox::hidePopup();
        }

    protected:
        void mousePressEvent(QMouseEvent* event) override
        {
            if (event->button() == Qt::LeftButton && m_popup->isVisible())
            {
                hidePopup();
                event->accept();
                return;
            }
            QComboBox::mousePressEvent(event);
        }

        void paintEvent(QPaintEvent*) override
        {
            QStyleOptionComboBox option;
            initStyleOption(&option);
            // The art and title are laid out inside the selector.
            option.currentText.clear();
            QPainter painter(this);
            style()->drawComplexControl(QStyle::CC_ComboBox, &option, &painter, this);
        }

        bool eventFilter(QObject* watched, QEvent* event) override
        {
            if (watched == m_results->viewport() && event->type() == QEvent::ToolTip)
            {
                auto* help = static_cast<QHelpEvent*>(event);
                const QModelIndex index = m_results->indexAt(help->pos());
                // The row's padding, and a favorite's star (BrowseGameDelegate).
                const int room = m_results->visualRect(index).width() - 2 * 9 -
                                 (index.data(kBrowseGameFavoriteRole).toBool() ? 14 + 10 + 6 : 0);
                return showToolTipWhenElided(help, m_results->viewport(), index.data(Qt::DisplayRole).toString(),
                                             m_results->font(), room);
            }
            if (watched == m_popup)
            {
                if (event->type() == QEvent::Hide)
                    QComboBox::hidePopup();
                else if (event->type() == QEvent::MouseMove)
                {
                    const auto* mouse = static_cast<QMouseEvent*>(event);
                    m_popup->setCursor(rect().contains(mapFromGlobal(mouse->globalPosition().toPoint()))
                        ? Qt::PointingHandCursor : Qt::ArrowCursor);
                }
                else if (event->type() == QEvent::MouseButtonPress ||
                         event->type() == QEvent::MouseButtonDblClick)
                {
                    const auto* mouse = static_cast<QMouseEvent*>(event);
                    if (mouse->button() == Qt::LeftButton &&
                        rect().contains(mapFromGlobal(mouse->globalPosition().toPoint())))
                    {
                        // Qt otherwise replays the outside press on the picker and opens it again.
                        m_popup->setAttribute(Qt::WA_NoMouseReplay);
                        hidePopup();
                        return true;
                    }
                }
            }

            if (watched == m_search && event->type() == QEvent::KeyPress)
            {
                const int key = static_cast<QKeyEvent*>(event)->key();
                if (key == Qt::Key_Escape)
                    hidePopup();
                else if (key == Qt::Key_Return || key == Qt::Key_Enter)
                    choose(m_results->currentIndex());
                else if (key == Qt::Key_Up || key == Qt::Key_Down)
                {
                    const int current = m_results->currentIndex().row();
                    const int last = m_filter->rowCount() - 1;
                    if (last >= 0)
                    {
                        const int row = std::clamp(current + (key == Qt::Key_Up ? -1 : 1), 0, last);
                        const QModelIndex next = m_filter->index(row, 0);
                        m_results->setCurrentIndex(next);
                        m_results->scrollTo(next);
                    }
                }
                else
                    return QComboBox::eventFilter(watched, event);
                return true;
            }
            return QComboBox::eventFilter(watched, event);
        }

    private:
        void selectResult()
        {
            m_pages->setCurrentWidget(m_filter->rowCount() > 0 ? static_cast<QWidget*>(m_results) : m_empty);
            const QModelIndex selected = m_search->text().trimmed().isEmpty()
                ? m_filter->mapFromSource(model()->index(currentIndex(), 0)) : QModelIndex();
            const QModelIndex result = selected.isValid() ? selected : m_filter->index(0, 0);
            m_results->setCurrentIndex(result);
            if (result.isValid())
                m_results->scrollTo(result);
        }

        void choose(const QModelIndex& result)
        {
            const QModelIndex source = m_filter->mapToSource(result);
            if (!source.isValid())
                return;
            const int row = source.row();
            hidePopup();
            setCurrentIndex(row);
        }

        QFrame* m_popup;
        QLineEdit* m_search;
        QSortFilterProxyModel* m_filter;
        QListView* m_results;
        QLabel* m_empty;
        QStackedWidget* m_pages;
    };

    void transparentForMouse(QWidget* widget)
    {
        widget->setAttribute(Qt::WA_TransparentForMouseEvents);
    }

    // The display face's capitals fill its ascent, and round ones (O, G),
    // the apostrophe and ≤ rise past it: two pixels over its line, or the
    // label's own top cuts them off. Words in a taller fallback face
    // (Japanese) bring that room themselves. Call after setText.
    void giveCapsHeadroom(QLabel* label)
    {
        if (label->text().isEmpty())
            return;
        const QMargins margins = label->contentsMargins();
        const int lineRoom = label->sizeHint().height() - margins.top() - margins.bottom() -
                             label->fontMetrics().height();
        label->setContentsMargins(0, std::max(0, 2 - lineRoom), 0, 0);
    }

    // A value over a tiny caption, for the play bar's ticket.
    struct KeyValue
    {
        QWidget* box = nullptr;
        QLabel* value = nullptr;
        QLabel* caption = nullptr;
    };

    KeyValue makeKeyValue(QWidget* parent)
    {
        KeyValue kv;
        kv.box = new QWidget(parent);
        auto* layout = new QVBoxLayout(kv.box);
        layout->setContentsMargins(10, 0, 10, 0);
        layout->setSpacing(3);
        kv.value = new QLabel(kv.box);
        kv.value->setFont(LobbyTheme::pixelFont(17));
        kv.value->setAlignment(Qt::AlignCenter);
        layout->addWidget(kv.value);
        kv.caption = new QLabel(kv.box);
        QFont captionFont = LobbyTheme::uiFont(9, QFont::DemiBold);
        captionFont.setLetterSpacing(QFont::AbsoluteSpacing, 0.7);
        kv.caption->setFont(captionFont);
        kv.caption->setAlignment(Qt::AlignCenter);
        kv.caption->setProperty("role", "muted");
        layout->addWidget(kv.caption);
        return kv;
    }

    QWidget* makeSeparator(const char* name, QWidget* parent, int fixedHeight = 0)
    {
        auto* line = new QFrame(parent);
        line->setObjectName(name);
        if (fixedHeight > 0)
            line->setFixedHeight(fixedHeight);
        return line;
    }

    QLabel* makeFieldLabel(const QString& text, QWidget* parent)
    {
        auto* label = new QLabel(text.toUpper(), parent);
        QFont font = LobbyTheme::uiFont(10, QFont::DemiBold);
        font.setLetterSpacing(QFont::AbsoluteSpacing, 0.9);
        label->setFont(font);
        label->setProperty("role", "muted");
        return label;
    }

    // An icon in the header, in the challenges button's box and at its size.
    class HeaderIconButton : public QPushButton
    {
      public:
        HeaderIconButton(const QString& icon, QWidget* parent)
            : QPushButton(parent), m_icon(icon)
        {
            setAutoDefault(false);
            setCursor(Qt::PointingHandCursor);
            setFocusPolicy(Qt::NoFocus);
            setAttribute(Qt::WA_Hover);
            setFixedSize(36, 36);
        }

      protected:
        void paintEvent(QPaintEvent*) override
        {
            QPainter painter(this);
            painter.setRenderHint(QPainter::Antialiasing);
            const Tokens& t = LobbyTheme::tokens();
            const bool hover = isEnabled() && underMouse();
            if (!isEnabled())
                painter.setOpacity(0.45);
            painter.setPen(QPen(t.line2, 1.0));
            painter.setBrush(hover || isDown() ? t.raise : t.tint);
            painter.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 9, 9);
            constexpr int side = 18;
            painter.drawPixmap(QPointF((width() - side) / 2.0, (height() - side) / 2.0),
                               LobbyTheme::icon(m_icon, hover ? t.ink : t.ink2, side, devicePixelRatioF()));
        }

      private:
        QString m_icon;
    };

    // A small window a top bar button drops down (Add local player), in the
    // account menu's look: it closes on a click outside it or Escape.
    class HeaderPopover : public QFrame
    {
      public:
        explicit HeaderPopover(QWidget* parent)
            : QFrame(parent, Qt::Popup | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint)
        {
            // Rounded corners need the window to be see-through at them.
            setAttribute(Qt::WA_TranslucentBackground);
        }

        // The button that opens it: a click on it closes it, without opening it again.
        void setAnchor(QWidget* anchor) { m_anchor = anchor; }

      protected:
        void mousePressEvent(QMouseEvent* event) override
        {
            const QPoint global = event->globalPosition().toPoint();
            if (!rect().contains(event->position().toPoint()) && m_anchor &&
                m_anchor->rect().contains(m_anchor->mapFromGlobal(global)))
                setAttribute(Qt::WA_NoMouseReplay);
            QFrame::mousePressEvent(event);
        }

        void paintEvent(QPaintEvent*) override
        {
            QPainter painter(this);
            painter.setRenderHint(QPainter::Antialiasing);
            const Tokens& t = LobbyTheme::tokens();
            QPainterPath shape;
            shape.addRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 8, 8);
            painter.fillPath(shape, t.panel2);
            painter.setPen(QPen(t.line2, 1.0));
            painter.drawPath(shape);
        }

        void keyPressEvent(QKeyEvent* event) override
        {
            if (event->key() == Qt::Key_Escape)
            {
                hide();
                return;
            }
            QFrame::keyPressEvent(event);
        }

      private:
        QPointer<QWidget> m_anchor;
    };
} // namespace

// The room's controls, along the foot of the room (popped out too).
class UserInterface::Dialog::RoomActionBar : public QWidget
{
public:
    explicit RoomActionBar(QWidget* parent) : QWidget(parent)
    {
        auto* row = new QHBoxLayout(this);
        row->setSpacing(8);
        // A pixel for the rule above the controls.
        row->setContentsMargins(12, 6, 12, 5);
        setFixedHeight(ROOM_BAR_HEIGHT + 1);
    }

    void setDocked(bool docked)
    {
        m_rounded = !docked;
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(Qt::NoPen);
        painter.setBrush(LobbyTheme::tokens().panel2);
        // The fill starts at the inside edge of the card's 1px stroke.
        const qreal radius = m_rounded ? LobbyCard::kRadius - 0.5 : 0;
        QRectF fill(rect());
        fill.adjust(0, -radius, 0, 0);
        painter.drawRoundedRect(fill, radius, radius);
        painter.fillRect(0, 0, width(), 1, LobbyTheme::tokens().line);
    }

private:
    bool m_rounded = true;
};

// ──────────────────────────────────────────────────────────────────────
//  Construction
// ──────────────────────────────────────────────────────────────────────

RollbackLobbyDialog::RollbackLobbyDialog(QWidget* parent)
    // Pass Qt::Window flags directly to the base — calling setWindowFlags
    // after construction doesn't always reliably remove the default Qt::Dialog
    // behavior on Windows. We want this to be a normal top-level window:
    //   • appears in the taskbar with its own entry (groupable under RMG-K)
    //   • can be minimized independently of the main window
    //   • doesn't float on top of the emulator render
    : QDialog(parent,
              Qt::Window
              | Qt::WindowTitleHint
              | Qt::WindowSystemMenuHint
              | Qt::WindowMinMaxButtonsHint
              | Qt::WindowCloseButtonHint)
{
#ifdef RMGK_TEST_BUILD
    setWindowTitle(tr("RMG-K Lobby") + " [TEST]");
#else
    setWindowTitle(tr("RMG-K Lobby"));
#endif
    setWindowIcon(QIcon(":Resource/RMG.png"));
    setWindowModality(Qt::NonModal);
    resize(1180, 720);
    setObjectName("RollbackLobbyDialog");
    {
        // The dialog instance is kept alive between opens, so its size carries
        // within a run on its own — but only the saved geometry survives an
        // app restart. The 1180×720 above is the first-run default.
        QSettings s("RMG-K", "n02");
        const QByteArray geometry = s.value("RollbackLobby/WindowGeometry").toByteArray();
        if (!geometry.isEmpty())
            restoreGeometry(geometry);
    }

    m_client = new LobbyClient(this);
    m_lagStats = new LagStatsExchange([this](quint64 userId) { return m_client->measuredPingMs(userId); }, this);
    m_viewerHost = new StreamViewerHost(this);
    connect(m_viewerHost, &StreamViewerHost::streamsChanged, this, &RollbackLobbyDialog::refreshWatchTracker);
    connect(m_viewerHost, &StreamViewerHost::streamClosed, this, &RollbackLobbyDialog::onViewerWindowClosed);
    connect(m_viewerHost, &StreamViewerHost::chatSendRequested, this, &RollbackLobbyDialog::sendSpectatorChatTo);

    // Docked unless Cards was picked. Someone who never picked keeps the
    // panels' arrangement and sizes from Cards (PanelLayout fits them to it).
    m_docked = QSettings("RMG-K", "n02").value(kPanelStyleSetting).toString() != QLatin1String("cards");
    {
        QSettings settings("RMG-K", "n02");
        for (const char* key : kRetiredRoomBarSettings)
            settings.remove(key);
    }
    buildUi();
    applyStylesheet();
    if (m_docked)
        applyDockedLayout();
    else
        applyRoomPanelStyle();

    connect(m_client, &LobbyClient::stateChanged,         this, &RollbackLobbyDialog::onClientStateChanged);
    connect(m_client, &LobbyClient::helloFailed,          this, &RollbackLobbyDialog::onHelloFailed);
    connect(m_client, &LobbyClient::connectError,         this, &RollbackLobbyDialog::onConnectError);
    connect(m_client, &LobbyClient::presenceFull,         this, &RollbackLobbyDialog::onPresenceFull);
    connect(m_client, &LobbyClient::userAdded,            this, &RollbackLobbyDialog::onUserAdded);
    connect(m_client, &LobbyClient::userRemoved,          this, &RollbackLobbyDialog::onUserRemoved);
    connect(m_client, &LobbyClient::userUpdated,          this, &RollbackLobbyDialog::onUserUpdated);
    connect(m_client, &LobbyClient::roomListChanged,      this, &RollbackLobbyDialog::onRoomListChanged);
    connect(m_client, &LobbyClient::roomCreated,          this, &RollbackLobbyDialog::onRoomCreated);
    connect(m_client, &LobbyClient::roomCreateFailed,     this, &RollbackLobbyDialog::onRoomCreateFailed);
    connect(m_client, &LobbyClient::roomJoinOk,           this, &RollbackLobbyDialog::onRoomJoinOk);
    connect(m_client, &LobbyClient::roomJoinFailed,       this, &RollbackLobbyDialog::onRoomJoinFailed);
    connect(m_client, &LobbyClient::roomLeft,             this, &RollbackLobbyDialog::onRoomLeft);
    connect(m_client, &LobbyClient::roomStateChanged,     this, &RollbackLobbyDialog::onRoomStateChanged);
    // The lobby's operator can turn a join limit off or on at any time: the
    // room's settings and an open Create Room follow at once.
    connect(m_client, &LobbyClient::joinLimitsAllowedChanged, this, [this]() {
        updateJoinLimitControls();
        if (m_createRoomDialog)
            m_createRoomDialog->setJoinLimitsAllowed(m_client->wiredOnlyLimitAllowed(), m_client->maxPingLimitAllowed());
    });
    // So can spectator chat's reaching the players: a player's Spectators tab
    // gains or loses its chat mid-match, and a spectator's tab says who reads it.
    connect(m_client, &LobbyClient::spectatorChatSupportedChanged, this,
            &RollbackLobbyDialog::onSpectatorChatSharingChanged);
    // And the rulesets it offers next to the packs' presets.
    connect(m_client, &LobbyClient::gameRulesetsChanged, this, &RollbackLobbyDialog::onGameRulesetsChanged);
    // Its warnings before it closes a match nobody plays or a room nobody uses.
    connect(m_client, &LobbyClient::idleWarning,          this, &RollbackLobbyDialog::onIdleWarning);
    connect(m_client, &LobbyClient::idleWarningCleared,   this, &RollbackLobbyDialog::onIdleWarningCleared);
    connect(m_client, &LobbyClient::quickMatchStatus,     this, &RollbackLobbyDialog::onQuickMatchStatusChanged);
    connect(m_client, &LobbyClient::quickMatchRefused,    this, &RollbackLobbyDialog::onQuickMatchRefused);
    connect(m_client, &LobbyClient::localPlayersChanged,  this, &RollbackLobbyDialog::refreshLocalRoster);
    connect(m_client, &LobbyClient::localPlayerFailed,    this, &RollbackLobbyDialog::onLocalPlayerFailed);
    connect(m_client, &LobbyClient::chatMessageReceived,  this, &RollbackLobbyDialog::onChatMessageReceived);
    connect(m_client, &LobbyClient::adminAuthResult,      this, &RollbackLobbyDialog::onAdminAuthResult);
    connect(m_client, &LobbyClient::modNotice,            this, &RollbackLobbyDialog::onModNotice);
    connect(m_client, &LobbyClient::modListReceived,      this, &RollbackLobbyDialog::onModListReceived);
    connect(m_client, &LobbyClient::matchBegin,           this, &RollbackLobbyDialog::onMatchBegin);
    connect(m_client, &LobbyClient::matchPeerLeft,        this, &RollbackLobbyDialog::onMatchPeerLeft);
    connect(m_client, &LobbyClient::matchAdmitBegin,      this, &RollbackLobbyDialog::onMatchAdmitBegin);
    connect(m_client, &LobbyClient::matchAdmitStep,       this, &RollbackLobbyDialog::onMatchAdmitStep);
    connect(m_client, &LobbyClient::matchAdmitBlob,       this, &RollbackLobbyDialog::onMatchAdmitBlob);
    connect(m_client, &LobbyClient::matchAdmitFailed,     this, &RollbackLobbyDialog::onMatchAdmitFailed);
    connect(m_client, &LobbyClient::matchReseatBegin,     this, &RollbackLobbyDialog::onMatchReseatBegin);
    connect(m_client, &LobbyClient::matchReseatFailed,    this, &RollbackLobbyDialog::onMatchReseatFailed);
    connect(m_client, &LobbyClient::icePeerConnectionChanged,
            this, &RollbackLobbyDialog::onIcePeerConnectionChanged);
    connect(m_client, &LobbyClient::icePeerConnectionAttemptChanged,
            this, &RollbackLobbyDialog::onIcePeerConnectionAttemptChanged);
    connect(m_client, &LobbyClient::roomPingMeasurementsChanged,
            this, &RollbackLobbyDialog::onRoomPingMeasurementsChanged);
    connect(m_client, &LobbyClient::pingProbeMeasured,    this, &RollbackLobbyDialog::onPingMeasured);
    connect(m_client, &LobbyClient::pingMeasurementExpired, this, &RollbackLobbyDialog::onPingMeasurementExpired);
    connect(m_client, &LobbyClient::pingPredictionsChanged, this, &RollbackLobbyDialog::onPingPredictionsChanged);
    // Queued: it can end in a message box, which mustn't run inside the
    // client's ICE polling.
    connect(m_client, &LobbyClient::pingCheckFinished,    this, &RollbackLobbyDialog::onPingCheckFinished,
            Qt::QueuedConnection);
    connect(m_client, &LobbyClient::pingProbeRetrying,    this, &RollbackLobbyDialog::onPingProbeRetrying);
    connect(m_client, &LobbyClient::pingProbeFailed,      this, &RollbackLobbyDialog::onPingProbeFailed);
    connect(m_client, &LobbyClient::pingProbeSoftFailed,  this, &RollbackLobbyDialog::onPingProbeSoftFailed);
    connect(m_client, &LobbyClient::spectateBegan,        this, &RollbackLobbyDialog::onSpectateBegan);
    connect(m_client, &LobbyClient::spectateData,         this, &RollbackLobbyDialog::onSpectateData);
    connect(m_client, &LobbyClient::spectateKeyframe,     this, &RollbackLobbyDialog::onSpectateKeyframe);
    connect(m_client, &LobbyClient::spectateEnded,        this, &RollbackLobbyDialog::onSpectateEnded);
    connect(m_client, &LobbyClient::spectateFailed,       this, &RollbackLobbyDialog::onSpectateFailed);
    connect(m_client, &LobbyClient::broadcastViewerCount, this, &RollbackLobbyDialog::onBroadcastViewerCount);
    // On-demand keyframes: a viewer is waiting for one. The next drain tick
    // (at most 80 ms away) starts the capture once no upload is busy.
    connect(m_client, &LobbyClient::broadcastKeyframeRequested, this, [this](quint64 matchId) {
        if (m_broadcasting && m_keyframeOnDemand && matchId == m_broadcastMatchId)
            m_keyframeWanted = true;
    });
    connectSocialSignals();

    // Drains staged krec bytes to the WebSocket while broadcasting. ~80 ms keeps
    // WS frame overhead low without adding meaningful latency to spectators.
    m_broadcastDrainTimer = new QTimer(this);
    m_broadcastDrainTimer->setInterval(80);
    connect(m_broadcastDrainTimer, &QTimer::timeout, this, &RollbackLobbyDialog::onBroadcastDrainTick);

    // 3 s cadence is a balance: fast enough that the displayed ping tracks real
    // conditions, slow enough that we're not flooding peers' anchor sockets. The
    // *first* ping for a seated peer doesn't wait on this tick — onRoomStateChanged
    // fires an immediate probe the moment a peer is seated. Runs whenever the
    // connection is up (see onClientStateChanged): seated peers refresh every
    // tick, the rest of the lobby on a slow round-robin for the hover tooltip.
    m_pingProbeTimer = new QTimer(this);
    m_pingProbeTimer->setInterval(3'000);
    connect(m_pingProbeTimer, &QTimer::timeout, this, &RollbackLobbyDialog::onPingProbeTick);

    // The lobby shell is visible before a connection exists, so initialize its
    // controls and status without waiting for a state-change signal.
    onClientStateChanged(LobbyClient::ConnectionState::Disconnected);

    // A room popped out last time opens in its own window again.
    if (QSettings("RMG-K", "n02").value("RollbackLobby/RoomPoppedOut", false).toBool())
        setRoomPoppedOut(true);
}

RollbackLobbyDialog::~RollbackLobbyDialog()
{
    CoreSetReplayRecordingForSession(true);

    // A drag holds the cursor shape app-wide.
    endSeatDrag(QPoint(), false);

    // Saved here rather than closeEvent because Esc rejects the dialog
    // without a close event.
    QSettings s("RMG-K", "n02");
    s.setValue("RollbackLobby/WindowGeometry", saveGeometry());
    if (m_panelLayout)
        m_panelLayout->save();
    // The room's own window isn't this dialog's child: the room goes back
    // first, so it ends with the dialog as before. Popped out stays the choice.
    if (m_roomPopout)
    {
        s.setValue("RollbackLobby/RoomPopoutGeometry", m_roomPopout->saveGeometry());
        m_roomWindow->setParent(m_stage);
        delete m_roomPopout;
        m_roomPopout = nullptr;
    }

    // Detach the recording sink before we're gone — it captures `this` and is
    // invoked on the emulation thread (emulation should already be stopped here).
    if (m_broadcasting)
        n02::setRecordingStreamSink(nullptr);
    // The lobby's rulesets go with it, without redrawing what's being torn down.
    if (m_client)
        disconnect(m_client, &LobbyClient::gameRulesetsChanged, this, nullptr);
    CoreSetGameOptionRulesets(std::string());
    // An idle warning on the game's screen doesn't outlast the lobby.
    if (!m_idleOverlayText.isEmpty())
        emit overlayCenterMessage(QString());
    if (m_client)
        m_client->disconnectFromServer();
}

// ──────────────────────────────────────────────────────────────────────
//  UI construction
// ──────────────────────────────────────────────────────────────────────

void RollbackLobbyDialog::buildUi()
{
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    root->addWidget(buildLobbyView());

    // The challenges corner floats over everything, the room window included.
    m_challengeTray = new ChallengeTray(this);
    m_challengeTray->setAnchor(m_challengesButton);
}

QWidget* RollbackLobbyDialog::buildLobbyView()
{
    auto* container = new LobbyBackdrop(this);
    auto* lay = new QVBoxLayout(container);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(0);

    lay->addWidget(buildMarquee());
    lay->addWidget(new PortStripe(container));

    // Everything being watched, above whatever view is up, so a room's window
    // can't cover it.
    m_watchTracker = new WatchTracker(container);
    connect(m_watchTracker, &WatchTracker::entryClicked, this, [this](quint64 matchId) {
        // The pick decides the Spectators chat until it closes.
        m_chatStreamPick = matchId;
        if (m_viewerHost->has(matchId))
            m_lastViewerStream = matchId;
        focusStream(matchId);
        refreshSpectateChatView();
    });
    connect(m_watchTracker, &WatchTracker::muteToggled, this, [this](quint64 matchId, bool muted) {
        if (matchId == m_spectatingMatchId)
            emit mainStreamMuteToggleRequested();
        else
            m_viewerHost->setMuted(matchId, muted);
    });
    connect(m_watchTracker, &WatchTracker::closeClicked, this, &RollbackLobbyDialog::stopWatchingMatch);
    connect(m_watchTracker, &WatchTracker::closeAllClicked, this, [this]() {
        for (const auto& stream : m_viewerHost->streams())
            stopWatchingMatch(stream.matchId);
        if (m_spectatingMatchId != 0)
            stopWatchingMatch(m_spectatingMatchId);
    });
    lay->addWidget(m_watchTracker);

    // The stage, the players and the chat, where the player put them.
    m_panelLayout = new PanelLayout(container);

    // The browser and room share the stage. Side panels stay in their own splitters.
    m_stage = new QWidget(container);
    auto* stageLay = new QVBoxLayout(m_stage);
    stageLay->setContentsMargins(0, 0, 0, 0);
    stageLay->setSpacing(0);
    m_browsePage = buildBrowseView();
    stageLay->addWidget(m_browsePage);
    m_stage->installEventFilter(this);
    m_roomWindow = new RoomWindow(m_stage);
    buildInRoomView();
    stageLay->addWidget(m_roomWindow);
    m_roomWindow->hide();
    connect(m_roomWindow, &RoomWindow::backToLobbyRequested, this, &RollbackLobbyDialog::switchToRoomsView);
    connect(m_roomWindow, &RoomWindow::popOutRequested, this, &RollbackLobbyDialog::setRoomPoppedOut);
    m_toast = new UndoToast(m_stage);
    connect(m_toast, &UndoToast::undoClicked, this, [this]() {
        if (!m_undoAction.isEmpty())
            m_client->sendModAction(m_undoAction, m_undoIp);
    });

    m_panelLayout->setStage(m_stage, stageLay, m_roomWindow->header());
    m_panelLayout->setStageSnap([this]() { return roomFitHeight(); });
    // The room's own panel, for when it's out from over the room lists.
    m_roomPanelHost = new QWidget(container);
    m_roomPanelHost->setObjectName("RoomPanelHost");
    auto* hostLay = new QVBoxLayout(m_roomPanelHost);
    hostLay->setContentsMargins(0, 0, 0, 0);
    hostLay->setSpacing(0);
    m_roomPanelHost->hide();
    m_panelLayout->setRoomPanel(m_roomPanelHost, [this](bool apart) { placeRoom(apart); },
                                [this](LobbyMenu& menu) { addRoomPlaces(menu); });
    connect(m_roomWindow->placeButton(), &QToolButton::clicked, this, [this]() {
        LobbyMenu menu(this);
        addRoomPlaces(menu);
        menu.execBelow(m_roomWindow->placeButton(), Qt::AlignRight);
    });
    m_panelLayout->setSidePanel(PanelLayout::Players, buildPlayersColumn());
    m_panelLayout->setSidePanel(PanelLayout::Chat, buildChatColumn());
    connect(m_panelLayout, &PanelLayout::chatPanelsChanged, this, &RollbackLobbyDialog::syncChatPanels);
    // The room's chat sits in the room beside its seats, until it's moved out.
    m_panelLayout->setRoomChatHost(m_roomWindow->chatArea(), [this](QWidget* card, PanelLayout::Zone side) {
        hostRoomChat(card, int(side));
    });
    {
        const QStringList size = QSettings("RMG-K", "n02").value(kRoomChatSizeSetting).toString().split(QLatin1Char(','));
        if (size.size() == 2)
            m_roomWindow->setChatExtent(QSize(size[0].toInt(), size[1].toInt()));
    }
    connect(m_roomWindow, &RoomWindow::chatExtentChanged, this, [this]() {
        const QSize extent = m_roomWindow->chatExtent();
        QSettings("RMG-K", "n02").setValue(kRoomChatSizeSetting, QStringLiteral("%1,%2").arg(extent.width()).arg(extent.height()));
    });
    m_panelLayout->setDocked(m_docked);
    m_panelLayout->restore();
    connect(m_panelLayout, &PanelLayout::arrangementChanged, this, &RollbackLobbyDialog::layoutStage);
    connect(m_panelLayout, &PanelLayout::layoutReset, this, [this]() {
        QSettings settings("RMG-K", "n02");
        settings.remove(kRoomChatSizeSetting);
        m_roomWindow->setChatExtent(QSize());
        for (const char* key : kChatSplitSizesSettings)
            settings.remove(key);
        m_pendingChatSplit = false;
        settings.remove(kChatSplitSetting);
        settings.remove(kChatSplitBesideSetting);
        refreshChatSplitButtons();
        settings.remove(kChatTabOrderSetting);
        m_chatTabs->setTabOrder({ kChatTabLobby, kChatTabRoom, kChatTabSpectators });
    });

    lay->addWidget(m_panelLayout, 1);
    return container;
}

// ── Top bar ──────────────────────────────────────────────────────────

QWidget* RollbackLobbyDialog::buildMarquee()
{
    m_marquee = new LobbyBand(this);
    m_marquee->setObjectName("LobbyMarquee");
    m_marquee->setFixedHeight(MARQUEE_HEIGHT);
    // The center is the launcher: a game to play, or how this PC is taking
    // part (searching, watching, or in a room, and its match).
    auto* h = new QHBoxLayout(m_marquee);
    h->setContentsMargins(MARGIN_STAGE, 0, MARGIN_STAGE, 0);
    h->setSpacing(MARGIN_STAGE);

    auto* brand = new QHBoxLayout;
    brand->setSpacing(10);
    brand->addWidget(new BrandMark(m_marquee));
    auto* words = new QVBoxLayout;
    words->setSpacing(1);
    words->setAlignment(Qt::AlignVCenter);
    m_brandLabel = new QLabel(QStringLiteral("RMG-K"), m_marquee);
    m_brandLabel->setObjectName("LobbyBrand");
    m_brandLabel->setFont(LobbyTheme::brandFont(18, 0.3));
    words->addWidget(m_brandLabel);
    auto* tagline = new QLabel(tr("ROLLBACK NETPLAY"), m_marquee);
    QFont taglineFont = LobbyTheme::uiFont(8, QFont::Bold);
    taglineFont.setLetterSpacing(QFont::AbsoluteSpacing, 2.2);
    tagline->setFont(taglineFont);
    tagline->setProperty("role", "muted");
    words->addWidget(tagline);
    brand->addLayout(words);
    h->addLayout(brand);

    m_headerArea = new QHBoxLayout;
    m_headerArea->addWidget(buildPlayBar(), 1, Qt::AlignVCenter);
    h->addLayout(m_headerArea, 1);

    // The challenges corner opens from beside the account chip.
    auto* corner = new QHBoxLayout;
    corner->setSpacing(8);
    m_challengesButton = new ChallengesButton(m_marquee);
    m_challengesButton->setVisible(false);
    corner->addWidget(m_challengesButton, 0, Qt::AlignVCenter);

    // Someone else playing on this PC goes in beside your own name here, which
    // keeps the players panel's width for the names (refreshLocalRoster).
    m_rosterAdd = new HeaderIconButton(QStringLiteral("user-add-line"), m_marquee);
    m_rosterAdd->setObjectName("AddLocalPlayerBtn");
    m_rosterAdd->setAccessibleName(tr("Add local player"));
    m_rosterAdd->setVisible(false);
    connect(m_rosterAdd, &QPushButton::clicked, this, &RollbackLobbyDialog::openRosterEditor);
    corner->addWidget(m_rosterAdd, 0, Qt::AlignVCenter);

    m_userChip = new LayoutButton(m_marquee);
    m_userChip->setObjectName("UserChip");
    m_userChip->setAutoDefault(false);
    m_userChip->setCursor(Qt::PointingHandCursor);
    m_userChip->setFocusPolicy(Qt::NoFocus);
    m_userChip->setVisible(false);
    auto* chip = new QHBoxLayout(m_userChip);
    chip->setContentsMargins(3, 3, 8, 3);
    chip->setSpacing(8);
    m_userAvatar = new UserAvatar(m_userChip);
    chip->addWidget(m_userAvatar);
    auto* who = new QVBoxLayout;
    who->setSpacing(0);
    // Your flag goes by your name, where everyone else's does too.
    auto* nameLine = new QHBoxLayout;
    nameLine->setSpacing(6);
    m_userName = new QLabel(m_userChip);
    m_userName->setFont(LobbyTheme::uiFont(12, QFont::DemiBold));
    transparentForMouse(m_userName);
    nameLine->addWidget(m_userName);
    m_userFlag = new CountryFlag(m_userChip);
    transparentForMouse(m_userFlag);
    nameLine->addWidget(m_userFlag);
    nameLine->addStretch(1);
    who->addLayout(nameLine);
    auto* sub = new QHBoxLayout;
    sub->setSpacing(4);
    m_userRoleIcon = new IconLabel(QStringLiteral("shield-star-fill"), Role::Accent, 11, m_userChip);
    transparentForMouse(m_userRoleIcon);
    m_userRoleIcon->setVisible(false);
    sub->addWidget(m_userRoleIcon);
    m_userRole = new QLabel(tr("Guest"), m_userChip);
    m_userRole->setFont(LobbyTheme::uiFont(10));
    m_userRole->setProperty("role", "muted");
    transparentForMouse(m_userRole);
    sub->addWidget(m_userRole);
    sub->addStretch(1);
    who->addLayout(sub);
    chip->addLayout(who);
    auto* chevron = new IconLabel(QStringLiteral("arrow-down-s-line"), Role::Muted, 15, m_userChip);
    transparentForMouse(chevron);
    chip->addWidget(chevron);
    connect(m_userChip, &QPushButton::clicked, this, &RollbackLobbyDialog::showUserMenu);
    corner->addWidget(m_userChip, 0, Qt::AlignVCenter);
    h->addLayout(corner);

    return m_marquee;
}

// In a narrow stack keep the game readable and fold the secondary action first.
void RollbackLobbyDialog::fitBrowseActions()
{
    auto* row = m_browseRomCombo->parentWidget()->layout();
    const auto pickerWidth = [this, row]() {
        return m_playBar->width() - 2 * row->spacing() - m_quickMatchBtn->sizeHint().width()
               - std::max(m_createRoomBtn->minimumWidth(), m_createRoomBtn->sizeHint().width());
    };
    m_quickMatchBtn->setText(m_quickMatchBtn->accessibleName());
    m_createRoomBtn->setText(m_createRoomBtn->accessibleName());
    if (pickerWidth() < PICKER_MIN_WIDTH)
        m_quickMatchBtn->setText(QString());
    const bool compact = pickerWidth() < PICKER_MIN_WIDTH;
    if (compact)
        m_createRoomBtn->setText(QString());
    m_createRoomBtn->setToolTip(compact ? m_createRoomBtn->accessibleName() : QString());
    m_pickerTile->setVisible(pickerWidth() >= PICKER_MIN_WIDTH + m_pickerTile->width() + 10);
    // Centered in the app header, the picker no wider than it gets.
    const int inset = std::max(0, pickerWidth() - m_browseRomCombo->maximumWidth()) / 2;
    row->setContentsMargins(inset, 0, inset, 0);
}

void RollbackLobbyDialog::updateUserChip()
{
    const bool connected = m_client->state() == LobbyClient::ConnectionState::Connected;
    m_userChip->setVisible(connected);
    // Whether the server has challenges can change with the connection.
    scheduleChallengeTrayRefresh();
    if (!connected)
        return;

    QString name = m_username;
    QString country;
    const auto self = m_client->users().constFind(m_client->selfUserId());
    if (self != m_client->users().constEnd())
    {
        name = self->username;
        country = self->anonymous ? QString() : self->country;
    }
    m_userName->setText(name);
    m_userAvatar->setInitial(LobbyTheme::nameInitial(name));
    m_userFlag->setCountry(country);
    m_userFlag->setToolTip(countryTooltip(country));
    const bool moderator = m_client->isModerator();
    m_userFlag->setVisible(!country.isEmpty());
    m_userRoleIcon->setVisible(moderator);
    m_userRole->setText(moderator ? tr("Moderator") : tr("Guest"));
    m_userRole->setStyleSheet(moderator ? QString("color: %1; font-weight: 600;").arg(LobbyTheme::tokens().accentInk.name()) : QString());
}

// ── The launcher ─────────────────────────────────────────────────────
//
// In the app header, always: game selection, or a ticket for a search, a
// spectator session or the room this PC is in.

LobbyButton* RollbackLobbyDialog::makeDropButton(QWidget* parent)
{
    auto* button = new LobbyButton(tr("Drop Game"), LobbyButton::Kind::Alert, parent);
    button->setButtonSize(LobbyButton::Size::Medium);
    button->setIconName(QStringLiteral("stop-circle-line"));
    button->hide();
    connect(button, &QPushButton::clicked, this, &RollbackLobbyDialog::onDropGameClicked);
    return button;
}

QWidget* RollbackLobbyDialog::buildPlayBar()
{
    m_playBar = new QWidget(m_marquee);
    m_playBar->setObjectName("PlayBar");
    m_playBar->setFixedHeight(LAUNCHER_HEIGHT);
    m_playBar->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    // The buttons collapse before the bar can widen the panel.
    m_playBar->setMinimumWidth(1);
    m_playBar->installEventFilter(this);

    auto* outer = new QHBoxLayout(m_playBar);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);
    m_playBarStack = new QStackedWidget(m_playBar);
    m_playBarStack->setMinimumWidth(1);
    outer->addWidget(m_playBarStack, 1);

    // ── Idle: pick a game, then Quick Match or Create Room ──
    auto* idle = new QWidget(m_playBarStack);
    auto* idleLay = new QHBoxLayout(idle);
    idleLay->setContentsMargins(0, 0, 0, 0);
    idleLay->setSpacing(8);

    auto* picker = new BrowseGameCombo(tr("Search your games"), tr("No matching games"), idle);
    m_browseRomCombo = picker;
    picker->setObjectName("BrowseRomCombo");
    picker->setAccessibleName(tr("Game"));
    picker->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    picker->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    picker->setFixedHeight(LAUNCHER_HEIGHT);
    picker->setMinimumWidth(PICKER_MIN_WIDTH);
    picker->setMaximumWidth(440);
    auto* pickerLay = new QHBoxLayout(picker);
    pickerLay->setContentsMargins(5, 0, 32, 0);
    pickerLay->setSpacing(10);
    m_pickerTile = new CartridgeTile(CartridgeTile::Size::Small, picker);
    transparentForMouse(m_pickerTile);
    pickerLay->addWidget(m_pickerTile);

    m_pickerName = new ElidedLabel(Role::Ink, picker);
    m_pickerName->setFont(LobbyTheme::uiFont(13, QFont::Bold));
    m_pickerName->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    transparentForMouse(m_pickerName);
    // Show the full game name on hover when the picker is narrow.
    setToolTipWhenElided(picker, [name = m_pickerName]() { return name->isElided(); });
    pickerLay->addWidget(m_pickerName, 1);
    // Remember the last game picked here — Create Room and Quick Match both key
    // off this combo, so persisting on selection (not just on Create) means the
    // choice survives across sessions however the user proceeds. populateBrowseRoms
    // blocks signals while restoring, so this never fires for the restore itself.
    connect(m_browseRomCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int idx) {
                if (idx < 0 || !m_browseRomCombo->isEnabled()) return;
                const QString name = m_browseRomCombo->itemText(idx);
                if (name.isEmpty()) return;
                QSettings s("RMG-K", "n02");
                s.beginGroup("Lobby/CreateRoom");
                s.setValue("Rom", name);
                s.endGroup();
                refreshSameGameFilter();
            });
    idleLay->addWidget(picker, 1);
    idleLay->addStretch();

    // Creating a room is the main way in; Quick Match is the shortcut beside it.
    m_quickMatchBtn = new LobbyButton(tr("Quick Match"), LobbyButton::Kind::Secondary, idle);
    m_quickMatchBtn->setObjectName("QuickMatchBtn");
    m_quickMatchBtn->setAccessibleName(m_quickMatchBtn->text());
    m_quickMatchBtn->setEnabled(false);
    m_quickMatchBtn->setButtonSize(LobbyButton::Size::Medium);
    m_quickMatchBtn->setPixelLabel(true);
    m_quickMatchBtn->setIconName(QStringLiteral("flashlight-fill"));
    m_quickMatchBtn->setToolTip(
        tr("Pairs you with someone searching for the same game.\n"
           "You can change your frame delay during the warmup."));
    m_createRoomBtn = new LobbyButton(tr("Create Room"), LobbyButton::Kind::Primary, idle);
    m_createRoomBtn->setObjectName("CreateRoomBtn");
    m_createRoomBtn->setAccessibleName(m_createRoomBtn->text());
    m_createRoomBtn->setButtonSize(LobbyButton::Size::Medium);
    m_createRoomBtn->setPixelLabel(true);
    m_createRoomBtn->setIconName(QStringLiteral("add-line"));

    connect(m_quickMatchBtn, &QPushButton::clicked, this, &RollbackLobbyDialog::onQuickMatchClicked);
    connect(m_createRoomBtn, &QPushButton::clicked, this, &RollbackLobbyDialog::onCreateRoomClicked);

    idleLay->addWidget(m_quickMatchBtn, 0, Qt::AlignVCenter);
    idleLay->addWidget(m_createRoomBtn, 0, Qt::AlignVCenter);
    m_playBarStack->addWidget(idle);

    // ── Ticket: searching, watching, or seated in a room ──
    // Never what sets the launcher's least width (the idle page does): short
    // of room its numbers go, then its words elide (refreshTicketFit).
    auto* ticket = new QWidget(m_playBarStack);
    ticket->setMinimumWidth(1);
    ticket->installEventFilter(this);
    m_ticketPage = ticket;
    auto* ticketLay = new QHBoxLayout(ticket);
    ticketLay->setContentsMargins(0, 0, 0, 0);
    ticketLay->setSpacing(ROOM_ACTION_GAP);

    // One group, centered where the idle launcher's is (refreshTicketFit):
    // the badge and words no wider than they are, the numbers straight after
    // them past a rule, then the buttons.
    auto* ticketIdentity = new QWidget(ticket);
    m_ticketIdentity = ticketIdentity;
    auto* identity = new QHBoxLayout(ticketIdentity);
    identity->setContentsMargins(0, 0, 0, 0);
    identity->setSpacing(ticketLay->spacing());
    ticketLay->addWidget(ticketIdentity, 1);
    auto* mark = new QWidget(ticketIdentity);
    mark->setFixedSize(30, 30);
    m_ticketBadge = new IconBadge(30, 8, 16, mark);
    m_ticketSpinner = new Spinner(16, mark);
    m_ticketSpinner->move(7, 7);
    m_ticketSpinner->setVisible(false);
    m_ticketLed = new LedDot(mark);
    m_ticketLed->move(7, 7);
    m_ticketLed->setPulsing(true);
    m_ticketLed->setVisible(false);
    identity->addWidget(mark, 0, Qt::AlignVCenter);

    auto* words = new QVBoxLayout;
    words->setSpacing(1);
    words->setAlignment(Qt::AlignVCenter);
    m_ticketTitle = new QLabel(ticket);
    m_ticketTitle->setFont(LobbyTheme::pixelFont(12, 0.4));
    // Its room above the capitals comes with its words (giveCapsHeadroom).
    m_ticketTitle->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    words->addWidget(m_ticketTitle);
    m_ticketSub = new ElidedLabel(Role::Muted, ticket);
    m_ticketSub->setFont(LobbyTheme::uiFont(11));
    m_ticketSub->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    words->addWidget(m_ticketSub);
    identity->addLayout(words, 1);

    KeyValue first = makeKeyValue(ticket);
    KeyValue second = makeKeyValue(ticket);
    for (KeyValue* kv : { &first, &second })
    {
        kv->value->setFont(LobbyTheme::pixelFont(14));
        kv->box->layout()->setSpacing(1);
    }
    m_ticketValueBoxes[0] = first.box;
    m_ticketValues[0] = first.value;
    m_ticketCaptions[0] = first.caption;
    m_ticketValueBoxes[1] = second.box;
    m_ticketValues[1] = second.value;
    m_ticketCaptions[1] = second.caption;
    m_ticketDivider = makeSeparator("PlayBarDivider", ticket, 26);
    ticketLay->addWidget(m_ticketDivider, 0, Qt::AlignVCenter);
    ticketLay->addWidget(first.box, 0, Qt::AlignVCenter);
    ticketLay->addWidget(second.box, 0, Qt::AlignVCenter);

    m_ticketLeave = new LobbyButton(tr("Leave Room"), LobbyButton::Kind::Danger, ticket);
    m_ticketLeave->setObjectName("PlayBarLeaveRoom");
    m_ticketLeave->setButtonSize(LobbyButton::Size::Medium);
    m_ticketLeave->setIconName(QStringLiteral("logout-box-r-line"));
    m_ticketLeave->hide();
    connect(m_ticketLeave, &QPushButton::clicked, this, &RollbackLobbyDialog::onLeaveRoomClicked);
    ticketLay->addWidget(m_ticketLeave, 0, Qt::AlignVCenter);
    m_ticketDrop = makeDropButton(ticket);
    m_ticketDrop->setObjectName("PlayBarDropGame");
    ticketLay->addWidget(m_ticketDrop, 0, Qt::AlignVCenter);

    m_ticketAction = new LobbyButton(tr("Return to room"), LobbyButton::Kind::Primary, ticket);
    m_ticketAction->setObjectName("PlayBarAction");
    m_ticketAction->setButtonSize(LobbyButton::Size::Medium);
    m_ticketAction->setIconName(QStringLiteral("arrow-right-line"));
    connect(m_ticketAction, &QPushButton::clicked, this, &RollbackLobbyDialog::onPlayBarActionClicked);
    ticketLay->addWidget(m_ticketAction, 0, Qt::AlignVCenter);
    m_playBarStack->addWidget(ticket);

    populateBrowseRoms(); // fill from whatever library we have so far
    // A game starred or unstarred in the ROM list moves in the picker too.
    connect(Widget::RomLibrary::Instance(), &Widget::RomLibrary::Changed, this, [this](const QString& md5)
    {
        for (int i = 0; i < m_browseRomCombo->count(); ++i)
        {
            const QVariantMap game = m_browseRomCombo->itemData(i).toMap();
            if (game.value("md5").toString().compare(md5, Qt::CaseInsensitive) == 0 &&
                m_browseRomCombo->itemData(i, kBrowseGameFavoriteRole).toBool() !=
                    Widget::RomLibrary::Instance()->IsFavorite(md5))
            {
                populateBrowseRoms();
                return;
            }
        }
    });
    return m_playBar;
}

// ── Browse view ──────────────────────────────────────────────────────

LobbyCard* RollbackLobbyDialog::buildBrowseView()
{
    auto* page = new LobbyCard(this);
    page->setObjectName("BrowsePage");
    auto* lay = new QVBoxLayout(page);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(0);

    // ── Live gallery beside the open rooms (or one above the other, the
    //    player's choice), dividing a draggable splitter so each person can
    //    give running games as much of the window as they like. PanelLayout
    //    puts them in order ──
    const bool stacked = QSettings("RMG-K", "n02").value(kBrowseLayoutSetting).toString() == QLatin1String("stacked");
    auto* splitter = new PanelSplitter(stacked ? Qt::Vertical : Qt::Horizontal, page);
    splitter->setDocked(true, 0);
    m_browseSplitter = splitter;
    m_browseSplitter->setChildrenCollapsible(false);

    m_liveGallery = new LiveGallery(this);
    m_liveGallery->setMinimumWidth(276);
    connect(m_liveGallery, &LiveGallery::watchRequested, this, &RollbackLobbyDialog::onMatchWatchRequested);
    connect(m_liveGallery, &LiveGallery::watchInWindowRequested, this, &RollbackLobbyDialog::onMatchWatchInWindowRequested);
    connect(m_liveGallery, &LiveGallery::joinRequested, this, &RollbackLobbyDialog::onRoomJoinRequested);
    connect(m_liveGallery, &LiveGallery::stopWatchingRequested, this, [this](quint64 roomId) {
        const auto room = m_client->rooms().constFind(roomId);
        const quint64 matchId = room != m_client->rooms().constEnd() ? room->matchId : 0;
        if (matchId != 0 && m_viewerHost->has(matchId))
        {
            stopWatchingMatch(matchId);
            return;
        }
        m_pendingSpectate = PendingSpectate{};
        emit spectateStreamClosed(QStringLiteral("stopped"));
    });
    connect(m_liveGallery, &LiveGallery::contextMenuRequested, this, &RollbackLobbyDialog::showAdminRoomMenu);
    connect(m_liveGallery, &LiveGallery::playerMenuRequested, this, &RollbackLobbyDialog::showPlayerMenuForName);
    m_browseSplitter->addWidget(m_liveGallery);

    m_roomsColumn = new RoomsColumn(this);
    m_roomsColumn->setMinimumWidth(220);
    connect(m_roomsColumn, &RoomsColumn::joinRequested, this, &RollbackLobbyDialog::onRoomJoinRequested);
    connect(m_roomsColumn, &RoomsColumn::returnRequested, this, &RollbackLobbyDialog::switchToInRoomView);
    connect(m_roomsColumn, &RoomsColumn::contextMenuRequested, this, &RollbackLobbyDialog::showAdminRoomMenu);
    connect(m_roomsColumn, &RoomsColumn::playerMenuRequested, this, &RollbackLobbyDialog::showPlayerMenuForName);
    m_browseSplitter->addWidget(m_roomsColumn);

    // Both panes grow with the window while keeping their relative sizes.
    m_browseSplitter->setStretchFactor(0, 1);
    m_browseSplitter->setStretchFactor(1, 1);
    m_panelLayout->setBrowse(m_browseSplitter, m_liveGallery, m_roomsColumn);
    m_liveGallery->setFrameless(true);
    m_roomsColumn->setFrameless(true);

    // Over the lists: an idle warning for the room this player is in while
    // they look around, and after the lobby closed it for sitting idle, why.
    auto* idleHolder = new QWidget(page);
    auto* idleLay = new QVBoxLayout(idleHolder);
    idleLay->setContentsMargins(8, 8, 8, 0);
    idleLay->setSpacing(0);
    m_idleBrowseNotice = makeIdleNotice(idleHolder);
    idleLay->addWidget(m_idleBrowseNotice.card);
    idleHolder->setVisible(false);
    lay->addWidget(idleHolder);
    lay->addWidget(m_browseSplitter, 1);

    refreshSameGameFilter();

    // Tick the match durations once a second (the room list only refreshes on
    // events, so the timer keeps the elapsed time live).
    m_matchDurationTimer = new QTimer(this);
    m_matchDurationTimer->setInterval(1000);
    connect(m_matchDurationTimer, &QTimer::timeout, this, &RollbackLobbyDialog::updateMatchDurations);
    m_matchDurationTimer->start();

    return page;
}

// ── In-room view ─────────────────────────────────────────────────────

void RollbackLobbyDialog::buildInRoomView()
{
    auto* page = new QWidget(this);
    auto* lay = new QVBoxLayout(page);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(0);

    // ── Title bar: the room's game and name, the rules that are on under
    //    them, and settings ──
    m_roomBadge = new GameBadge(26, m_roomWindow);
    m_roomWindow->titleLeft()->addWidget(m_roomBadge);
    auto* titleLines = new QVBoxLayout;
    titleLines->setContentsMargins(0, 0, 0, 0);
    titleLines->setSpacing(0);
    titleLines->addStretch(1);
    m_roomTitle = new ElidedLabel(Role::Ink, m_roomWindow);
    m_roomTitle->setFont(LobbyTheme::uiFont(17, QFont::Bold));
    m_roomTitle->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    titleLines->addWidget(m_roomTitle);
    // Opens the room settings too (refreshRoomSummary fills it).
    m_roomSummary = new RoomSummary(m_roomWindow);
    m_roomSummary->setAccessibleName(tr("Room settings"));
    m_roomSummary->setVisible(false);
    titleLines->addWidget(m_roomSummary);
    titleLines->addStretch(1);
    m_roomWindow->titleLeft()->addLayout(titleLines, 1);
    setToolTipWhenElided(m_roomBadge, [this]() {
        return m_roomTitle->isElided() || !m_roomTitle->text().contains(m_currentRoomGame);
    });

    auto* roomView = makeListViewSwitch(m_roomWindow);
    roomView->setObjectName("RoomListButton");
    roomView->setAccessibleName(tr("List view"));
    roomView->setToolTip(tr("Card or list view"));
    roomView->setChecked(QSettings("RMG-K", "n02").value(kRoomListSetting, false).toBool());
    connect(roomView, &QCheckBox::toggled, this, [this](bool list) {
        QSettings("RMG-K", "n02").setValue(kRoomListSetting, list);
        m_roomWindow->setListMode(list);
    });
    m_roomWindow->titleRight()->addWidget(roomView);

    m_roomSettingsButton = new IconButton(QStringLiteral("settings-3-line"), kHeaderIconSide, m_roomWindow);
    m_roomSettingsButton->setObjectName("RoomSettingsButton");
    m_roomSettingsButton->setToolTip(tr("Room settings"));
    m_roomSettingsButton->setAccessibleName(tr("Room settings"));
    // The way in from the keyboard to everything the room's settings hold.
    m_roomSettingsButton->setFocusPolicy(Qt::TabFocus);
    m_roomWindow->titleRight()->addWidget(m_roomSettingsButton);

    // ── Match status and clock in a popped-out room, away from the app header ──
    m_matchBanner = new LobbyCard(page);
    m_matchBanner->setObjectName("MatchBanner");
    m_matchBanner->setFixedHeight(46);
    auto* bannerLay = new QHBoxLayout(m_matchBanner);
    bannerLay->setContentsMargins(12, 4, 12, 4);
    bannerLay->setSpacing(12);
    m_matchLed = new LedDot(m_matchBanner);
    m_matchLed->setObjectName("MatchBannerLed");
    m_matchLed->setPulsing(true);
    bannerLay->addWidget(m_matchLed, 0, Qt::AlignVCenter);
    auto* bannerWords = new QVBoxLayout;
    bannerWords->setSpacing(2);
    bannerWords->setAlignment(Qt::AlignVCenter);
    auto* bannerHead = new QHBoxLayout;
    bannerHead->setSpacing(10);
    m_matchTitle = new ElidedLabel(Role::Accent, m_matchBanner);
    m_matchTitle->setObjectName("MatchBannerTitle");
    m_matchTitle->setFont(LobbyTheme::pixelFont(14, 0.4));
    bannerHead->addWidget(m_matchTitle);
    m_matchClock = new ElidedLabel(Role::Ink, m_matchBanner);
    m_matchClock->setObjectName("MatchBannerClock");
    m_matchClock->setFont(LobbyTheme::pixelFont(14, 0.4));
    m_matchClock->setVisible(false);
    bannerHead->addWidget(m_matchClock);
    bannerHead->addStretch(1);
    bannerWords->addLayout(bannerHead);
    m_matchSub = new ElidedLabel(Role::Muted, m_matchBanner);
    m_matchSub->setObjectName("MatchBannerSubtitle");
    m_matchSub->setFont(LobbyTheme::uiFont(11));
    m_matchSub->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    bannerWords->addWidget(m_matchSub);
    bannerLay->addLayout(bannerWords, 1);
    m_matchBanner->setVisible(false);
    auto* rosterBody = new QVBoxLayout;
    rosterBody->setContentsMargins(8, 6, 8, 6);
    rosterBody->setSpacing(6);
    lay->addLayout(rosterBody, 1);
    rosterBody->addWidget(m_matchBanner);
    // The lobby's warning before it closes this room or its match for
    // sitting idle, under the banner where it can't be missed.
    m_idleRoomNotice = makeIdleNotice(page);
    rosterBody->addWidget(m_idleRoomNotice.card);

    // ── Seats: a port card each, sharing the width ──
    auto* seatsBox = new QWidget(page);
    m_seatsBox = seatsBox;
    auto* seatsLay = new QHBoxLayout(seatsBox);
    seatsLay->setContentsMargins(0, 0, 0, 0);
    seatsLay->setSpacing(6);
    for (int i = 0; i < 4; ++i)
    {
        buildSeatRow(m_seats[i], i + 1, seatsBox);
        seatsLay->addWidget(m_seats[i].row, 1);
        renderSeatEmpty(m_seats[i]);
    }
    rosterBody->addWidget(seatsBox, 1);

    // ── Your delay: on your own port, in place of the delay it shows
    //    (placeDelayControl puts it there) ──
    m_delayControl = new DelayControl(tr("Delay"), tr("Auto"), seatsBox);
    m_delayControl->hide();
    m_delayStepper = m_delayControl->stepper();
    m_delayStepper->setObjectName("DelayStepper");
    m_delayStepper->setAccessibleName(tr("Your input delay"));
    m_delayAutoCheck = m_delayControl->autoChip();
    m_delayAutoCheck->setObjectName("DelayAutoSwitch");
    m_delayAutoCheck->setChecked(m_delayAuto);
    m_delayStepper->setProperty("originalTip", tr("Higher delay means fewer rollbacks but more input latency.\n"
        "Recommended: 2 for ~80ms RTT, 3-4 for ~150ms RTT.\n"
        "Each player sets their own."));

    // ── Room settings, behind the gear and the line under the room's name:
    //    the game settings, this session's switches, prediction, seats and
    //    who can join ──
    m_roomSettingsPanel = new DropPanel(m_roomWindow);
    m_roomSettingsPanel->setObjectName("RoomSettingsPanel");
    m_roomSettingsPanel->setFixedWidth(344);
    QWidget* panelBody = m_roomSettingsPanel->body();
    auto* panelLay = new QVBoxLayout(panelBody);
    panelLay->setContentsMargins(14, 7, 14, 9);
    panelLay->setSpacing(6);
    // For anyone but the host: who sets what's here.
    auto* hostSetRow = new QHBoxLayout;
    hostSetRow->setSpacing(5);
    m_roomSettingsLock = new IconLabel(QStringLiteral("lock-line"), Role::Muted, 12, panelBody);
    m_roomSettingsLock->setVisible(false);
    hostSetRow->addWidget(m_roomSettingsLock, 0, Qt::AlignTop);
    m_roomSettingsHint = new QLabel(panelBody);
    m_roomSettingsHint->setFont(LobbyTheme::uiFont(11));
    m_roomSettingsHint->setProperty("role", "muted");
    m_roomSettingsHint->setWordWrap(true);
    hostSetRow->addWidget(m_roomSettingsHint, 1);
    panelLay->addLayout(hostSetRow);

    // Game settings: a preset of the game's options packs, or the host's own
    // set. Shown once the room's game is known to have some.
    m_gameSettingsRow = new QWidget(panelBody);
    m_gameSettingsRow->setObjectName("GameSettingsRow");
    auto* gameSettingsLay = new QVBoxLayout(m_gameSettingsRow);
    gameSettingsLay->setContentsMargins(0, 0, 0, 4);
    gameSettingsLay->setSpacing(6);
    gameSettingsLay->addWidget(makeFieldLabel(tr("Game settings"), m_gameSettingsRow));
    auto* gameSettingsPick = new QHBoxLayout;
    gameSettingsPick->setSpacing(8);
    m_gameSettingsCombo = new GameSettingsCombo(m_gameSettingsRow);
    connect(m_gameSettingsCombo, &GameSettingsCombo::entriesChanged, this, &RollbackLobbyDialog::onSavedGameSettingsChanged);
    m_gameSettingsCombo->setObjectName("GameSettingsCombo");
    m_gameSettingsCombo->setMinimumHeight(28);
    m_gameSettingsCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_gameSettingsCombo->setMinimumContentsLength(10);
    m_gameSettingsCombo->setAccessibleName(tr("Game settings"));
    gameSettingsPick->addWidget(m_gameSettingsCombo, 1);
    m_gameSettingsButton = new LobbyButton(tr("Customize..."), LobbyButton::Kind::Secondary, m_gameSettingsRow);
    m_gameSettingsButton->setObjectName("GameSettingsButton");
    m_gameSettingsButton->setButtonSize(LobbyButton::Size::Small);
    gameSettingsPick->addWidget(m_gameSettingsButton);
    gameSettingsLay->addLayout(gameSettingsPick);
    m_gameSettingsRow->setVisible(false);
    panelLay->addWidget(m_gameSettingsRow);
    // Arrow keys on the closed list pick each entry on the way, so only the
    // one the host stops on goes to the server.
    m_gameSettingsPick = new QTimer(this);
    m_gameSettingsPick->setSingleShot(true);
    m_gameSettingsPick->setInterval(400);
    connect(m_gameSettingsPick, &QTimer::timeout, this, [this]() {
        onGameSettingsPicked(m_gameSettingsCombo->currentIndex());
    });
    connect(m_gameSettingsCombo, QOverload<int>::of(&QComboBox::activated), m_gameSettingsPick, QOverload<>::of(&QTimer::start));
    connect(m_gameSettingsButton, &QPushButton::clicked, this, &RollbackLobbyDialog::openGameSettings);
    m_gameOptionsResync = new QTimer(this);
    m_gameOptionsResync->setSingleShot(true);
    m_gameOptionsResync->setInterval(3000);
    connect(m_gameOptionsResync, &QTimer::timeout, this, &RollbackLobbyDialog::onGameOptionsResyncTimeout);

    // This session's switches, as check boxes with their words: your own
    // replay, then the host's room options.
    const auto makeRuleBox = [panelBody](const QString& text, const char* name) {
        auto* box = new QCheckBox(text, panelBody);
        box->setObjectName(QString::fromLatin1(name));
        box->setProperty("roomRule", true);
        box->setFont(LobbyTheme::uiFont(12));
        box->setCursor(Qt::PointingHandCursor);
        return box;
    };
    // Under a box, lined up with its words.
    const auto makeRuleNote = [panelBody]() {
        auto* note = new QLabel(panelBody);
        note->setFont(LobbyTheme::uiFont(11));
        note->setProperty("role", "muted");
        note->setWordWrap(true);
        note->setContentsMargins(22, 0, 0, 0);
        note->setVisible(false);
        return note;
    };

    // Per-player local saving, independent of the host's Live Replay choice.
    // Editable before the match and initialized from the cap-aware default.
    m_recordCheck = makeRuleBox(tr("Record session"), "RecordBox");
    const bool recordingDefault = CoreGetKailleraEffectiveRecordingDefault();
    n02_kaillera_recording_enabled = recordingDefault;
    m_recordCheck->setChecked(recordingDefault);
    connect(m_recordCheck, &QCheckBox::toggled, this, [this](bool checked) {
        refreshRoomSummary();
        n02_kaillera_recording_enabled = checked;
    });
    panelLay->addWidget(m_recordCheck);

    // The same for .rmgr match recordings, while that feature is on.
    m_rmgrRecordCheck = makeRuleBox(tr("Record match replays"), "RmgrRecordBox");
    m_rmgrRecordCheck->setChecked(true);
    m_rmgrRecordCheck->setVisible(CoreSettingsGetBoolValue(SettingsID::Replay_MatchRecordingEnabled));
    connect(m_rmgrRecordCheck, &QCheckBox::toggled, this, [](bool checked) {
        CoreSetReplayRecordingForSession(checked);
    });
    // The feature can be turned on or off in Settings while this is open.
    connect(qApp, &QGuiApplication::focusWindowChanged, m_rmgrRecordCheck, [this]() {
        m_rmgrRecordCheck->setVisible(CoreSettingsGetBoolValue(SettingsID::Replay_MatchRecordingEnabled));
    });
    panelLay->addWidget(m_rmgrRecordCheck);

    // Broadcast replay bytes to the server without requiring a local file.
    m_broadcastCheck = makeRuleBox(tr("Allow spectators"), "LiveReplayBox");
    m_broadcastCheck->setChecked(liveReplayPreference());
    connect(m_broadcastCheck, &QCheckBox::toggled, this, [this](bool checked) {
        if (m_suppressSettingsSignal) return;
        updateRecordingControls();
        if (m_currentRoomId != 0 && m_client && m_currentRoomHostId == m_client->selfUserId())
        {
            QSettings settings("RMG-K", "n02");
            settings.setValue("RollbackLobby/LiveReplayEnabled", checked);
            m_client->updateRoomLiveReplay(checked);
        }
    });
    panelLay->addWidget(m_broadcastCheck);

    // Off in a new room, unless the last room made for its game had it on.
    // The server repeats the host and waiting checks.
    m_lateJoinCheck = makeRuleBox(tr("Allow joins after start"), "LateJoinBox");
    m_lateJoinCheck->setVisible(false);
    connect(m_lateJoinCheck, &QCheckBox::toggled, this, [this](bool checked) {
        refreshRoomSummary();
        if (m_suppressSettingsSignal) return;
        if (m_currentRoomId == 0 || !m_client || m_currentRoomHostId != m_client->selfUserId())
            return;
        m_client->updateRoomLateJoin(checked);
        rememberRoomChoices({ { QStringLiteral("LateJoin"), checked } });
    });
    panelLay->addWidget(m_lateJoinCheck);

    // Off in a new room, so the match starts from a blank save, unless the last
    // room made for its game used a save that can still be picked. The server
    // repeats the host and waiting checks.
    m_saveDataCheck = makeRuleBox(tr("Sync save data"), "SaveDataBox");
    m_saveDataCheck->setVisible(false);
    connect(m_saveDataCheck, &QCheckBox::toggled, this, [this](bool checked) {
        refreshRoomSummary();
        if (m_suppressSettingsSignal) return;
        if (m_currentRoomId == 0 || !m_client || m_currentRoomHostId != m_client->selfUserId())
            return;
        // While the game settings need a blank save there's nothing to pick
        // yet: the room starts on a blank one, and Change... picks once they don't.
        if (checked && !m_hostSaveChoice && !blankSaveGameOptions().isEmpty())
        {
            m_hostSaveChoice = StartingSaveDialog::pickAgain(QStringLiteral("blank"), QString(), false, QString(), QString());
            m_matchSaveFromPick = false;
        }
        if (checked && !m_hostSaveChoice && !pickStartingSave())
        {
            m_suppressSettingsSignal = true;
            m_saveDataCheck->setChecked(false);
            m_suppressSettingsSignal = false;
            return;
        }
        if (checked)
            publishHostSaveChoice();
        else
            m_client->updateRoomSaveData(false);
        rememberRoomChoices({ { QStringLiteral("SaveData"), checked } });
    });
    panelLay->addWidget(m_saveDataCheck);
    // Why it's off while the game settings need a blank save.
    m_saveDataLockNote = makeRuleNote();
    panelLay->addWidget(m_saveDataLockNote);
    // During a match, why none of them can be changed.
    m_sessionLockNote = makeRuleNote();
    m_sessionLockNote->setContentsMargins(0, 0, 0, 0);
    m_sessionLockNote->setText(tr("Can't be changed during a match."));
    panelLay->addWidget(m_sessionLockNote);

    // The room's own settings, each word beside what it sets.
    auto* formRule = new QFrame(panelBody);
    formRule->setObjectName("FieldRule");
    panelLay->addSpacing(4);
    panelLay->addWidget(formRule);
    panelLay->addSpacing(4);
    QLabel* predictionLabel = makeFieldLabel(tr("Prediction"), panelBody);
    m_roomNameBox = new QWidget(panelBody);
    QLabel* nameLabel = makeFieldLabel(tr("Room name"), m_roomNameBox);
    m_roomSizeBox = new QWidget(panelBody);
    QLabel* sizeLabel = makeFieldLabel(tr("Players", "how many seats the room has"), m_roomSizeBox);
    m_joinLimitsBox = new QWidget(panelBody);
    QLabel* joinLabel = makeFieldLabel(tr("Who can join"), m_joinLimitsBox);
    constexpr int formGap = 12;
    const int labelWidth = std::max({ predictionLabel->sizeHint().width(), nameLabel->sizeHint().width(),
                                      sizeLabel->sizeHint().width(), joinLabel->sizeHint().width() });
    for (QLabel* label : { predictionLabel, nameLabel, sizeLabel, joinLabel })
        label->setFixedWidth(labelWidth);

    auto* predictionRow = new QHBoxLayout;
    predictionRow->setSpacing(formGap);
    predictionRow->addWidget(predictionLabel);
    m_predictionStepper = new FrameStepper(1, 9, panelBody);
    m_predictionStepper->setObjectName("PredictionStepper");
    m_predictionStepper->setAccessibleName(tr("Rollback prediction"));
    m_predictionStepper->setChipLabels(tr("Default"), tr("Custom"));
    m_predictionStepper->setValue(kDefaultPredictionWindow);
    predictionRow->addWidget(m_predictionStepper, 1);
    panelLay->addLayout(predictionRow);
    m_predictionStepper->setProperty("originalTip", tr("Maximum frames the rollback engine may predict ahead.\n"
        "Higher prediction tolerates longer network stalls but can produce larger rollbacks."));

    // The room's name: the host renames it, sent once the edit is finished
    // (Enter, or leaving the field), never per keystroke.
    auto* nameRow = new QHBoxLayout(m_roomNameBox);
    nameRow->setContentsMargins(0, 2, 0, 0);
    nameRow->setSpacing(formGap);
    nameRow->addWidget(nameLabel);
    m_roomNameEdit = new QLineEdit(m_roomNameBox);
    m_roomNameEdit->setObjectName("RoomNameEdit");
    m_roomNameEdit->setMaxLength(48); // as in Create Room
    m_roomNameEdit->setFont(LobbyTheme::uiFont(12));
    m_roomNameEdit->setAccessibleName(tr("Room name"));
    m_roomNameEdit->installEventFilter(this);
    nameRow->addWidget(m_roomNameEdit, 1);
    m_roomNameBox->setVisible(false);
    panelLay->addWidget(m_roomNameBox);
    connect(m_roomNameEdit, &QLineEdit::editingFinished, this, &RollbackLobbyDialog::commitRoomName);
    // No room state since the name was sent (the server dropped it, or the
    // connection did): show the room's name again.
    m_roomNameResync = new QTimer(this);
    m_roomNameResync->setSingleShot(true);
    m_roomNameResync->setInterval(3000);
    connect(m_roomNameResync, &QTimer::timeout, this, [this]() {
        m_sentRoomName.clear();
        updateRoomNameControls();
    });

    // Seats: the host adds or takes some away while the room waits.
    auto* sizeLay = new QVBoxLayout(m_roomSizeBox);
    sizeLay->setContentsMargins(0, 2, 0, 0);
    sizeLay->setSpacing(4);
    auto* sizeRow = new QHBoxLayout;
    sizeRow->setSpacing(formGap);
    sizeRow->addWidget(sizeLabel);
    auto* sizeSeg = new QFrame(m_roomSizeBox);
    sizeSeg->setObjectName("Seg");
    auto* sizeSegLay = new QHBoxLayout(sizeSeg);
    sizeSegLay->setContentsMargins(3, 3, 3, 3);
    sizeSegLay->setSpacing(3);
    m_roomSizeGroup = new QButtonGroup(this);
    for (int seats = 2; seats <= 4; ++seats)
    {
        auto* button = new QPushButton(QString::number(seats), sizeSeg);
        button->setObjectName(QString("RoomSizeSeg%1").arg(seats));
        button->setProperty("seg", true);
        button->setCheckable(true);
        button->setAutoDefault(false);
        button->setCursor(Qt::PointingHandCursor);
        button->setFont(LobbyTheme::uiFont(12, QFont::DemiBold));
        m_roomSizeGroup->addButton(button, seats);
        sizeSegLay->addWidget(button);
    }
    sizeRow->addWidget(sizeSeg);
    sizeRow->addStretch(1);
    sizeLay->addLayout(sizeRow);
    m_roomSizeHint = new QLabel(m_roomSizeBox);
    m_roomSizeHint->setFont(LobbyTheme::uiFont(11));
    m_roomSizeHint->setProperty("role", "muted");
    m_roomSizeHint->setWordWrap(true);
    m_roomSizeHint->setContentsMargins(labelWidth + formGap, 0, 0, 0);
    sizeLay->addWidget(m_roomSizeHint);
    m_roomSizeBox->setVisible(false);
    panelLay->addWidget(m_roomSizeBox);
    connect(m_roomSizeGroup, &QButtonGroup::idClicked, this, [this](int seats) {
        if (m_currentRoomId == 0 || !m_client || m_currentRoomHostId != m_client->selfUserId())
            return;
        m_client->updateRoomMaxPlayers(seats);
    });

    auto* limitsLay = new QVBoxLayout(m_joinLimitsBox);
    limitsLay->setContentsMargins(0, 2, 0, 0);
    limitsLay->setSpacing(6);
    m_joinLimitsRow = new QHBoxLayout;
    m_joinLimitsRow->setSpacing(formGap);
    m_joinLimitsRow->addWidget(joinLabel);
    m_joinPingCombo = new LobbyComboBox(m_joinLimitsBox);
    m_joinPingCombo->setObjectName("JoinPingCombo");
    CreateRoomDialog::fillPingLimitCombo(m_joinPingCombo);
    m_joinPingCombo->setAccessibleName(tr("Who can join"));
    m_joinLimitsRow->addWidget(m_joinPingCombo, 1);
    limitsLay->addLayout(m_joinLimitsRow);
    m_wiredOnlyRow = new QWidget(m_joinLimitsBox);
    auto* wiredRow = new QHBoxLayout(m_wiredOnlyRow);
    wiredRow->setContentsMargins(labelWidth + formGap, 0, 0, 0);
    m_wiredOnlyCheck = new QCheckBox(tr("Wired only"), m_wiredOnlyRow);
    m_wiredOnlyCheck->setObjectName("WiredOnlyBox");
    m_wiredOnlyCheck->setProperty("roomRule", true);
    m_wiredOnlyCheck->setFont(LobbyTheme::uiFont(12));
    m_wiredOnlyCheck->setCursor(Qt::PointingHandCursor);
    wiredRow->addWidget(m_wiredOnlyCheck);
    wiredRow->addStretch(1);
    limitsLay->addWidget(m_wiredOnlyRow);
    m_joinLimitsBox->setVisible(false);
    panelLay->addWidget(m_joinLimitsBox);

    connect(m_roomSettingsButton, &QToolButton::clicked, this, [this]() {
        m_roomSettingsPanel->toggleBelow(m_roomSettingsButton);
    });
    m_roomSettingsPanel->addTrigger(m_roomSummary);
    connect(m_roomSummary, &QAbstractButton::clicked, this, [this]() {
        m_roomSettingsPanel->toggleBelow(m_roomSettingsButton);
    });
    const auto publishJoinLimits = [this]() {
        if (m_suppressSettingsSignal || m_currentRoomId == 0 || !m_client ||
            m_currentRoomHostId != m_client->selfUserId())
            return;
        // A limit the lobby turned off goes as unset (LobbyClient sees to it).
        m_client->updateRoomJoinLimits(m_joinPingCombo->currentData().toInt(), m_wiredOnlyCheck->isChecked());
    };
    connect(m_joinPingCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, publishJoinLimits);
    connect(m_wiredOnlyCheck, &QCheckBox::toggled, this, publishJoinLimits);

    // Which save the match starts from; during and after a match, how the
    // game's save stands and the buttons to keep a copy. At the foot of the
    // room, over the action bar, under the seats and the chat.
    m_saveDataRow = new QWidget(m_roomWindow);
    m_saveDataRow->setObjectName("RoomSaveDataRow");
    // Its width never holds the room open: a panel the room has just been
    // put in would otherwise be held to the width it had wherever it was.
    m_saveDataRow->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    auto* saveSection = new QVBoxLayout(m_saveDataRow);
    saveSection->setContentsMargins(0, 0, 0, 0);
    saveSection->setSpacing(0);
    auto* saveRule = new QFrame(m_saveDataRow);
    saveRule->setObjectName("FieldRule");
    saveSection->addWidget(saveRule);
    auto* saveRow = new QHBoxLayout;
    saveSection->addLayout(saveRow);
    saveRow->setContentsMargins(12, 4, 12, 4);
    saveRow->setSpacing(8);
    m_saveDataNote = new QLabel(m_saveDataRow);
    m_saveDataNote->setObjectName("SaveDataNote");
    m_saveDataNote->setFont(LobbyTheme::uiFont(12));
    m_saveDataNote->setTextFormat(Qt::RichText);
    m_saveDataNote->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_saveDataNote->setWordWrap(true);
    saveRow->addWidget(m_saveDataNote, 1);
    m_saveDataChangeBtn = new LobbyButton(tr("Change..."), LobbyButton::Kind::Secondary, m_saveDataRow);
    m_saveDataChangeBtn->setObjectName("SaveDataChangeBtn");
    m_saveDataChangeBtn->setButtonSize(LobbyButton::Size::Small);
    m_saveDataChangeBtn->setIconName(QStringLiteral("edit-line"));
    // Its tip follows the room (updateSaveDataControls).
    connect(m_saveDataChangeBtn, &QPushButton::clicked, this, [this]() {
        if (pickStartingSave())
            publishHostSaveChoice();
    });
    saveRow->addWidget(m_saveDataChangeBtn);
    m_saveDataSaveAsBtn = new LobbyButton(tr("Save As..."), LobbyButton::Kind::Secondary, m_saveDataRow);
    m_saveDataSaveAsBtn->setObjectName("SaveDataSaveAsBtn");
    m_saveDataSaveAsBtn->setButtonSize(LobbyButton::Size::Small);
    m_saveDataSaveAsBtn->setIconName(QStringLiteral("file-copy-line"));
    connect(m_saveDataSaveAsBtn, &QPushButton::clicked, this, &RollbackLobbyDialog::saveMatchSaveAs);
    saveRow->addWidget(m_saveDataSaveAsBtn);
    m_saveDataKeepCheck = new ToggleSwitch(tr("Keep updated"), m_saveDataRow);
    m_saveDataKeepCheck->setObjectName("SaveDataKeepSwitch");
    m_saveDataKeepCheck->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    connect(m_saveDataKeepCheck, &QCheckBox::toggled, this, [this](bool checked) {
        if (m_suppressSettingsSignal) return;
        if (checked && m_keepCopyFile.isEmpty() && !m_matchSave)
        {
            // Before the first match there's nothing to write yet: the file
            // is picked now, and the match's save goes in when it starts
            // (beginMatchSave), so it's kept from the start.
            SaveNetplaySaveDialog dialog(m_currentRoomGame, QString(), true, roomDialogParent());
            dialog.setCoverPath(coverPathForMd5(m_currentRoomMd5));
            dialog.setBeforeMatch();
            if (dialog.exec() == QDialog::Accepted && dialog.keepUpdated())
            {
                m_keepCopyFile = dialog.filePath();
                m_keepCopyFromPick = false;
                m_keepCopyHolds.reset();
                m_keepCopyOfMatch = false;
                m_keepCopyEnabled = true;
                // The match may have started while the dialog was open.
                if (m_matchSaveActive && writeMatchSave(m_keepCopyFile))
                    m_keepCopyThisMatch = true;
            }
        }
        else if (checked && m_keepCopyFile.isEmpty())
        {
            m_keepCopyEnabled = true;
            saveMatchSaveAs();
            if (m_keepCopyFile.isEmpty())
                m_keepCopyEnabled = false;
        }
        else
        {
            m_keepCopyEnabled = checked;
            // A file the last (or running) match has no part in keeps what
            // it holds: the save the host picked since, or the progress from
            // before a match the game settings started blank. Only Save As
            // writes over it.
            const bool matchGoesInFile = m_matchSaveFromPick || m_keepCopyOfMatch || !m_keepCopyHolds;
            if (checked && m_matchSave && matchGoesInFile)
                writeMatchSave(m_keepCopyFile);
            // Turned on during the match: this match's saves go to the file.
            if (m_matchSaveActive)
                m_keepCopyThisMatch = checked && matchGoesInFile;
            rememberKeepUpdated();
            // Between matches: the host's next match starts from it.
            if (checked)
                followKeptFile();
        }
        updateSaveDataControls();
    });
    saveRow->addWidget(m_saveDataKeepCheck);
    m_saveDataRow->setVisible(false);
    updateRecordingControls();

    // Delay is local to each player and is published for the seat display.
    const auto delayEdited = [this]() {
        if (m_currentRoomId == 0) return;
        m_delayAuto = m_delayStepper->isAutomatic();
        {
            const QSignalBlocker blocker(m_delayAutoCheck);
            m_delayAutoCheck->setChecked(m_delayAuto);
        }
        if (CoreSettingsGetBoolValue(SettingsID::Rollback_RememberInputDelay))
        {
            QSettings settings("RMG-K", "n02");
            settings.setValue("RollbackLobby/LastInputDelay", m_delayAuto ? -1 : m_delayStepper->value());
        }
        applyLocalFrameDelay(true);
        refreshSettingHints();
    };
    connect(m_delayStepper, &FrameStepper::edited, this, delayEdited);
    connect(m_delayAutoCheck, &QCheckBox::toggled, this, [this, delayEdited](bool automatic) {
        m_delayStepper->setAutomatic(automatic);
        delayEdited();
    });

    // Prediction is authoritative room state. The server repeats the host check
    // so enabling this widget in a modified client cannot grant permission.
    connect(m_predictionStepper, &FrameStepper::edited, this, [this]() {
        if (m_currentRoomId == 0) return;
        m_predictionAuto = m_predictionStepper->isAutomatic();
        if (m_predictionAuto)
            m_predictionStepper->setValue(kDefaultPredictionWindow);
        applyRoomPrediction(true);
    });

    // Keep navigation anchored when the room status appears or changes.
    m_roomActions = new RoomActionBar(this);
    auto* actions = new QWidget(m_roomActions);
    m_roomCommands = actions;
    actions->setObjectName("RoomActions");
    actions->installEventFilter(this);
    auto* actionRow = new QHBoxLayout(actions);
    actionRow->setContentsMargins(0, 0, 0, 0);
    actionRow->setSpacing(ROOM_ACTION_GAP);
    m_roomActions->layout()->addWidget(actions);

    m_browseRoomsBtn = new LobbyButton(tr("Browse rooms"), LobbyButton::Kind::Secondary, actions);
    m_browseRoomsBtn->setObjectName("PlayBarBrowseRooms");
    m_browseRoomsBtn->setAccessibleName(m_browseRoomsBtn->text());
    m_browseRoomsBtn->setButtonSize(LobbyButton::Size::Medium);
    m_browseRoomsBtn->setIconName(QStringLiteral("arrow-left-s-line"));
    connect(m_browseRoomsBtn, &QPushButton::clicked, this, &RollbackLobbyDialog::switchToRoomsView);
    actionRow->addWidget(m_browseRoomsBtn);

    m_whySpinner = new Spinner(18, actions);
    m_whySpinner->setVisible(false);
    actionRow->addWidget(m_whySpinner);
    m_whyBadge = new IconBadge(20, 10, 13, actions);
    m_whyBadge->setVisible(false);
    actionRow->addWidget(m_whyBadge);
    // One line on why we're waiting; the rest of the story is in its tooltip.
    m_whyTitle = new ElidedLabel(Role::Ink2, actions);
    m_whyTitle->setFont(LobbyTheme::uiFont(12));
    m_whyTitle->hide();
    actionRow->addWidget(m_whyTitle);
    actionRow->addStretch(1);

    m_lagStatsBtn = new LobbyButton(tr("Lag Stats"), LobbyButton::Kind::Secondary, actions);
    m_lagStatsBtn->setObjectName("LagStatsBtn");
    m_lagStatsBtn->setAccessibleName(m_lagStatsBtn->text());
    m_lagStatsBtn->setButtonSize(LobbyButton::Size::Medium);
    m_lagStatsBtn->setIconName(QStringLiteral("pulse-line"));
    m_lagStatsBtn->setToolTip(tr("See who is holding the match up: every player's frame rate, frame time, waits and ping. Or type /lagstat in the chat."));
    connect(m_lagStatsBtn, &QPushButton::clicked, this, &RollbackLobbyDialog::showLagStats);
    actionRow->addWidget(m_lagStatsBtn);

    m_leaveBtn = new LobbyButton(tr("Leave Room"), LobbyButton::Kind::Danger, actions);
    m_leaveBtn->setObjectName("LeaveBtn");
    m_leaveBtn->setButtonSize(LobbyButton::Size::Medium);
    m_leaveBtn->setIconName(QStringLiteral("logout-box-r-line"));
    connect(m_leaveBtn, &QPushButton::clicked, this, &RollbackLobbyDialog::onLeaveRoomClicked);
    connect(m_roomWindow->closeButton(), &QToolButton::clicked, m_leaveBtn, &QPushButton::click);
    actionRow->addWidget(m_leaveBtn);

    m_dropBtn = makeDropButton(actions);
    m_dropBtn->setObjectName("DropBtn");
    actionRow->addWidget(m_dropBtn);

    m_backToGameBtn = new LobbyButton(tr("Back to Game"), LobbyButton::Kind::Primary, actions);
    m_backToGameBtn->setObjectName("BackToGameBtn");
    m_backToGameBtn->setButtonSize(LobbyButton::Size::Medium);
    m_backToGameBtn->setIconName(QStringLiteral("gamepad-line"));
    m_backToGameBtn->hide();
    connect(m_backToGameBtn, &QPushButton::clicked, this, &RollbackLobbyDialog::gameWindowRequested);
    actionRow->addWidget(m_backToGameBtn);

    m_startBtn = new LobbyButton(tr("Start alone"), LobbyButton::Kind::Primary, actions);
    m_startBtn->setObjectName("StartGameBtn");
    m_startBtn->setEnabled(false);
    m_startBtn->setButtonSize(LobbyButton::Size::Medium);
    m_startBtn->setPixelLabel(true);
    m_startBtn->setIconName(QStringLiteral("play-fill"));
    // Keep the rightmost action the same width when browsing and returning.
    const int aloneWidth = m_startBtn->sizeHint().width();
    m_startBtn->setText(tr("Start Game"));
    const int actionWidth = std::max({aloneWidth, m_startBtn->sizeHint().width(), m_createRoomBtn->sizeHint().width(),
                                      m_ticketAction->sizeHint().width(), m_backToGameBtn->sizeHint().width()});
    m_startBtn->setMinimumWidth(actionWidth);
    m_backToGameBtn->setMinimumWidth(actionWidth);
    connect(m_startBtn, &QPushButton::clicked, this, &RollbackLobbyDialog::onStartGameClicked);
    actionRow->addWidget(m_startBtn);

    m_roomWatchBtn = new LobbyButton(tr("Spectate"), LobbyButton::Kind::Primary, actions);
    m_roomWatchBtn->setObjectName("RoomSpectateBtn");
    m_roomWatchBtn->setButtonSize(LobbyButton::Size::Medium);
    m_roomWatchBtn->setPixelLabel(true);
    m_roomWatchBtn->setIconName(QStringLiteral("eye-line"));
    m_roomWatchBtn->hide();
    connect(m_roomWatchBtn, &QPushButton::clicked, this, [this]() {
        requestWatch(m_currentRoomId, true);
    });
    actionRow->addWidget(m_roomWatchBtn);

    m_roomWindow->setBody(page, seatsBox, m_saveDataRow, m_roomActions);
    connect(m_roomWindow, &RoomWindow::widthClassChanged, this, &RollbackLobbyDialog::fitSaveDataButtons);
    fitSaveDataButtons();
    m_roomWindow->setListMode(roomView->isChecked());
}

void RollbackLobbyDialog::fitSaveDataButtons()
{
    // By the room's whole width: the save data row runs under the chat too.
    const bool narrow = m_roomWindow->isNarrow();
    const std::pair<LobbyButton*, QString> buttons[] = {
        { m_saveDataChangeBtn, tr("Change...") }, { m_saveDataSaveAsBtn, tr("Save As...") },
    };
    for (const auto& [button, text] : buttons)
    {
        button->setText(narrow ? QString() : text);
        button->setAccessibleName(text);
        button->updateGeometry();
    }
    updateSaveDataControls();
}

void RollbackLobbyDialog::fitRoomActions()
{
    // The room panel can be narrow, beside the other panels.
    const bool compact = m_roomCommands->width() < 596;
    m_browseRoomsBtn->setToolTip(compact ? tr("Browse rooms") : QString());
    for (auto* button : { m_lagStatsBtn, m_browseRoomsBtn })
        button->setText(compact ? QString() : button->accessibleName());
}

// ── Port cards ───────────────────────────────────────────────────────

void RollbackLobbyDialog::buildSeatRow(SeatRow& s, int slotIdx, QWidget* parent)
{
    s.slot = slotIdx;
    s.row = new PortCard(slotIdx, parent);

    // Drag grip — only shown to the host while the room is waiting (toggled in
    // onRoomStateChanged). Dragging the card's header, or the grip, onto another
    // seat swaps the two players; the header's buttons take their own clicks.
    s.row->dragArea()->installEventFilter(this);
    s.row->dragHandle()->installEventFilter(this);

    connect(s.row->kickButton(), &QToolButton::clicked, this, [this, &s]() {
        if (!m_client || s.userId == 0)
            return;
        if (QMessageBox::question(roomDialogParent(), tr("Remove player"),
                QString(tr("Remove %1 from the match?")).arg(s.username.isEmpty() ? tr("this player") : s.username),
                QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
            return;
        m_client->kickFromRoom(s.userId);
    });

    connect(s.row->admitButton(), &QPushButton::clicked, this, [this, &s]() {
        if (s.userId != 0)
            onAdmitClicked(s.userId);
    });

    s.row->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(s.row, &QWidget::customContextMenuRequested, this, [this, &s](const QPoint& pos) {
        if (s.userId != 0)
            showPlayerMenuOn(roomDialogParent(), s.userId, s.row->mapToGlobal(pos));
    });
}

void RollbackLobbyDialog::renderSeatEmpty(SeatRow& s)
{
    s.isHost = false;
    s.isSelf = false;
    s.canKick = false;
    s.userId = 0;
    s.peerId = 0;
    s.username.clear();
    s.frameDelay = -1;
    s.iceAttempt = 1;
    s.iceMaxAttempts = 20;
    s.inMatch = false;

    if (s.row)
    {
        s.row->showOpen(QString());
        s.row->setDelayControl(nullptr);
        s.row->setDelayShared(QString());
    }
}

void RollbackLobbyDialog::placeDelayControl()
{
    if (!m_delayControl || !m_client)
        return;
    // Your delay is set on your own port. Every seat on this PC plays with it,
    // so another player's seat here only shows it, and says so.
    const quint64 selfId = m_client->selfUserId();
    PortCard* own = nullptr;
    // Named as the room shows you.
    QString selfName = m_username;
    for (const SeatRow& seat : m_seats)
    {
        if (seat.row && m_currentRoomId != 0 && selfId != 0 && seat.userId == selfId)
        {
            own = seat.row;
            selfName = seat.username;
        }
    }
    for (SeatRow& seat : m_seats)
    {
        if (!seat.row)
            continue;
        const bool shared = seat.row != own && seat.userId != 0 && seat.peerId == selfId;
        seat.row->setDelayShared(shared ? tr("Shares %1's input delay: one for every player on this PC.").arg(selfName)
                                        : QString());
    }
    for (SeatRow& seat : m_seats)
    {
        if (seat.row && seat.row != own)
            seat.row->setDelayControl(nullptr);
    }
    if (own)
        own->setDelayControl(m_delayControl);
}

void RollbackLobbyDialog::renderSeatFilled(SeatRow& s, const QString& username, bool isHost,
                                           bool isSelf, int pingMs, int frameDelay, bool canKick,
                                           const QString& connectionType)
{
    s.isHost = isHost;
    s.isSelf = isSelf;
    s.canKick = canKick;
    s.username = username;
    s.frameDelay = frameDelay;

    s.row->showPlayer(username, isSelf, isHost,
                      m_client && m_client->isLocalPlayer(s.userId) ? tr("Local") : QString());
    s.row->setConnection(connectionType);
    s.row->setDelay(frameDelay);
    // Self is a local zero-latency endpoint. Remote ping appears after the
    // first reply; until then onRoomStateChanged supplies an ICE status.
    if (isSelf)
        s.row->setLinkLocal();
    else
        s.row->setLinkPing(pingMs);
}

// ── Chat ─────────────────────────────────────────────────────────────

QWidget* RollbackLobbyDialog::buildChatColumn()
{
    // Global, Room while seated, Spectators for live replays and private chats.
    auto* card = new LobbyCard(this);
    card->setObjectName("ChatCard");
    card->setMinimumHeight(140);
    card->installEventFilter(this);
    m_chatCard = card;
    auto* cardLay = new QVBoxLayout(card);
    cardLay->setContentsMargins(0, 0, 0, 0);
    cardLay->setSpacing(0);

    auto* tabRow = new PanelHeader(card, "ChatTabRow");
    auto* tabLay = new QHBoxLayout(tabRow);
    tabLay->setContentsMargins(8, 0, 0, 0);
    tabLay->setSpacing(0);
    m_chatTabs = new ChatTabBar(tabRow);
    m_chatTabs->setObjectName("ChatTabs");
    m_chatTabs->setDocumentMode(true);
    m_chatTabs->setDrawBase(false);
    m_chatTabs->setExpanding(false);
    // A private conversation's tab each: past what fits they shrink, and the
    // ones that still don't fit go in the bar's overflow menu (ChatTabBar).
    m_chatTabs->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_chatTabs->setFocusPolicy(Qt::NoFocus);
    m_chatTabs->setFont(LobbyTheme::pixelFont(10, 0.6));
    m_chatTabs->addTab(tr("Global").toUpper());
    m_chatTabs->addTab(tr("Room").toUpper());
    m_chatTabs->addTab(tr("Spectators").toUpper());
    m_chatTabs->setAccessibleTabName(kChatTabSpectators, tr("Spectators"));
    m_chatTabs->showTab(kChatTabRoom, false);
    m_chatTabs->showTab(kChatTabSpectators, false);
    restoreChatTabOrder();
    connect(m_chatTabs, &ChatTabBar::tabsReordered, this, [this]() {
        QStringList names;
        for (const int tab : m_chatTabs->tabOrder())
        {
            if (tab < kChatTabCount)
                names << QLatin1String(kChatTabNames[tab]);
        }
        QSettings("RMG-K", "n02").setValue(kChatTabOrderSetting, names.join(QLatin1Char(',')));
    });
    tabLay->addWidget(m_chatTabs, 1, Qt::AlignBottom);
    tabLay->addSpacing(2);
    QHBoxLayout* tabIcons = addHeaderIcons(tabLay);
    m_chatSplitButton = new IconButton(QStringLiteral("layout-row-line"), kHeaderIconSide, tabRow);
    m_chatSplitButton->setObjectName("ChatSplitButton");
    m_chatSplitButton->setToolTip(tr("Split chat, stacked"));
    m_chatSplitButton->setAccessibleName(m_chatSplitButton->toolTip());
    connect(m_chatSplitButton, &QToolButton::clicked, this, [this]() {
        splitChat(m_chatTabs->currentTab(), false);
    });
    tabIcons->addWidget(m_chatSplitButton, 0, Qt::AlignVCenter);
    // With just one chat, the split is queued. Let the user undo it until
    // the next conversation opens and its own return button takes over.
    m_cancelChatSplit = new IconButton(QStringLiteral("arrow-go-back-line"), kHeaderIconSide, tabRow);
    m_cancelChatSplit->setToolTip(tr("Cancel split"));
    m_cancelChatSplit->setAccessibleName(m_cancelChatSplit->toolTip());
    tabIcons->addWidget(m_cancelChatSplit, 0, Qt::AlignVCenter);
    connect(m_cancelChatSplit, &QToolButton::clicked, this, [this]() {
        m_pendingChatSplit = false;
        QSettings("RMG-K", "n02").remove(kChatSplitSetting);
        refreshChatSplitButtons();
    });
    card->setProperty("lobbyPanelHeader", QVariant::fromValue<QWidget*>(tabRow));

    // A private conversation's page has its own margins: its header runs edge to edge.
    const auto wrapChatView = [](ChatView* view) {
        auto* wrap = new QWidget;
        auto* wrapLay = new QVBoxLayout(wrap);
        wrapLay->setContentsMargins(10, 6, 4, 2);
        wrapLay->addWidget(view);
        return wrap;
    };
    m_chatStack = new QStackedWidget(card);
    m_chatViewLobby = new ChatView(m_chatStack);
    m_chatViewRoom = new ChatView(m_chatStack);
    m_chatViewSpectate = new ChatView(m_chatStack);
    m_chatStack->insertWidget(kChatTabLobby, wrapChatView(m_chatViewLobby));
    m_chatStack->insertWidget(kChatTabRoom, wrapChatView(m_chatViewRoom));
    auto* spectateWrap = wrapChatView(m_chatViewSpectate);
    m_spectatorStrip = new QWidget(spectateWrap);
    m_spectatorStrip->setObjectName("SpectatorStrip");
    auto* stripLay = new QHBoxLayout(m_spectatorStrip);
    stripLay->setContentsMargins(0, 2, 6, 5);
    stripLay->setSpacing(6);
    // The count opens and closes the list of who's watching (refreshSpectatorStrip).
    auto* listToggle = new LayoutButton(m_spectatorStrip);
    m_spectatorListToggle = listToggle;
    listToggle->setObjectName("SpectatorListToggle");
    listToggle->setAutoDefault(false);
    listToggle->setFocusPolicy(Qt::NoFocus);
    listToggle->setCursor(Qt::PointingHandCursor);
    auto* toggleLay = new QHBoxLayout(listToggle);
    toggleLay->setContentsMargins(2, 1, 0, 1);
    toggleLay->setSpacing(6);
    m_spectatorEye = new IconLabel(QStringLiteral("eye-line"), Role::Muted, 14, listToggle);
    transparentForMouse(m_spectatorEye);
    toggleLay->addWidget(m_spectatorEye);
    m_spectatorCount = new QLabel(listToggle);
    m_spectatorCount->setFont(LobbyTheme::uiFont(11, QFont::DemiBold));
    m_spectatorCount->setProperty("role", "muted");
    transparentForMouse(m_spectatorCount);
    toggleLay->addWidget(m_spectatorCount);
    m_spectatorListChevron = new IconLabel(QStringLiteral("arrow-down-s-line"), Role::Muted, 14, listToggle);
    transparentForMouse(m_spectatorListChevron);
    toggleLay->addWidget(m_spectatorListChevron);
    stripLay->addWidget(listToggle);
    stripLay->addStretch(1);
    m_spectatorOverlayToggle = new ToggleSwitch(tr("Over the game"), m_spectatorStrip);
    m_spectatorOverlayToggle->setObjectName("SpectatorOverlayToggle");
    m_spectatorOverlayToggle->setFont(LobbyTheme::uiFont(11));
    m_spectatorOverlayToggle->setToolTip(tr("Show spectators' comments over the game while you play."));
    stripLay->addWidget(m_spectatorOverlayToggle);
    m_spectatorStrip->setVisible(false);
    qobject_cast<QVBoxLayout*>(spectateWrap->layout())->insertWidget(0, m_spectatorStrip);

    // Who's watching, between the strip and the chat: rows as the players
    // list draws them, with its menu and buttons.
    m_spectatorListBox = new QWidget(spectateWrap);
    m_spectatorListBox->setObjectName("SpectatorListBox");
    auto* listLay = new QVBoxLayout(m_spectatorListBox);
    listLay->setContentsMargins(0, 0, 6, 0);
    listLay->setSpacing(0);
    m_spectatorList = new QTreeWidget(m_spectatorListBox);
    m_spectatorList->setObjectName("PlayersTree");
    m_spectatorList->setAccessibleName(tr("Who's watching"));
    m_spectatorList->setColumnCount(1);
    m_spectatorList->setHeaderHidden(true);
    m_spectatorList->setRootIsDecorated(false);
    m_spectatorList->setIndentation(0);
    m_spectatorList->setItemsExpandable(false);
    m_spectatorList->setFrameShape(QFrame::NoFrame);
    m_spectatorList->setFocusPolicy(Qt::NoFocus);
    m_spectatorList->setMouseTracking(true);
    m_spectatorList->setSelectionMode(QAbstractItemView::NoSelection);
    m_spectatorList->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_spectatorList->viewport()->setAutoFillBackground(false);
    auto* viewerRows = new PlayersItemDelegate(m_spectatorList);
    viewerRows->onChallenge = [this](quint64 userId) { startChallenge(userId); };
    viewerRows->onMessage = [this](quint64 userId) { openPrivateMessage(userId); };
    m_spectatorList->setItemDelegate(viewerRows);
    m_spectatorList->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_spectatorList, &QWidget::customContextMenuRequested, this, [this](const QPoint& pos) {
        if (QTreeWidgetItem* item = m_spectatorList->itemAt(pos))
            showPlayerMenu(item->data(0, Qt::UserRole).toULongLong(), m_spectatorList->viewport()->mapToGlobal(pos));
    });
    connect(m_spectatorList, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem* item, int) {
        if (item && item->data(0, kSocialRole).toBool())
            openPrivateMessage(item->data(0, Qt::UserRole).toULongLong());
    });
    listLay->addWidget(m_spectatorList, 1);
    m_spectatorListEmpty = new QLabel(tr("No one is watching yet."), m_spectatorListBox);
    m_spectatorListEmpty->setFont(LobbyTheme::uiFont(11));
    m_spectatorListEmpty->setProperty("role", "muted");
    m_spectatorListEmpty->setAlignment(Qt::AlignCenter);
    m_spectatorListEmpty->setWordWrap(true);
    listLay->addWidget(m_spectatorListEmpty, 1);
    // Counted, but not (yet) in the lobby's players: under the names.
    m_spectatorListMore = new QLabel(m_spectatorListBox);
    m_spectatorListMore->setFont(LobbyTheme::uiFont(11));
    m_spectatorListMore->setProperty("role", "muted");
    m_spectatorListMore->setContentsMargins(21, 1, 0, 3);
    listLay->addWidget(m_spectatorListMore);
    m_spectatorListRule = new QFrame(m_spectatorListBox);
    m_spectatorListRule->setObjectName("FieldRule");
    listLay->addSpacing(4);
    listLay->addWidget(m_spectatorListRule);
    m_spectatorListBox->setVisible(false);
    qobject_cast<QVBoxLayout*>(spectateWrap->layout())->insertWidget(1, m_spectatorListBox);
    m_chatStack->insertWidget(kChatTabSpectators, spectateWrap);
    m_privateChats = new PrivateChats(m_chatTabs, m_chatStack, this);
    connectChatView(m_chatViewLobby);
    connectChatView(m_chatViewRoom);
    connectChatView(m_chatViewSpectate);

    connect(m_chatTabs, &QTabBar::currentChanged, this, [this](int index) {
        const int tab = m_chatTabs->tabId(index);
        if (tab >= 0)
            m_chatStack->setCurrentIndex(tab);
        setChatUnread(tab, 0);
        refreshChatInput();
        refreshMentionPopup();
        refreshMentionJump();
    });


    cardLay->addWidget(tabRow);
    cardLay->addWidget(m_chatStack, 1);
    m_chatTopCompose = makeCompose(card, &m_chatTopInput);
    m_chatInput = m_chatTopInput;
    m_composeAs = new StatusTag(StatusTag::Kind::Neutral, m_chatTopCompose);
    m_composeAs->setVisible(false);
    static_cast<QHBoxLayout*>(m_chatTopCompose->layout())->insertWidget(0, m_composeAs);
    auto* composeWrap = new QVBoxLayout;
    composeWrap->setContentsMargins(8, 5, 8, 8);
    composeWrap->addWidget(m_chatTopCompose);
    cardLay->addLayout(composeWrap);

    QSettings settings("RMG-K", "n02");
    m_pendingChatSplit = settings.value(kChatSplitSetting, false).toBool();
    m_pendingChatBeside = settings.value(kChatSplitBesideSetting, false).toBool();
    connect(m_chatTabs, &ChatTabBar::panelDragStarted, this, [this](int tab, const QPoint& pos) {
        m_panelLayout->dragChatTab(tab, m_chatStack->widget(tab), chatTitle(tab), pos, visibleChatTabs() == 1);
    });
    connect(m_privateChats, &PrivateChats::tabOpening, this, [this](int tab, bool activate) {
        // Follow the active DM, then the most recent open DM, then Global.
        // The main bar also holds placeholders for tabs in split panels.
        int target = kChatTabLobby;
        qint64 latest = -1;
        const int active = activeChatTab();
        for (int other : m_chatTabs->tabOrder())
        {
            const auto* pm = m_privateChats->conversationAt(other);
            if (!pm || other == tab || (!m_chatPanels.contains(other) &&
                !m_chatTabs->isTabVisible(m_chatTabs->tabIndex(other))))
                continue;
            if (other == active && chatTabShown(other))
            {
                target = other;
                break;
            }
            if (pm->lastMs >= latest)
            {
                target = other;
                latest = pm->lastMs;
            }
        }
        QScopedValueRollback<bool> background(m_groupingIncomingChat, !activate);
        m_panelLayout->groupChat(tab, target);
    });
    connect(m_privateChats, &PrivateChats::focusRequested, this, [this](int tab) {
        if (m_chatPanels.contains(tab))
            m_chatPanels.value(tab).tabs->setCurrentTab(tab);
        m_chatInput = m_chatPanels.contains(tab) ? m_chatPanels.value(tab).input : m_chatTopInput;
        m_chatInput->setFocus();
    });
    // Private tabs have their own player menu.
    connect(m_chatTabs, &ChatTabBar::tabMenuRequested, this, [this](int index, const QPoint& globalPos) {
        const int tab = m_chatTabs->tabId(index);
        if (tab < 0 || tab >= kChatTabCount || visibleChatTabs() < 2)
            return;
        LobbyMenu menu(this);
        for (const bool beside : { false, true })
        {
            QAction* split = menu.addItem(beside ? QStringLiteral("layout-column-line") : QStringLiteral("layout-row-line"),
                                          beside ? tr("Split chat, side by side") : tr("Split chat, stacked"));
            connect(split, &QAction::triggered, this, [this, tab, beside]() { splitChat(tab, beside); });
        }
        if (tab == kChatTabRoom)
        {
            menu.addSeparator();
            addRoomChatPlaces(menu);
        }
        menu.exec(globalPos);
    });

    m_mentionPopup = new MentionPopup(card);
    connect(m_mentionPopup, &MentionPopup::picked, this, &RollbackLobbyDialog::insertMention);
    m_mentionJump = new QPushButton(card);
    m_mentionJump->setObjectName("MentionJump");
    m_mentionJump->setFont(LobbyTheme::uiFont(11, QFont::DemiBold));
    m_mentionJump->setCursor(Qt::PointingHandCursor);
    m_mentionJump->setAutoDefault(false);
    m_mentionJump->setVisible(false);

    connect(m_privateChats, &PrivateChats::currentChanged, this, &RollbackLobbyDialog::refreshChatInput);
    connect(m_privateChats, &PrivateChats::tabsChanged, this, &RollbackLobbyDialog::refreshChatSplit);
    connect(m_privateChats, &PrivateChats::returnRequested, m_panelLayout, &PanelLayout::mergeChat);
    m_privateChats->setUserResolver([this](quint64 userId, const QString& name) { return chatUserNow(userId, name); });
    connect(m_privateChats, &PrivateChats::userActivated, this, &RollbackLobbyDialog::showPlayerMenu);
    connect(m_privateChats, &PrivateChats::menuRequested, this, [this](quint64 id, const QPoint& pos, QWidget* opener) {
        showPlayerMenuOn(this, id, pos, opener);
    });
    connect(m_privateChats, &PrivateChats::challengeRequested, this, [this](quint64 userId) { startChallenge(userId); });

    refreshChatTabIcons();
    refreshChatSplit();
    return card;
}

QWidget* RollbackLobbyDialog::makeCompose(QWidget* parent, QLineEdit** input)
{
    auto* compose = new QFrame(parent);
    compose->setObjectName("Compose");
    compose->setFixedHeight(34);
    compose->installEventFilter(this);
    auto* composeLay = new QHBoxLayout(compose);
    composeLay->setContentsMargins(11, 0, 4, 0);
    composeLay->setSpacing(8);
    auto* edit = new QLineEdit(compose);
    edit->setObjectName("ComposeInput");
    edit->setFont(LobbyTheme::uiFont(12));
    edit->setEnabled(false);
    edit->setMaxLength(500); // server truncates at 500; cap client-side too
    edit->installEventFilter(this);
    connect(edit, &QLineEdit::returnPressed, this, [this, edit]() {
        m_chatInput = edit;
        onChatSendClicked();
    });
    const auto refresh = [this, edit]() { if (edit->hasFocus()) refreshMentionPopup(); };
    connect(edit, &QLineEdit::textChanged, this, refresh);
    connect(edit, &QLineEdit::cursorPositionChanged, this, refresh);
    composeLay->addWidget(edit, 1);
    auto* send = new IconButton(QStringLiteral("send-plane-2-line"), 26, compose);
    send->setAccessibleName(tr("Send"));
    connect(send, &QToolButton::clicked, this, [this, edit]() {
        m_chatInput = edit;
        onChatSendClicked();
    });
    composeLay->addWidget(send);
    *input = edit;
    return compose;
}

void RollbackLobbyDialog::refreshChatInput()
{
    if (!m_chatTopInput || !m_chatTabs)
        return;
    // Drafts follow their tab when it changes panels.
    const int top = m_chatTabs->isTabVisible(m_chatTabs->currentIndex()) ? m_chatTabs->currentTab() : -1;
    if (m_topDraftTab != top && m_topDraftTab >= 0)
        m_chatDrafts.insert(m_topDraftTab, m_chatTopInput->text());
    if (m_topDraftTab != top)
    {
        m_topDraftTab = top;
        m_chatTopInput->setText(m_chatDrafts.take(top));
    }
    const bool connected = m_client && m_client->state() == LobbyClient::ConnectionState::Connected;
    refreshCompose(m_chatTopInput, m_composeAs, top, connected);
    for (auto it = m_chatPanels.cbegin(); it != m_chatPanels.cend(); ++it)
        refreshCompose(it->input, it->as, it.key(), connected);
}

void RollbackLobbyDialog::refreshCompose(QLineEdit* input, StatusTag* as, int tab, bool connected)
{
    // A player's Spectators tab where the lobby keeps its chat from them:
    // nothing to write in (refreshSpectatorStrip).
    input->parentWidget()->setVisible(tab != kChatTabSpectators || !ownSpectatorChatOff());
    if (const PrivateConversation* pm = m_privateChats->conversationAt(tab))
    {
        const bool asOther = !pm->localIsOwner && !pm->gone;
        as->setVisible(asOther);
        if (asOther)
            as->setTag(StatusTag::Kind::Neutral, tr("As %1").arg(pm->localName));
        const auto remote = m_client->users().constFind(pm->remoteId);
        const bool notTaking = remote != m_client->users().constEnd() && !canMessage(*remote);
        input->setPlaceholderText(pm->localGone ? tr("%1 left this PC").arg(pm->localName)
            : pm->gone ? tr("%1 left the lobby").arg(pm->remoteName)
            : notTaking ? tr("%1 isn't taking private messages").arg(pm->remoteName)
            : asOther ? tr("Reply…")
                      : tr("Message %1…").arg(pm->remoteName));
        input->setEnabled(connected && !pm->gone && !notTaking);
        return;
    }
    as->setVisible(false);
    refreshChannelCompose(input, tab, connected && tab >= 0);
}

void RollbackLobbyDialog::refreshChannelCompose(QLineEdit* input, int tab, bool connected)
{
    if (tab == kChatTabSpectators && m_spectatorChatHidden)
    {
        input->setPlaceholderText(tr("Spectator chat is hidden"));
        input->setEnabled(false);
        return;
    }
    if (tab == kChatTabSpectators && !watchingStream(m_chatStreamShown))
    {
        input->setPlaceholderText(m_playerChatLive ? tr("Message the spectators…") : tr("Closed until your next match"));
        input->setEnabled(connected && m_playerChatLive);
        return;
    }
    // With several streams open, the box says which one it talks to.
    const int streams = (m_spectatingMatchId != 0 ? 1 : 0) + m_viewerHost->count() + (m_playerChatLive ? 1 : 0);
    input->setPlaceholderText(tab == kChatTabSpectators
            ? (streams > 1 ? tr("Message the viewers of %1…").arg(m_streamTitles.value(m_chatStreamShown))
               : m_client && m_client->spectatorChatSupported() ? tr("Message the spectators and players…")
                                                                : tr("Message the other spectators…"))
        : tab == kChatTabRoom ? tr("Message the room…")
                              : tr("Message Global…"));
    input->setEnabled(connected);
}

void RollbackLobbyDialog::setChatUnread(int tab, int count)
{
    if (tab < 0 || tab >= kChatTabCount)
        return;
    m_chatUnread[tab] = count;
    if (count <= 0)
        m_chatMentioned[tab] = false;
    // The app header counts what the room's chat has while it's out of sight.
    if (tab == kChatTabRoom)
        refreshPlayBar();
    auto* tabs = m_chatPanels.contains(tab) ? m_chatPanels.value(tab).tabs : m_chatTabs;
    const int index = tabs->tabIndex(tab);
    if (count <= 0)
    {
        if (QWidget* old = tabs->tabButton(index, QTabBar::RightSide))
        {
            tabs->setTabButton(index, QTabBar::RightSide, nullptr);
            old->deleteLater();
        }
        return;
    }

    auto* badge = qobject_cast<QLabel*>(tabs->tabButton(index, QTabBar::RightSide));
    const QSize previousSize = badge ? badge->size() : QSize();
    if (badge == nullptr)
    {
        badge = new QLabel(tabs);
        badge->setObjectName("ChatBadge");
        badge->setFont(LobbyTheme::uiFont(9, QFont::Bold));
        badge->setAlignment(Qt::AlignCenter);
        badge->setAttribute(Qt::WA_TransparentForMouseEvents);
    }
    // The lobby's count is of mentions alone, so it shows as a number.
    badge->setText(m_chatMentioned[tab] && tab != kChatTabLobby ? QStringLiteral("@")
                   : count > 99 ? QStringLiteral("99+") : QString::number(count));
    if (badge->property("mention").toBool() != m_chatMentioned[tab])
    {
        badge->setProperty("mention", m_chatMentioned[tab]);
        badge->style()->unpolish(badge);
        badge->style()->polish(badge);
    }
    badge->adjustSize();
    if (badge->size() != previousSize)
    {
        // Re-seat it so the tab is laid out for its new width. setTabButton hides
        // the tab's previous button after showing the new one, so handing it the
        // badge it already holds would hide the badge: clear the slot first.
        tabs->setTabButton(index, QTabBar::RightSide, nullptr);
        tabs->setTabButton(index, QTabBar::RightSide, badge);
    }
}

void RollbackLobbyDialog::setRoomChatVisible(bool visible)
{
    // Prefer Global when leaving the room.
    if (!visible && m_chatTabs->currentTab() == kChatTabRoom && !m_chatPanels.contains(kChatTabLobby))
        m_chatTabs->setCurrentTab(kChatTabLobby);
    // Update the spectator icon before the tab bar lays out the room.
    refreshSpectatorTab();
    setChatTabAvailable(kChatTabRoom, visible);
    setChatUnread(kChatTabRoom, 0);
    m_pendingMentions[kChatTabRoom].clear();
    if (visible && !m_chatPanels.contains(kChatTabRoom))
        m_chatTabs->setCurrentTab(kChatTabRoom);
    refreshChatInput();
    refreshPlayerSpectatorChat();
}

QString RollbackLobbyDialog::chatTitle(int tab) const
{
    if (const auto* pm = m_privateChats->conversationAt(tab))
        return pm->remoteName;
    return tab == kChatTabRoom ? tr("Room") : tab == kChatTabSpectators ? tr("Spectators") : tr("Global");
}

QWidget* RollbackLobbyDialog::chatCardFor(int tab) const
{
    const auto it = m_chatPanels.constFind(tab);
    return it == m_chatPanels.constEnd() ? m_chatCard : it->card;
}

int RollbackLobbyDialog::visibleChatTabs() const
{
    int count = 0;
    for (int i = 0; i < m_chatTabs->count(); ++i)
        if (m_chatTabs->isTabVisible(i))
            ++count;
    return count;
}

void RollbackLobbyDialog::syncChatPanels(const QMap<int, QList<int>>& groups, int returnedTab)
{
    const int focused = m_chatInput->hasFocus() ? activeChatTab() : -1;
    QList<int> tabs;
    for (const auto& group : groups)
        tabs.append(group);
    QSet<LobbyCard*> old;
    for (const auto& chat : std::as_const(m_chatPanels))
        old.insert(chat.card);
    if (m_mentionPopup->parentWidget() != m_chatCard)
        m_mentionPopup->setParent(m_chatCard);
    if (m_mentionJump->parentWidget() != m_chatCard)
        m_mentionJump->setParent(m_chatCard);
    for (int tab : m_chatPanels.keys())
        if (!tabs.contains(tab))
            returnChatTab(tab);
    // When the main card moved onto another group, its selected tab stays
    // selected. Only switch to a tab explicitly brought back from elsewhere.
    if (returnedTab >= 0 && m_chatTabs->isTabVisible(m_chatTabs->tabIndex(returnedTab)))
        m_chatTabs->setCurrentTab(returnedTab);
    for (const auto& group : groups)
    {
        auto* bar = m_chatPanels.value(group.first()).tabs;
        if (bar && bar->tabOrder() == group)
        {
            auto* card = m_chatPanels.value(group.first()).card;
            old.remove(card);
            m_panelLayout->setChatPanel(group.first(), card);
            continue;
        }
        const int selected = bar && group.contains(bar->currentTab()) &&
            (m_groupingIncomingChat || bar->count() > group.size())
            ? bar->currentTab() : group.last();
        createChatPanel(group, selected);
    }
    for (auto* card : old)
    {
        card->hide();
        card->deleteLater();
    }
    refreshChatSplit();
    if (focused >= 0 && chatTabShown(focused))
    {
        // The layout reparents the cards after this signal. Move the caret
        // to the same conversation once the new splitters are in place.
        auto* input = m_chatPanels.contains(focused) ? m_chatPanels.value(focused).input : m_chatTopInput;
        QTimer::singleShot(0, input, [input]() { if (input->isVisible()) input->setFocus(); });
    }
}

void RollbackLobbyDialog::createChatPanel(const QList<int>& group, int selected)
{
    auto* card = new LobbyCard(m_panelLayout);
    card->setObjectName("ChatCard");
    card->setAccessibleName(chatTitle(selected));
    card->setMinimumHeight(140);
    card->setDocked(m_docked);
    card->installEventFilter(this);
    auto* layout = new QVBoxLayout(card);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    auto* row = new PanelHeader(card, "ChatSplitRow");
    auto* header = new QHBoxLayout(row);
    header->setContentsMargins(8, 0, 0, 0);
    header->setSpacing(0);
    auto* tabs = new ChatTabBar(row);
    tabs->setObjectName("ChatSplitTabs");
    tabs->setFont(m_chatTabs->font());
    tabs->setDocumentMode(true);
    tabs->setDrawBase(false);
    tabs->setExpanding(false);
    tabs->setFocusPolicy(Qt::NoFocus);
    tabs->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    header->addWidget(tabs, 1, Qt::AlignBottom);
    header->addSpacing(2);
    auto* merge = new IconButton(QStringLiteral("arrow-go-back-line"), kHeaderIconSide, row);
    merge->setObjectName("ChatUnsplitButton");
    merge->setToolTip(tr("Return to chat tabs"));
    merge->setAccessibleName(merge->toolTip());
    QHBoxLayout* icons = addHeaderIcons(header);
    icons->addWidget(merge, 0, Qt::AlignVCenter);
    // In the room, its chat's one button says where it can go instead
    // (hostRoomChat shows it in place of the other).
    auto* place = new IconButton(QStringLiteral("layout-row-line"), kHeaderIconSide, row);
    place->setObjectName("RoomChatPlaceButton");
    place->setToolTip(tr("Move room chat"));
    place->setAccessibleName(place->toolTip());
    place->hide();
    icons->addWidget(place, 0, Qt::AlignVCenter);
    connect(place, &QToolButton::clicked, this, [this, place]() {
        LobbyMenu menu(this);
        addRoomChatPlaces(menu);
        menu.execBelow(place, Qt::AlignRight);
    });
    layout->addWidget(row);
    connect(merge, &QToolButton::clicked, this, [this, tabs]() {
        m_panelLayout->mergeChat(tabs->currentTab());
    });
    connect(tabs, &ChatTabBar::tabsReordered, this, [this, tabs, card]() {
        m_panelLayout->setChatOrder(card, tabs->tabOrder());
    });
    connect(tabs, &ChatTabBar::panelDragStarted, this, [this](int tab, const QPoint& pos) {
        m_panelLayout->dragChatTab(tab, m_chatPanels.value(tab).page, chatTitle(tab), pos, false);
    });
    connect(tabs, &ChatTabBar::tabMenuRequested, this, [this, tabs](int index, const QPoint& pos) {
        const int tab = tabs->tabId(index);
        if (tab < 0 || tab >= kChatTabCount)
            return;
        LobbyMenu menu(this);
        // In the room, the room chat's places (its way back to the tabs among them).
        if (tab == kChatTabRoom && roomChatInRoom())
        {
            addRoomChatPlaces(menu);
            menu.exec(pos);
            return;
        }
        if (tabs->count() > 1)
        {
            for (const bool beside : { false, true })
            {
                auto* split = menu.addItem(beside ? QStringLiteral("layout-column-line") : QStringLiteral("layout-row-line"),
                                           beside ? tr("Split chat, side by side") : tr("Split chat, stacked"));
                connect(split, &QAction::triggered, this, [this, tab, beside]() { m_panelLayout->splitChat(tab, beside); });
            }
        }
        connect(menu.addItem(QStringLiteral("arrow-go-back-line"), tr("Return to chat tabs")), &QAction::triggered,
                this, [this, tab]() { m_panelLayout->mergeChat(tab); });
        if (tab == kChatTabRoom)
        {
            menu.addSeparator();
            addRoomChatPlaces(menu);
        }
        menu.exec(pos);
    });

    auto* stack = new QStackedWidget(card);
    layout->addWidget(stack, 1);
    m_panelLayout->setChatPanel(group.first(), card);
    for (int tab : group)
    {
        const int index = m_chatTabs->tabIndex(tab);
        const int at = tabs->addTab(m_chatTabs->tabIcon(index), tab < kChatTabCount ? chatTitle(tab).toUpper() : QString());
        tabs->setTabData(at, tab);
        tabs->setTabToolTip(at, m_chatTabs->tabToolTip(index));
        if (!m_chatPanels.contains(tab))
        {
            setChatUnread(tab, 0);
            m_chatTabs->showTab(index, false);
            refreshChatInput();
            ChatPanel chat;
            // Leave a placeholder so the other page ids stay stable.
            chat.page = m_chatStack->widget(tab);
            m_chatStack->removeWidget(chat.page);
            m_chatStack->insertWidget(tab, new QWidget(m_chatStack));
            chat.body = new QWidget(stack);
            auto* body = new QVBoxLayout(chat.body);
            body->setContentsMargins(0, 0, 0, 0);
            body->setSpacing(0);
            body->addWidget(chat.page, 1);
            chat.page->show();
            auto* compose = makeCompose(chat.body, &chat.input);
            chat.as = new StatusTag(StatusTag::Kind::Neutral, compose);
            static_cast<QHBoxLayout*>(compose->layout())->insertWidget(0, chat.as);
            chat.input->setText(m_chatDrafts.take(tab));
            auto* wrap = new QVBoxLayout;
            wrap->setContentsMargins(8, 5, 8, 8);
            wrap->addWidget(compose);
            body->addLayout(wrap);
            m_chatPanels.insert(tab, chat);
        }
        // Moving between panels keeps the live page, composer and draft.
        auto& chat = m_chatPanels[tab];
        chat.card = card;
        chat.tabs = tabs;
        stack->addWidget(chat.body);
        if (tab < kChatTabCount)
            setChatUnread(tab, m_chatUnread[tab]);
    }
    tabs->setCurrentTab(selected);
    for (int tab : group)
        if (tab >= kChatTabCount)
            m_privateChats->moveTab(tab, tabs);
    m_privateChats->watchBar(tabs);
    connect(tabs, &QTabBar::currentChanged, card, [this, tabs](int index) {
        const int tab = tabs->tabId(index);
        if (tab >= 0 && m_chatPanels.value(tab).tabs == tabs)
            selectPanelTab(tab);
    });
    selectPanelTab(selected);
}

void RollbackLobbyDialog::selectPanelTab(int tab)
{
    const auto chat = m_chatPanels.value(tab);
    auto* stack = qobject_cast<QStackedWidget*>(chat.body->parentWidget());
    stack->setCurrentWidget(chat.body);
    chat.card->setAccessibleName(chatTitle(tab));
    setChatUnread(tab, 0);
    refreshMentionJump();
}

void RollbackLobbyDialog::returnChatTab(int tab)
{
    const auto chat = m_chatPanels.take(tab);
    // Reparenting the page can briefly focus its old composer. Don't let
    // that focus event make a soon-to-be-deleted input active again.
    chat.input->removeEventFilter(this);
    if (m_chatInput == chat.input)
        m_chatInput = m_chatTopInput;
    m_chatDrafts.insert(tab, chat.input->text());
    QWidget* standIn = m_chatStack->widget(tab);
    m_chatStack->removeWidget(standIn);
    standIn->deleteLater();
    m_chatStack->insertWidget(tab, chat.page);
    m_privateChats->moveTab(tab, m_chatTabs);
    if (tab >= kChatTabCount || m_chatTabAvailable[tab])
        m_chatTabs->showTab(m_chatTabs->tabIndex(tab), true);
}

void RollbackLobbyDialog::setChatTabAvailable(int tab, bool available)
{
    m_chatTabAvailable[tab] = available;
    refreshChatSplit();
    if (!available)
    {
        m_chatDrafts.remove(tab);
        if (m_chatPanels.contains(tab))
            m_chatPanels.value(tab).input->clear();
    }
}

void RollbackLobbyDialog::splitChat(int tab, bool beside)
{
    if (tab < 0 || !m_chatTabs->isTabVisible(m_chatTabs->tabIndex(tab)))
        return;
    if (visibleChatTabs() > 1)
    {
        m_panelLayout->splitChat(tab, beside);
        return;
    }
    if (!m_chatPanels.isEmpty())
        return;
    m_pendingChatSplit = true;
    m_pendingChatBeside = beside;
    QSettings settings("RMG-K", "n02");
    settings.setValue(kChatSplitSetting, m_pendingChatSplit);
    settings.setValue(kChatSplitBesideSetting, beside);
    refreshChatSplitButtons();
}

void RollbackLobbyDialog::restoreChatTabOrder()
{
    const QStringList names = QSettings("RMG-K", "n02").value(kChatTabOrderSetting).toString().split(QLatin1Char(','));
    QList<int> order;
    for (int tab = 0; tab < kChatTabCount; ++tab)
        order << tab;
    const auto placeOf = [&names](int tab) { return names.indexOf(QLatin1String(kChatTabNames[tab])); };
    // All three, once each, or it's not an order.
    if (names.size() != kChatTabCount || std::any_of(order.cbegin(), order.cend(), [&](int tab) { return placeOf(tab) < 0; }))
        return;
    std::sort(order.begin(), order.end(), [&](int a, int b) { return placeOf(a) < placeOf(b); });
    m_chatTabs->setTabOrder(order);
}

void RollbackLobbyDialog::refreshChatSplitButtons()
{
    m_chatSplitButton->setVisible(!m_pendingChatSplit && m_chatPanels.isEmpty() && visibleChatTabs() > 1);
    m_cancelChatSplit->setVisible(m_pendingChatSplit);
}

void RollbackLobbyDialog::refreshChatSplit()
{
    if (!m_chatTabs)
        return;
    // A channel keeps its position when it goes away, but takes no space.
    for (int tab = 0; tab < kChatTabCount; ++tab)
    {
        const auto it = m_chatPanels.constFind(tab);
        m_chatTabs->showTab(m_chatTabs->tabIndex(tab), m_chatTabAvailable[tab] && it == m_chatPanels.constEnd());
        if (it != m_chatPanels.constEnd())
            it->tabs->showTab(it->tabs->tabIndex(tab), m_chatTabAvailable[tab]);
    }
    for (auto it = m_chatPanels.cbegin(); it != m_chatPanels.cend(); ++it)
    {
        auto* bar = it->tabs;
        if (bar->tabIndex(it.key()) != 0)
            continue;
        int first = -1;
        for (int i = 0; i < bar->count(); ++i)
            if (bar->isTabVisible(i))
            {
                first = i;
                break;
            }
        if (first >= 0 && !bar->isTabVisible(bar->currentIndex()))
            bar->setCurrentIndex(first);
        it->card->setVisible(first >= 0);
    }
    const int count = visibleChatTabs();
    if (count && !m_chatTabs->isTabVisible(m_chatTabs->currentIndex()))
    {
        for (int tab : m_chatTabs->tabOrder())
            if (m_chatTabs->isTabVisible(m_chatTabs->tabIndex(tab)))
            {
                m_chatTabs->setCurrentTab(tab);
                break;
            }
    }
    m_chatCard->setVisible(count > 0);
    if (count)
        m_chatStack->setCurrentIndex(m_chatTabs->currentTab());
    if (m_pendingChatSplit && count > 1)
    {
        m_pendingChatSplit = false;
        QSettings("RMG-K", "n02").remove(kChatSplitSetting);
        for (const int tab : {int(kChatTabRoom), int(kChatTabSpectators), int(kChatTabLobby)})
            if (m_chatTabs->isTabVisible(m_chatTabs->tabIndex(tab)))
            {
                m_panelLayout->splitChat(tab, m_pendingChatBeside);
                return;
            }
    }
    refreshChatSplitButtons();
    refreshChatInput();
    refreshMentionJump();
}

int RollbackLobbyDialog::activeChatTab() const
{
    for (auto it = m_chatPanels.cbegin(); it != m_chatPanels.cend(); ++it)
        if (it->input == m_chatInput)
            return it.key();
    return m_chatTabs ? m_chatTabs->currentTab() : kChatTabLobby;
}

bool RollbackLobbyDialog::chatTabShown(int tab) const
{
    auto* bar = m_chatPanels.contains(tab) ? m_chatPanels.value(tab).tabs : m_chatTabs;
    if (!bar || bar->currentTab() != tab || !bar->isTabVisible(bar->currentIndex()))
        return false;
    // In the room, the room's chat is on screen with the room: not while browsing.
    if (tab == kChatTabRoom && roomChatInRoom())
        return m_roomWindow && !m_roomWindow->isHidden();
    return true;
}

bool RollbackLobbyDialog::roomChatInRoom() const
{
    return m_panelLayout && m_panelLayout->roomChatInRoom();
}

// PanelLayout's rebuild puts the room chat's card in the room (side: a
// PanelLayout::Zone), or takes it out (card nullptr).
void RollbackLobbyDialog::hostRoomChat(QWidget* card, int side)
{
    const auto dress = [this](QWidget* widget, bool inRoom) {
        auto* lobbyCard = qobject_cast<LobbyCard*>(widget);
        if (!lobbyCard)
            return;
        // The room's card draws it: no frame of its own in there.
        lobbyCard->setFrameless(inRoom);
        lobbyCard->setDocked(m_docked);
        if (auto* merge = lobbyCard->findChild<QWidget*>("ChatUnsplitButton"))
            merge->setVisible(!inRoom);
        if (auto* place = lobbyCard->findChild<IconButton*>("RoomChatPlaceButton"))
            place->setVisible(inRoom);
    };
    if (m_roomChatHosted && m_roomChatHosted != card)
        dress(m_roomChatHosted, false);
    m_roomChatHosted = card;
    const auto zone = PanelLayout::Zone(side);
    if (card)
    {
        dress(card, true);
        if (auto* place = card->findChild<IconButton*>("RoomChatPlaceButton"))
            place->setIconName(zone == PanelLayout::Zone::Left || zone == PanelLayout::Zone::Right
                                   ? QStringLiteral("layout-column-line") : QStringLiteral("layout-row-line"));
    }
    m_roomWindow->setChat(card, zone == PanelLayout::Zone::Left ? Qt::LeftEdge
                                : zone == PanelLayout::Zone::Right ? Qt::RightEdge
                                : zone == PanelLayout::Zone::Top ? Qt::TopEdge : Qt::BottomEdge);
}

QString RollbackLobbyDialog::roomChatPlace() const
{
    if (!m_panelLayout || !m_panelLayout->roomChatInRoom())
        return QStringLiteral("outside");
    switch (m_panelLayout->roomChatSide())
    {
    case PanelLayout::Zone::Left:
        return QStringLiteral("left");
    case PanelLayout::Zone::Right:
        return QStringLiteral("right");
    case PanelLayout::Zone::Top:
        return QStringLiteral("top");
    default:
        return QStringLiteral("bottom");
    }
}

// left, right, top, bottom: into the room, or there. tabs: Global's tabs.
// panel: a panel of its own.
void RollbackLobbyDialog::moveRoomChat(const QString& place)
{
    const QHash<QString, PanelLayout::Zone> sides = {
        { QStringLiteral("left"), PanelLayout::Zone::Left }, { QStringLiteral("right"), PanelLayout::Zone::Right },
        { QStringLiteral("top"), PanelLayout::Zone::Top }, { QStringLiteral("bottom"), PanelLayout::Zone::Bottom },
    };
    if (sides.contains(place))
        m_panelLayout->putRoomChatInRoom(sides.value(place));
    else if (place == QLatin1String("panel"))
        m_panelLayout->splitChat(kChatTabRoom, false);
    else if (place == QLatin1String("tabs"))
        m_panelLayout->mergeChat(kChatTabRoom);
}

void RollbackLobbyDialog::addRoomChatPlaces(LobbyMenu& menu)
{
    const QString now = roomChatPlace();
    auto* group = new QActionGroup(&menu);
    const struct
    {
        const char* key;
        const char* icon;
        QString text;
    } places[] = {
        { "left", "layout-column-line", tr("Left of the seats") },
        { "right", "layout-column-line", tr("Right of the seats") },
        { "top", "layout-row-line", tr("Above the seats") },
        { "bottom", "layout-row-line", tr("Below the seats") },
    };
    for (const auto& place : places)
    {
        const QString key = QString::fromLatin1(place.key);
        QAction* action = menu.addCheckItem(QString::fromLatin1(place.icon), place.text, now == key, group);
        action->setObjectName(QStringLiteral("RoomChatPlace_") + key);
        // Queued: the panels are rebuilt once the menu is done with the click.
        connect(action, &QAction::triggered, this, [this, key]() { moveRoomChat(key); }, Qt::QueuedConnection);
    }
    if (now == QLatin1String("outside"))
        return;
    menu.addSeparator();
    QAction* tabs = menu.addItem(QStringLiteral("arrow-go-back-line"), tr("Return to chat tabs"));
    tabs->setObjectName("RoomChatPlace_tabs");
    connect(tabs, &QAction::triggered, this, [this]() { moveRoomChat(QStringLiteral("tabs")); }, Qt::QueuedConnection);
    QAction* panel = menu.addItem(QStringLiteral("panels-cards"), tr("In a panel of its own"));
    panel->setObjectName("RoomChatPlace_panel");
    connect(panel, &QAction::triggered, this, [this]() { moveRoomChat(QStringLiteral("panel")); }, Qt::QueuedConnection);
}

// PanelLayout's word on where the room goes, on each rebuild before the panels
// move: into its own panel, or over the room lists. Popped out, it stays in
// its window and goes back to the place it's given.
void RollbackLobbyDialog::placeRoom(bool apart)
{
    const bool was = m_roomApart;
    m_roomApart = apart;
    m_roomWindow->setApart(apart);
    if (was == apart)
        return;
    // Back over the lists, it's what they show.
    if (!apart)
        m_roomPageRequested = true;
    if (!m_roomWindow->isPoppedOut())
        (apart ? m_roomPanelHost : m_stage)->layout()->addWidget(m_roomWindow);
    layoutStage();
}

QString RollbackLobbyDialog::roomPlace() const
{
    return m_roomApart ? QStringLiteral("panel") : QStringLiteral("over");
}

// over: over the room lists. panel: a panel of its own. Either puts a
// popped-out room back in the lobby, there.
void RollbackLobbyDialog::moveRoom(const QString& place)
{
    const bool apart = place == QLatin1String("panel");
    if (m_roomWindow->isPoppedOut())
    {
        // Straight to the new place, not by the old one.
        m_panelLayout->setRoomApart(apart);
        setRoomPoppedOut(false);
        return;
    }
    if (apart == m_roomApart)
    {
        switchToInRoomView();
        return;
    }
    m_panelLayout->setRoomApart(apart);
}

void RollbackLobbyDialog::addRoomPlaces(LobbyMenu& menu)
{
    const QString now = roomPlace();
    auto* group = new QActionGroup(&menu);
    const struct
    {
        const char* key;
        const char* icon;
        QString text;
    } places[] = {
        { "over", "window-maximize", tr("Over the room lists") },
        { "panel", "panels-cards", tr("In a panel of its own") },
    };
    for (const auto& place : places)
    {
        const QString key = QString::fromLatin1(place.key);
        QAction* action = menu.addCheckItem(QString::fromLatin1(place.icon), place.text, now == key, group);
        action->setObjectName(QStringLiteral("RoomPlace_") + key);
        // Queued: the panels are rebuilt once the menu is done with the click.
        connect(action, &QAction::triggered, this, [this, key]() { moveRoom(key); }, Qt::QueuedConnection);
    }
}

ChatView* RollbackLobbyDialog::chatViewFor(int tab) const
{
    return tab == kChatTabLobby ? m_chatViewLobby
         : tab == kChatTabRoom ? m_chatViewRoom
         : tab == kChatTabSpectators ? m_chatViewSpectate : nullptr;
}

// ── Players column ───────────────────────────────────────────────────

QWidget* RollbackLobbyDialog::buildPlayersColumn()
{
    auto* card = new LobbyCard(this);
    card->setObjectName("PlayersCard");
    card->setMinimumHeight(120);
    m_playersCard = card;
    auto* cardLay = new QVBoxLayout(card);
    cardLay->setContentsMargins(0, 0, 0, 0);
    cardLay->setSpacing(0);

    auto* header = new PanelHeader(card, "PlayersHeader");
    auto* head = new QHBoxLayout(header);
    head->setContentsMargins(12, 0, 0, 0);
    head->setSpacing(6);
    head->addWidget(new SectionMarker(SectionMarker::Kind::Plain, header));
    head->addWidget(makeSectionLabel(tr("Players"), header));
    m_playersCount = new QLabel(header);
    m_playersCount->setFont(LobbyTheme::uiFont(11, QFont::Bold));
    m_playersCount->setProperty("role", "muted");
    head->addWidget(m_playersCount);
    head->addStretch(1);
    {
        QSettings settings("RMG-K", "n02");
        settings.beginGroup("RollbackLobby/PlayerFilters");
        const int sort = settings.value("Sort", 0).toInt();
        if (sort >= 0 && sort <= static_cast<int>(PlayerSort::Region))
            m_playerSort = static_cast<PlayerSort>(sort);
        m_playerRegionFilter = settings.value("Region").toString();
        m_playerHideWifi = settings.value("HideWifi", false).toBool();
        m_playerMaxPing = std::max(0, settings.value("MaxPing", 0).toInt());
        settings.endGroup();
    }
    QHBoxLayout* icons = addHeaderIcons(head);
    m_playersFilterButton = new IconButton(QStringLiteral("filter-3-line"), kHeaderIconSide, header);
    m_playersFilterButton->setObjectName("PlayersFilterButton");
    m_playersFilterButton->setDropdown();
    m_playersFilterButton->setToolTip(tr("Sort and filter players"));
    m_playersFilterButton->setAccessibleName(tr("Sort and filter players"));
    connect(m_playersFilterButton, &QToolButton::clicked, this, &RollbackLobbyDialog::showPlayersFilterMenu);
    icons->addWidget(m_playersFilterButton);
    auto* search = new IconButton(QStringLiteral("search-line"), kHeaderIconSide, header);
    search->setCheckable(true);
    search->setAccessibleName(tr("Find a player"));
    icons->addWidget(search);
    cardLay->addWidget(header);

    m_playersSearch = new QLineEdit(card);
    m_playersSearch->setObjectName("PlayersSearch");
    m_playersSearch->setFont(LobbyTheme::uiFont(12));
    m_playersSearch->setPlaceholderText(tr("Player name…"));
    m_playersSearch->setClearButtonEnabled(true);
    m_playersSearch->setVisible(false);
    auto* searchWrap = new QVBoxLayout;
    searchWrap->setContentsMargins(8, 0, 8, 0);
    searchWrap->addWidget(m_playersSearch);
    cardLay->addLayout(searchWrap);
    connect(m_playersSearch, &QLineEdit::textChanged, this, [this]() { refreshPlayerGroups(); });
    connect(search, &QToolButton::toggled, this, [this, searchWrap](bool on) {
        m_playersSearch->setVisible(on);
        searchWrap->setContentsMargins(8, on ? 6 : 0, 8, 0);
        if (on)
            m_playersSearch->setFocus();
        else
            m_playersSearch->clear();
    });

    const auto makePlayersList = [card]() {
        auto* list = new QTreeWidget(card);
        list->setObjectName("PlayersTree");
        list->setColumnCount(1);
        list->setHeaderHidden(true);
        list->setRootIsDecorated(false);
        list->setIndentation(0);
        list->setItemsExpandable(false);
        list->setFrameShape(QFrame::NoFrame);
        list->setFocusPolicy(Qt::NoFocus);
        list->setMouseTracking(true);
        list->setUniformRowHeights(false);
        list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        list->viewport()->setAutoFillBackground(false);
        list->setItemDelegate(new PlayersItemDelegate(list));
        return list;
    };
    m_playersTree = makePlayersList();
    auto* rowButtons = static_cast<PlayersItemDelegate*>(m_playersTree->itemDelegate());
    rowButtons->onChallenge = [this](quint64 userId) { startChallenge(userId); };
    rowButtons->onMessage = [this](quint64 userId) { openPrivateMessage(userId); };
    m_playersTree->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_playersTree, &QWidget::customContextMenuRequested, this, [this](const QPoint& pos) {
        QTreeWidgetItem* item = m_playersTree->itemAt(pos);
        if (item && !item->data(0, kGroupRole).toBool())
            showPlayerMenu(item->data(0, Qt::UserRole).toULongLong(), m_playersTree->viewport()->mapToGlobal(pos));
    });
    connect(m_playersTree, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem* item, int) {
        if (item && item->data(0, kSocialRole).toBool())
            openPrivateMessage(item->data(0, Qt::UserRole).toULongLong());
    });

    // Your own row stays in view above the list, with this PC's other players.
    // It has the panel's width to itself: Add local player is in the header.
    m_selfRowBox = new QFrame(card);
    m_selfRowBox->setObjectName("SelfPlayerRow");
    auto* selfLayout = new QHBoxLayout(m_selfRowBox);
    selfLayout->setContentsMargins(1, 2, 2, 2);
    selfLayout->setSpacing(0);
    m_selfRow = makePlayersList();
    m_selfRow->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_selfRow->setFixedHeight(24);
    selfLayout->addWidget(m_selfRow, 1);
    m_selfRowBox->hide();

    // One heading per state, in the order people look for them. Each hides
    // itself while empty.
    const QStringList titles = { tr("Searching"), tr("Playing"), tr("Watching"), tr("In rooms"), tr("Online") };
    for (const QString& title : titles)
    {
        auto* group = new QTreeWidgetItem(m_playersTree);
        group->setText(0, title);
        group->setData(0, kGroupRole, true);
        group->setFlags(Qt::ItemIsEnabled);
        group->setHidden(true);
        group->setExpanded(true);
        m_playerGroups.append(group);
    }

    // Click in the empty area below the rows to clear the selection (in
    // eventFilter — there's no built-in property for it).
    m_playersTree->viewport()->installEventFilter(this);

    buildLocalRoster();

    auto* treeWrap = new QVBoxLayout;
    treeWrap->setContentsMargins(5, 5, 5, 5);
    treeWrap->setSpacing(0);
    treeWrap->addWidget(m_selfRowBox);
    treeWrap->addWidget(m_rosterBox);
    treeWrap->addWidget(m_playersTree, 1);
    cardLay->addLayout(treeWrap, 1);

    return card;
}

// ── Theme ────────────────────────────────────────────────────────────

void RollbackLobbyDialog::applyStylesheet()
{
    m_appliedStyleKey = LobbyTheme::styleKey(isDarkTheme());
    setStyleSheet(LobbyTheme::styleSheet());
    if (m_roomPopout)
        m_roomPopout->setStyleSheet(styleSheet());
    refreshChatTabIcons();
}

void RollbackLobbyDialog::changeEvent(QEvent* event)
{
    QDialog::changeEvent(event);
    // The appearance and the color scheme can change while this dialog is
    // alive, in Settings or in its own menu (AppTheme sends every window a
    // PaletteChange). Painted widgets pick the new colours up on their next
    // paint. Only PaletteChange reaches here: ApplicationPaletteChange stops in
    // QWidget::event. Our own setStyleSheet sends one too; the key stops that,
    // and nothing restyles before the first stylesheet (the UI is still being built).
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::ApplicationPaletteChange)
    {
        // Live replay viewer windows are processes of their own: they hear of
        // the appearance over their pipe (System and Dark can look the same
        // here and still differ there later).
        if (m_viewerHost)
            m_viewerHost->setAppearance(int(AppTheme::appearance()));
        if (m_appliedStyleKey >= 0 && m_appliedStyleKey != LobbyTheme::styleKey(isDarkTheme()))
            refreshTheme();
    }
}

void RollbackLobbyDialog::refreshTheme()
{
    applyStylesheet();
    if (m_joinPingCombo)
    {
        // Its signal bar icons were drawn in the old colours.
        const QSignalBlocker blocker(m_joinPingCombo);
        m_joinPingCombo->clear();
        CreateRoomDialog::fillPingLimitCombo(m_joinPingCombo);
        updateJoinLimitControls();
    }
    updateRollbackSettingControls();
    // The action bar's status badge and the match banner are colored as
    // they're set.
    refreshStartButton();
    // The role line under the name is coloured as it's set.
    updateUserChip();
    // So are the idle notices.
    refreshIdleNotices();
    onRoomListChanged();
    refreshPlayerGroups();
    // Live replay viewer windows are processes of their own: they hear of a
    // new color scheme over their pipe.
    if (m_viewerHost)
        m_viewerHost->setColorScheme(LobbyTheme::accentCode());
    update();
}

// ──────────────────────────────────────────────────────────────────────
//  ROM library
// ──────────────────────────────────────────────────────────────────────

void RollbackLobbyDialog::setRomLibrary(const QMap<QString, CoreRomSettings>& roms)
{
    m_roms = roms;
    m_coverPaths.clear();
    populateBrowseRoms();
    // Which rooms and matches this client has the ROM for may have changed.
    onRoomListChanged();
}

void RollbackLobbyDialog::populateBrowseRoms()
{
    if (!m_browseRomCombo) return;

    m_browseRomCombo->hidePopup();
    m_browseRomCombo->blockSignals(true);
    m_browseRomCombo->clear();

    if (m_roms.isEmpty())
    {
        m_browseRomCombo->addItem(tr("No ROMs in your library — add some first"));
        m_browseRomCombo->setEnabled(false);
        m_browseRomCombo->blockSignals(false);
        refreshSameGameFilter();
        return;
    }
    m_browseRomCombo->setEnabled(true);

    // The library's favorites first, then by display name (file path as
    // tiebreaker). The names match CreateRoomDialog's, so the Create Room
    // pre-select resolves.
    Widget::RomLibrary* library = Widget::RomLibrary::Instance();
    QMap<QString, QString> sortedByName; // "<0 favorite, 1 not><name>\x01<file>" → file
    for (auto it = m_roms.constBegin(); it != m_roms.constEnd(); ++it)
    {
        const QString display = CreateRoomDialog::displayGameName(
            QString::fromStdString(it.value().GoodName), it.key());
        const bool favorite = library->IsFavorite(QString::fromStdString(it.value().MD5));
        sortedByName.insert(QString(favorite ? "0" : "1") + display + "\x01" + it.key(), it.key());
    }
    for (auto it = sortedByName.constBegin(); it != sortedByName.constEnd(); ++it)
    {
        const QString file = it.value();
        const QString display = CreateRoomDialog::displayGameName(
            QString::fromStdString(m_roms.value(file).GoodName), file);
        // Store the ROM's name + MD5 as item data so Quick Match can scope the
        // search to the selected game (matches the shape Create Room sends).
        QVariantMap romData;
        romData["name"] = display;
        romData["md5"]  = QString::fromStdString(m_roms.value(file).MD5);
        romData["file"] = file;
        m_browseRomCombo->addItem(display, romData);
        // Index the title and filename as separate strings within the filter role.
        m_browseRomCombo->setItemData(m_browseRomCombo->count() - 1,
            browseGameSearchText(display) + u'\n' + browseGameSearchText(QFileInfo(file).fileName()),
            kBrowseGameSearchRole);
        m_browseRomCombo->setItemData(m_browseRomCombo->count() - 1,
            library->IsFavorite(romData["md5"].toString()), kBrowseGameFavoriteRole);
    }

    // Restore the last-used selection (shared with Create Room via QSettings).
    QSettings s("RMG-K", "n02");
    s.beginGroup("Lobby/CreateRoom");
    const QString preferred = s.value("Rom").toString();
    s.endGroup();
    if (!preferred.isEmpty())
    {
        const int idx = m_browseRomCombo->findText(preferred);
        if (idx >= 0) m_browseRomCombo->setCurrentIndex(idx);
    }

    m_browseRomCombo->blockSignals(false);
    refreshSameGameFilter();
}

QVariantMap RollbackLobbyDialog::selectedBrowseRom() const
{
    if (!m_browseRomCombo || !m_browseRomCombo->isEnabled())
        return {};

    return m_browseRomCombo->currentData().toMap();
}

void RollbackLobbyDialog::refreshSameGameFilter()
{
    const QVariantMap rom = selectedBrowseRom();
    if (m_browseRomCombo)
    {
        const QString name = m_browseRomCombo->currentText();
        m_pickerName->setText(name);
        // Shown only while the picker cuts the name off (setToolTipWhenElided in buildPlayBar).
        m_browseRomCombo->setToolTip(name);
        m_pickerName->setRole(rom.isEmpty() ? Role::Muted : Role::Ink);
        m_pickerTile->setGame(name, coverPathForMd5(rom.value("md5").toString()));
    }
    if (!m_liveGallery || !m_roomsColumn)
        return;
    m_liveGallery->setThisGameAvailable(!rom.isEmpty());
    m_roomsColumn->setThisGameAvailable(!rom.isEmpty());
    onRoomListChanged();
}

// Local cover art for a game in the library, found the way the ROM browser
// finds it: by file name, MD5 or good name, in the user's Covers directory.
QString RollbackLobbyDialog::coverPathForMd5(const QString& md5)
{
    if (md5.isEmpty())
        return QString();
    const auto known = m_coverPaths.constFind(md5);
    if (known != m_coverPaths.constEnd())
        return known.value();

    QString found;
    const QString file = localRomPathForMd5(md5);
    if (!file.isEmpty())
    {
        const QString directory = QString::fromStdString(CoreGetUserDataDirectory().string())
            + CORE_DIR_SEPERATOR_STR + QStringLiteral("Covers");
        const QStringList names = { QFileInfo(file).completeBaseName(), md5,
                                    QString::fromStdString(m_roms.value(file).GoodName) };
        for (QString name : names)
        {
            for (const QChar c : QString(":<>\"/\\|?*"))
                name.replace(c, "_");
            if (name.isEmpty())
                continue;
            for (const char* ext : { ".png", ".jpg", ".jpeg" })
            {
                const QString path = directory + CORE_DIR_SEPERATOR_STR + name + QLatin1String(ext);
                if (QFile::exists(path))
                {
                    found = path;
                    break;
                }
            }
            if (!found.isEmpty())
                break;
        }
    }
    m_coverPaths.insert(md5, found);
    return found;
}

// ──────────────────────────────────────────────────────────────────────
//  Show / close
// ──────────────────────────────────────────────────────────────────────

void RollbackLobbyDialog::showEvent(QShowEvent* event)
{
    QDialog::showEvent(event);
    if (!matchTransportInProgress() &&
        (m_client->state() == LobbyClient::ConnectionState::Disconnected ||
         m_client->state() == LobbyClient::ConnectionState::Failed))
    {
        QTimer::singleShot(0, this, [this]() {
            if (!isVisible() || m_connectPromptOpen ||
                m_client->state() == LobbyClient::ConnectionState::Connected)
                return;
            const QString message = m_connectPromptMessage;
            m_connectPromptMessage.clear();
            promptForUsername(message);
        });
    }
}

void RollbackLobbyDialog::closeEvent(QCloseEvent* event)
{
    if (m_client)
        m_client->disconnectFromServer();
    // Leaving the lobby leaves the room: its own window goes too.
    if (m_roomPopout)
        m_roomPopout->hide();
    QDialog::closeEvent(event);
}

bool RollbackLobbyDialog::eventFilter(QObject* watched, QEvent* event)
{
    if (socialEventFilter(watched, event))
        return true;

    if (watched == m_playBar && event->type() == QEvent::Resize)
        fitBrowseActions();
    if (watched == m_roomCommands && event->type() == QEvent::Resize)
        fitRoomActions();
    if (watched == m_ticketPage && event->type() == QEvent::Resize)
    {
        refreshTicketFit();
        return QDialog::eventFilter(watched, event);
    }

    // Enter and Escape in the roster's name box stop here: the dialog would press
    // its default button for one and close the lobby for the other.
    if (m_rosterName && watched == m_rosterName && event->type() == QEvent::KeyPress)
    {
        const int key = static_cast<QKeyEvent*>(event)->key();
        if (key == Qt::Key_Return || key == Qt::Key_Enter)
        {
            submitRosterEditor();
            return true;
        }
        if (key == Qt::Key_Escape)
        {
            closeRosterEditor();
            return true;
        }
    }

    // The room's name: Enter sends it (the dialog would otherwise press its
    // default button). Escape puts the room's name back first, before the
    // settings popup closes on it and the edit finishes with the typed text.
    if (m_roomNameEdit && watched == m_roomNameEdit &&
        (event->type() == QEvent::KeyPress || event->type() == QEvent::ShortcutOverride))
    {
        const int key = static_cast<QKeyEvent*>(event)->key();
        if (key == Qt::Key_Escape)
        {
            m_roomNameEdit->setText(m_roomNameResync->isActive() ? m_sentRoomName : m_currentRoomName);
            if (event->type() == QEvent::KeyPress)
            {
                if (m_roomSettingsPanel)
                    m_roomSettingsPanel->hide();
                return true;
            }
        }
        else if (event->type() == QEvent::KeyPress && (key == Qt::Key_Return || key == Qt::Key_Enter))
        {
            commitRoomName();
            return true;
        }
    }

    if (m_playersTree && watched == m_playersTree->viewport())
    {
        // A click in the players-list viewport that doesn't land on a row clears
        // the selection, so a highlighted name can be dismissed by clicking off it.
        if (event->type() == QEvent::MouseButtonPress)
        {
            auto* me = static_cast<QMouseEvent*>(event);
            if (!m_playersTree->itemAt(me->position().toPoint()))
                m_playersTree->clearSelection();
        }
        return QDialog::eventFilter(watched, event);
    }

    // ── Seat reorder: start a drag from a seat's header ──
    if (m_canReorderSeats)
    {
        for (auto& s : m_seats)
        {
            if (!s.row || (watched != s.row->dragArea() && watched != s.row->dragHandle()))
                continue;
            if (event->type() == QEvent::MouseButtonPress)
            {
                auto* me = static_cast<QMouseEvent*>(event);
                // Other buttons go on as usual, so a right-click still opens the seat's menu.
                if (me->button() != Qt::LeftButton)
                    break;
                if (s.userId != 0)
                {
                    m_seatDragStartPos = me->globalPosition().toPoint();
                    m_seatDragSlot     = s.slot;
                }
                return true;
            }
            if (event->type() == QEvent::MouseButtonRelease)
            {
                if (static_cast<QMouseEvent*>(event)->button() != Qt::LeftButton)
                    break;
                m_seatDragSlot = 0;
                return true;
            }
            if (event->type() == QEvent::MouseMove)
            {
                auto* me = static_cast<QMouseEvent*>(event);
                if ((me->buttons() & Qt::LeftButton) && m_seatDragSlot != 0 &&
                    (me->globalPosition().toPoint() - m_seatDragStartPos).manhattanLength()
                        >= QApplication::startDragDistance())
                {
                    const int slot = m_seatDragSlot;
                    m_seatDragSlot = 0;
                    beginSeatDrag(slot, s.row, m_seatDragStartPos);
                    moveSeatDrag(me->globalPosition().toPoint());
                }
                return true;
            }
        }
    }

    return QDialog::eventFilter(watched, event);
}

void RollbackLobbyDialog::beginSeatDrag(int slot, PortCard* card, const QPoint& globalPos)
{
    if (slot < 1 || !card || m_seatDraggingSlot != 0)
        return;

    // The card a little smaller, so the ring on the seat under it shows around
    // it. It shrinks toward the grab point, which stays under the pointer.
    constexpr qreal kScale = 0.94;
    const QPixmap shot = card->grab();
    const qreal dpr = shot.devicePixelRatio();
    QPixmap lifted((QSizeF(shot.size()) * kScale).toSize());
    lifted.setDevicePixelRatio(dpr);
    lifted.fill(Qt::transparent);
    {
        QPainter painter(&lifted);
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        painter.drawPixmap(QRectF(QPointF(), QSizeF(lifted.size()) / dpr), shot, QRectF(shot.rect()));
    }
    m_seatGhost = new QLabel(m_roomWindow);
    m_seatGhost->setObjectName("SeatDragGhost");
    m_seatGhost->setAttribute(Qt::WA_TransparentForMouseEvents);
    m_seatGhost->setPixmap(lifted);
    m_seatGhost->resize((QSizeF(lifted.size()) / dpr).toSize());
    auto* shadow = new QGraphicsDropShadowEffect(m_seatGhost);
    shadow->setBlurRadius(28);
    shadow->setOffset(0, 10);
    shadow->setColor(QColor(0, 0, 0, isDarkTheme() ? 150 : 70));
    m_seatGhost->setGraphicsEffect(shadow);
    m_seatGhostGrab = (QPointF(card->mapFromGlobal(globalPos)) * kScale).toPoint();

    m_seatDraggingSlot = slot;
    card->setLifted(true);
    m_seatDragTracker = new SeatDragTracker(
        [this](const QPoint& pos) { moveSeatDrag(pos); },
        [this](const QPoint& pos, bool drop) { endSeatDrag(pos, drop); }, this);
    qApp->installEventFilter(m_seatDragTracker);
    QApplication::setOverrideCursor(Qt::ClosedHandCursor);
    moveSeatDrag(globalPos);
    m_seatGhost->show();
    m_seatGhost->raise();
}

void RollbackLobbyDialog::moveSeatDrag(const QPoint& globalPos)
{
    if (!m_seatGhost)
        return;
    m_seatGhost->move(m_roomWindow->mapFromGlobal(globalPos) - m_seatGhostGrab);
    int target = seatSlotAtPos(m_seatsBox->mapFromGlobal(globalPos));
    if (target == m_seatDraggingSlot)
        target = 0;
    if (target == m_seatDropSlot)
        return;
    m_seatDropSlot = target;
    for (auto& s : m_seats)
    {
        if (s.row)
            s.row->setDropTarget(s.slot == target);
    }
}

void RollbackLobbyDialog::endSeatDrag(const QPoint& globalPos, bool drop)
{
    if (m_seatDraggingSlot == 0)
        return;
    const int from = m_seatDraggingSlot;
    const int to = drop ? seatSlotAtPos(m_seatsBox->mapFromGlobal(globalPos)) : 0;
    m_seatDraggingSlot = 0;
    m_seatDropSlot = 0;

    // This can run inside the tracker's own filter, so it's deleted later.
    qApp->removeEventFilter(m_seatDragTracker);
    m_seatDragTracker->deleteLater();
    m_seatDragTracker = nullptr;
    QApplication::restoreOverrideCursor();
    m_seatGhost->hide();
    m_seatGhost->deleteLater();
    m_seatGhost = nullptr;
    for (auto& s : m_seats)
    {
        if (!s.row)
            continue;
        s.row->setLifted(false);
        s.row->setDropTarget(false);
    }

    if (!m_client || !m_canReorderSeats || to < 1 || to == from)
        return;
    if (m_currentRoomState == QLatin1String("in_game"))
        requestReseat(from, to);
    else
        m_client->swapSeats(from, to);
}

int RollbackLobbyDialog::seatSlotAtPos(const QPoint& pos) const
{
    // A scrolled-off seat can be behind the settings or banner.
    if (m_roomWindow->isListMode() && !m_seatsBox->parentWidget()->rect().contains(m_seatsBox->mapToParent(pos)))
        return 0;
    // pos is in m_seatsBox coordinates (the drop target). Seat cards are its
    // direct children, so their geometry() is in the same space.
    for (const auto& s : m_seats)
    {
        if (s.row && s.row->isVisible() && s.row->geometry().contains(pos))
            return s.slot;
    }
    return 0;
}

QString RollbackLobbyDialog::localRomPathForMd5(const QString& md5) const
{
    if (md5.isEmpty())
        return QString();
    for (auto it = m_roms.constBegin(); it != m_roms.constEnd(); ++it)
    {
        if (QString::fromStdString(it.value().MD5).compare(md5, Qt::CaseInsensitive) == 0)
            return it.key();
    }
    return QString();
}

QString RollbackLobbyDialog::prefillUsername() const
{
    // Prefer a previously saved lobby name, then the Kaillera username, then the
    // OS username. Conform whatever we pick to the lobby's allowed charset/length.
    QSettings s("RMG-K", "n02");
    QString name = s.value("Lobby/Username").toString().trimmed();

    if (name.isEmpty())
    {
        const QString kaillera = QString::fromStdString(
            CoreSettingsGetStringValue(SettingsID::Kaillera_Username)).trimmed();
        if (!kaillera.isEmpty() && kaillera != "Player")
        {
            name = kaillera;
        }
    }

    if (name.isEmpty())
    {
        QByteArray envUser = qgetenv("USER");
        if (envUser.isEmpty())
        {
            envUser = qgetenv("USERNAME");
        }
        name = QString::fromUtf8(envUser).trimmed();
    }

    return LobbyConnectDialog::fitUsername(name);
}

void RollbackLobbyDialog::promptForUsername(const QString& statusMessage)
{
    if (m_connectPromptOpen || !isVisible() || matchTransportInProgress() ||
        m_client->state() == LobbyClient::ConnectionState::Connected)
        return;

    m_connectPromptOpen = true;
    LobbyConnectDialog prompt(this);
    prompt.setUsername(prefillUsername());
    prompt.setStatusMessage(statusMessage);
    const int result = prompt.exec();
    m_connectPromptOpen = false;

    if (result != QDialog::Accepted)
    {
        // A new name the lobby refused: cancelling goes back to the old one.
        if (!m_renameFallbackUsername.isEmpty())
        {
            const QString previous = m_renameFallbackUsername;
            m_renameFallbackUsername.clear();
            QSettings("RMG-K", "n02").setValue("Lobby/Username", previous);
            connectAs(previous, m_serverUrl);
            return;
        }
        close();
        return;
    }
    connectAs(prompt.username(), prompt.serverUrl());
}

void RollbackLobbyDialog::changeUsername()
{
    if (matchTransportInProgress() || m_client->state() != LobbyClient::ConnectionState::Connected)
        return;
    LobbyConnectDialog prompt(this);
    prompt.setRenameMode();
    prompt.setUsername(m_username);
    if (m_currentRoomId != 0)
        prompt.setStatusMessage(tr("Changing your name reconnects you, so you'll leave your room."));
    m_connectPromptOpen = true;
    const int result = prompt.exec();
    m_connectPromptOpen = false;
    // The connection dropped while the prompt was open, so the usual prompt
    // never came: this one stands in for it.
    const LobbyClient::ConnectionState state = m_client->state();
    if (state == LobbyClient::ConnectionState::Disconnected || state == LobbyClient::ConnectionState::Failed)
    {
        if (result == QDialog::Accepted)
            connectAs(prompt.username(), m_serverUrl);
        else
            promptForUsername(m_connectPromptMessage);
        return;
    }
    // Cancel, or the same name: nothing changes, and you stay connected.
    if (result != QDialog::Accepted || prompt.username() == m_username ||
        state != LobbyClient::ConnectionState::Connected)
        return;
    m_renameUsername = prompt.username();
    m_renameFallbackUsername = m_username;
    m_client->disconnectFromServer(); // onClientStateChanged reconnects under the new name
}

QString RollbackLobbyDialog::rejoinBlocked() const
{
    if (m_client->state() != LobbyClient::ConnectionState::Connected)
        return tr("You're not connected.");
    if (matchTransportInProgress())
        return tr("Finish your match first.");
    if (m_currentRoomId != 0)
        return tr("Leave your room first.");
    if (m_spectatingMatchId != 0 || m_pendingSpectate.matchId != 0 || m_viewerHost->count() > 0)
        return tr("Stop watching first.");
    if (m_quickMatchActive)
        return tr("Stop searching first.");
    if (m_pingCheck.roomId != 0)
        return tr("You're joining a room.");
    if (m_outgoingChallenge.id != 0 || m_acceptedChallenge.id != 0)
        return tr("Cancel your challenge first.");
    // The lobby drops them with the connection.
    if (!m_client->localPlayers().isEmpty())
        return tr("Remove the other players on this PC first.");
    return QString();
}

void RollbackLobbyDialog::rejoinLobby()
{
    if (!rejoinBlocked().isEmpty())
        return;
    m_rejoining = true;
    m_client->disconnectFromServer(); // onClientStateChanged reconnects
}

void RollbackLobbyDialog::connectAs(const QString& username, const QString& serverUrl)
{
    m_username  = username;
    m_serverUrl = serverUrl;

    // A new WebSocket session has no claim on a room from the previous server
    // session. This is normally already cleared by the disconnect handler, but
    // doing it here as well makes every reconnect start from a clean lobby.
    clearServerRoomSnapshot();
    updateServerMeta();
    // The server compares libraries so a challenge can offer games both players have.
    // The lobby reads no more than this, and a much longer HELLO wouldn't fit in a message.
    constexpr int maxRomHashes = 20'000;
    QStringList romHashes;
    for (const CoreRomSettings& rom : m_roms)
    {
        if (romHashes.size() == maxRomHashes)
            break;
        romHashes << QString::fromStdString(rom.MD5);
    }
    m_client->connectToServer(m_serverUrl, m_username, romHashes, QString());
}

bool RollbackLobbyDialog::matchTransportInProgress() const
{
    return m_emulationActive || m_awaitingEmulationStart ||
           (m_client && m_client->matchTransportActive());
}

void RollbackLobbyDialog::showMatchConnectionLostNotice()
{
    const QString notice = tr("Error: lost connection to server. You can continue the game but without chat.");
    if (m_connectPromptMessage.isEmpty())
        m_connectPromptMessage = notice;

    if (!m_matchConnectionLostNoticeShown)
    {
        appendChatSystemLine(CHANNEL_ROOM, notice);
        emit matchServerConnectionLost(notice);
        m_matchConnectionLostNoticeShown = true;
    }

    // Broadcast and spectator traffic use the WebSocket, unlike gameplay.
    // Detach the recording tee and stop attempting uploads while offline.
    stopBroadcast();
}

// ──────────────────────────────────────────────────────────────────────
//  Connection events
// ──────────────────────────────────────────────────────────────────────

void RollbackLobbyDialog::onClientStateChanged(LobbyClient::ConnectionState s)
{
    const bool connected = (s == LobbyClient::ConnectionState::Connected);
    if (connected)
        m_matchConnectionLostNoticeShown = false;
    // Ping probing runs for the whole connection lifetime — it feeds the
    // players-list hover tooltips in the lobby, not just seated peers.
    if (m_pingProbeTimer)
    {
        if (connected && !m_pingProbeTimer->isActive())
            m_pingProbeTimer->start();
        else if (!connected)
            m_pingProbeTimer->stop();
    }
    refreshChatInput();
    refreshLocalRoster();
    if (m_quickMatchBtn)
        m_quickMatchBtn->setEnabled(connected && m_currentRoomId == 0);
    if (m_createRoomBtn)
        m_createRoomBtn->setEnabled(connected && m_currentRoomId == 0);

    if (s == LobbyClient::ConnectionState::Disconnected ||
        s == LobbyClient::ConnectionState::Failed)
    {
        emit liveReplayViewerCountCleared();
        // A live replay arrives over this connection, so watching can't outlive
        // it. End the watch (closing the lobby window lands here too) instead of
        // leaving playback frozen, waiting for data that will never come. The
        // server drops a disconnected viewer itself.
        m_pendingSpectate = PendingSpectate{};
        if (m_spectatingMatchId != 0)
        {
            m_spectateChatLines.remove(m_spectatingMatchId);
            m_streamTitles.remove(m_spectatingMatchId);
            m_spectatingMatchId = 0;
            m_spectateStreamArmed = false;
            refreshSpectatorChatAvailability();
            emit spectateStreamClosed(QStringLiteral("disconnected"));
        }
        // The viewer windows' streams come over this connection too.
        m_viewerHost->closeAll();
        refreshWatchTracker();
        clearPlayerRows();
        m_quickMatchActive = false;
        // Room numbers start over when the server does.
        m_acceptedContent.clear();
        m_sentContent.clear();
        m_watchRequests.clear();
        m_watchOnceClosed.clear();
        // The client dropped its side of a ping check with the connection.
        m_pingCheck = PendingPingCheck{};
        m_roomSwitch = {};
        m_joinSentRoomId = 0;
        resetSocialState();
        // An idle warning is the lobby's to keep or take back; without it, it's
        // stale. A match this PC plays goes on reporting once it's back.
        clearIdleWarning();

        if (m_chatViewLobby) m_chatViewLobby->clear();
        if (matchTransportInProgress())
        {
            // Only the active match and its established ICE agents survive a
            // lobby outage. The room identity and roster are server-owned and
            // are already stale, so remove them from the UI immediately.
            showMatchConnectionLostNotice();
            clearServerRoomSnapshot();
        }
        else
        {
            m_currentMatchId = 0;
            m_awaitingEmulationStart = false;
            m_emulationActive = false;
            endLiveRollbackSettings();
            clearServerRoomSnapshot();
        }
    }
    updateServerMeta();
    updateUserChip();
    m_liveGallery->setOffline(!connected);
    m_roomsColumn->setOffline(!connected);
    onRoomListChanged();

    if (connected)
        m_renameFallbackUsername.clear();

    // Changing your name: straight back in under the new one.
    if (s == LobbyClient::ConnectionState::Disconnected && !m_renameUsername.isEmpty())
    {
        const QString name = m_renameUsername;
        m_renameUsername.clear();
        QTimer::singleShot(0, this, [this, name]() { connectAs(name, m_serverUrl); });
        return;
    }

    // Rejoining: back in under the same name, once the lobby has let it go.
    if (s == LobbyClient::ConnectionState::Disconnected && m_rejoining)
    {
        m_rejoining = false;
        constexpr int kRejoinDelayMs = 500;
        QTimer::singleShot(kRejoinDelayMs, this, [this]() {
            if (isVisible() && !m_connectPromptOpen && m_client->state() == LobbyClient::ConnectionState::Disconnected)
                connectAs(m_username, m_serverUrl);
        });
        return;
    }

    // A normal disconnect returns to the username prompt. Failed connections
    // are reopened by the error slots below so the server's message is retained.
    if (s == LobbyClient::ConnectionState::Disconnected && isVisible() &&
        !matchTransportInProgress() &&
        !m_connectPromptOpen)
    {
        QTimer::singleShot(0, this, [this]() {
            if (!isVisible() || m_connectPromptOpen || matchTransportInProgress() ||
                m_client->state() == LobbyClient::ConnectionState::Connected)
                return;
            const QString message = m_connectPromptMessage;
            m_connectPromptMessage.clear();
            promptForUsername(message);
        });
    }
}

void RollbackLobbyDialog::onHelloFailed(const QString& reason)
{
    QString human = reason;
    if (reason == "username_taken")    human = tr("That username is already in use, or looks too much like one that is.");
    else if (reason == "invalid_name") human = tr("That name can't be used. Names are 2 to 20 letters, numbers, or _ - . "
                                                  "in one alphabet, and at most 10 Japanese, Chinese or Korean characters.");
    else if (reason == "invalid_hello") human = tr("Server rejected the connection handshake.");
    else if (reason == "invalid_payload") human = tr("That username isn't allowed.");
    else if (reason == "version_mismatch") human =
        tr("Your RMG-K client is out of date. This lobby requires version 0.9.13 "
        "or vdev-2367 or newer.");
    else if (reason == "server_full") human = tr("The lobby is currently full.");

    m_connectPromptMessage = human;
    if (matchTransportInProgress())
    {
        showMatchConnectionLostNotice();
        return;
    }
    QTimer::singleShot(0, this, [this]() {
        if (!isVisible() || m_connectPromptOpen || matchTransportInProgress())
            return;
        const QString message = m_connectPromptMessage;
        m_connectPromptMessage.clear();
        promptForUsername(message);
    });
}

void RollbackLobbyDialog::onConnectError(const QString& msg)
{
    m_connectPromptMessage = tr("Couldn't reach the lobby: %1").arg(msg);
    if (matchTransportInProgress())
    {
        showMatchConnectionLostNotice();
        return;
    }
    QTimer::singleShot(0, this, [this]() {
        if (!isVisible() || m_connectPromptOpen || matchTransportInProgress())
            return;
        const QString message = m_connectPromptMessage;
        m_connectPromptMessage.clear();
        promptForUsername(message);
    });
}

namespace
{
// The lobby server closes a room when its host leaves, ending a match that's
// running, and never hands the room to anyone else: the host's way out says so.
void labelLeaveRoomButton(LobbyButton* button, bool host, bool inMatch)
{
    if (!button)
        return;
    button->setText(host ? RollbackLobbyDialog::tr("Close Room") : RollbackLobbyDialog::tr("Leave Room"));
    button->setToolTip(host && inMatch
        ? RollbackLobbyDialog::tr("Ends the match for everyone.")
        : QString());
}
} // namespace

void RollbackLobbyDialog::refreshPlayBar()
{
    if (!m_playBar || !m_client)
        return;

    const Tokens& t = LobbyTheme::tokens();
    const auto setValues = [this](const QString& firstValue, const QString& firstCaption,
                                  const QString& secondValue, const QString& secondCaption) {
        m_ticketValues[0]->setText(firstValue);
        m_ticketCaptions[0]->setText(firstCaption.toUpper());
        m_ticketValues[1]->setText(secondValue);
        m_ticketCaptions[1]->setText(secondCaption.toUpper());
        giveCapsHeadroom(m_ticketValues[0]);
        giveCapsHeadroom(m_ticketValues[1]);
        m_ticketValueWanted[0] = !firstValue.isEmpty();
        m_ticketValueWanted[1] = !secondValue.isEmpty();
    };
    const auto setTicket = [&](const QString& title, const QColor& color, const QString& lead, const QString& rest) {
        m_playBarStack->setCurrentIndex(1);
        m_ticketTitleText = title.toUpper();
        m_ticketTitle->setText(m_ticketTitleText);
        // Without it the two lines also sit high in the bar.
        giveCapsHeadroom(m_ticketTitle);
        // This runs every second while a ticket shows; a stylesheet isn't free.
        const QString titleStyle = QString("color: %1;").arg(color.name());
        if (m_ticketTitle->styleSheet() != titleStyle)
            m_ticketTitle->setStyleSheet(titleStyle);
        // The whole line shows as its tooltip only while it's cut off.
        m_ticketSub->setLead(lead);
        m_ticketSub->setText(rest);
    };

    refreshPlayBarButtons();
    scheduleChallengeTrayRefresh();

    const bool inRoom = m_currentRoomId != 0;
    // The room on the lobby's own page has its controls under its seats: the
    // header only says how it stands then. Browsing, or with the room in a
    // window of its own, the header is also the way back to it.
    const bool showingRoom = inRoom && roomWindowOpen();
    m_ticketLeave->setVisible(inRoom && !showingRoom && !inLiveMatch());
    m_ticketDrop->setVisible(inRoom && !showingRoom && inLiveMatch());
    m_ticketLed->setVisible(false);
    m_ticketAction->setVisible(!showingRoom);
    m_ticketAction->setAccessibleName(QString());
    m_ticketAction->setToolTip(QString());
    if (inRoom)
    {
        const bool inGame = m_currentRoomState == QLatin1String("in_game");
        const MatchStatus status = inGame ? matchStatus() : MatchStatus();
        QString name = m_currentRoomName;
        const auto room = m_client->rooms().constFind(m_currentRoomId);
        if (name.isEmpty() && room != m_client->rooms().constEnd())
            name = room->name;
        if (name.isEmpty())
            name = tr("Your room");
        // In the color scheme's color, like the match banner in the room.
        setTicket(inGame ? status.title : tr("You're in a room"), t.accentInk, name,
                  m_currentRoomGame.isEmpty() || m_currentRoomGame == name ? QString()
                                                                           : QStringLiteral(" · ") + m_currentRoomGame);
        // The seats taken, then the match's clock, or what the room's chat
        // has that hasn't been seen (it's out of sight with the room).
        const QString seats = m_roomMaxPlayers > 0 ? QStringLiteral("%1/%2").arg(m_roomSeatedCount).arg(m_roomMaxPlayers)
                                                   : QString();
        const int unread = chatTabShown(kChatTabRoom) ? 0 : m_chatUnread[kChatTabRoom];
        if (!status.clock.isEmpty())
            setValues(seats, tr("players"), status.clock, tr("elapsed"));
        else if (unread > 0)
            setValues(seats, tr("players"),
                      (m_chatMentioned[kChatTabRoom] ? QStringLiteral("@") : QString()) +
                          (unread > 99 ? QStringLiteral("99+") : QString::number(unread)),
                      tr("unread"));
        else
            setValues(seats, tr("players"), QString(), QString());
        m_ticketSpinner->setVisible(false);
        m_ticketBadge->setVisible(!inGame);
        m_ticketBadge->setIconAndColors(QStringLiteral("home-4-line"), t.accentInk, t.accentTint);
        m_ticketLed->setVisible(inGame);
        m_ticketLed->setColor(t.accentInk);
        // Back to the room: in a window of its own, that window to the front.
        const bool popped = m_roomWindow && m_roomWindow->isPoppedOut();
        m_ticketAction->setText(popped ? tr("Go to room") : tr("Return to room"));
        m_ticketAction->setAccessibleName(m_ticketAction->text());
        m_ticketAction->setKind(LobbyButton::Kind::Primary);
        m_ticketAction->setIconName(popped ? QStringLiteral("arrow-right-up-line") : QStringLiteral("arrow-right-line"));
    }
    else if (m_pingCheck.roomId != 0)
    {
        // Not blocking anything: the join goes ahead (or is turned away) once
        // the ping lands, and Cancel drops it.
        setTicket(tr("Measuring ping…"), t.warn, tr("Your connection to %1").arg(m_pingCheck.hostName),
                  m_pingCheck.roomName.isEmpty() ? QString() : QStringLiteral(" · ") + m_pingCheck.roomName);
        setValues(tr("≤%1 ms").arg(m_pingCheck.maxPing), tr("room limit"), QString(), QString());
        m_ticketBadge->setIconAndColors(QString(), t.warn, t.warnTint);
        m_ticketBadge->setVisible(true);
        m_ticketSpinner->setColors(t.warnTint, t.warn);
        m_ticketSpinner->setVisible(true);
        m_ticketAction->setText(tr("Cancel"));
        m_ticketAction->setKind(LobbyButton::Kind::Secondary);
        m_ticketAction->setIconName(QStringLiteral("close-line"));
    }
    else if (m_quickMatchActive)
    {
        setTicket(tr("Searching…"), t.warn, m_searchingGame, QString());
        setValues(formatMatchDuration(m_searchStartedMs), tr("elapsed"),
                  QString::number(std::max(1, m_searchQueueSize)), tr("in queue"));
        m_ticketBadge->setIconAndColors(QString(), t.warn, t.warnTint);
        m_ticketBadge->setVisible(true);
        m_ticketSpinner->setColors(t.warnTint, t.warn);
        m_ticketSpinner->setVisible(true);
        m_ticketAction->setText(tr("Cancel"));
        m_ticketAction->setKind(LobbyButton::Kind::Secondary);
        m_ticketAction->setIconName(QStringLiteral("close-line"));
    }
    else if (m_spectatingMatchId != 0)
    {
        QString lead;
        QString game;
        qint64 startedAt = 0;
        int viewers = 0;
        for (const auto& room : m_client->rooms())
        {
            if (room.matchId != m_spectatingMatchId)
                continue;
            lead = room.playerNames.isEmpty() ? room.name : room.playerNames.join(tr(" vs "));
            game = room.romName;
            startedAt = room.startedAtMs;
            viewers = room.viewerCount;
            break;
        }
        setTicket(tr("Watching"), t.stateWatch, lead,
                  game.isEmpty() ? QString() : QStringLiteral(" · ") + game);
        setValues(formatMatchDuration(startedAt), tr("live"), QString::number(viewers), tr("watching"));
        m_ticketSpinner->setVisible(false);
        m_ticketBadge->setVisible(true);
        m_ticketBadge->setIconAndColors(QStringLiteral("eye-line"), t.stateWatch, t.watchTint);
        m_ticketAction->setText(tr("Stop watching"));
        m_ticketAction->setKind(LobbyButton::Kind::Secondary);
        m_ticketAction->setIconName(QStringLiteral("stop-fill"));
    }
    else
    {
        m_playBarStack->setCurrentIndex(0);
        m_ticketSpinner->setVisible(false);
    }
    refreshTicketFit();
}

// Short of room the ticket's numbers go, the second first; its words elide.
void RollbackLobbyDialog::refreshTicketFit()
{
    if (!m_ticketPage)
        return;
    const int spacing = static_cast<QBoxLayout*>(m_ticketPage->layout())->spacing();
    int words = 150;
    int returnWidth = 0;
    auto* exitButton = m_ticketDrop->isHidden() ? m_ticketLeave : m_ticketDrop;
    if (!exitButton->isHidden())
    {
        words = QFontMetrics(m_ticketTitle->font()).horizontalAdvance(m_ticketTitleText);
        // Short of room, the way back to the room goes to its arrow before
        // the status goes to its badge.
        const QString label = m_ticketAction->accessibleName();
        m_ticketAction->setText(label);
        const int actionWidth = m_ticketAction->sizeHint().width();
        const int free = m_ticketPage->width() - 30 - 3 * spacing - exitButton->sizeHint().width() - actionWidth;
        const bool compact = free < words;
        if (compact)
            m_ticketAction->setText(QString());
        else
            returnWidth = actionWidth;
        m_ticketAction->setToolTip(compact ? label : QString());
    }
    m_ticketAction->setMinimumWidth(returnWidth);
    int need = 30 + spacing + words;
    for (const LobbyButton* button : { exitButton, m_ticketAction })
    {
        if (!button->isHidden())
            need += spacing + std::max(button->minimumWidth(), button->sizeHint().width());
    }
    // The numbers follow the words, after a rule.
    bool numbers = false;
    for (int i = 0; i < 2; ++i)
    {
        const int width = m_ticketValueBoxes[i]->sizeHint().width();
        const int rule = numbers ? 0 : spacing + 1;
        const bool show = m_ticketValueWanted[i] && need + rule + spacing + width <= m_ticketPage->width();
        if (show)
        {
            need += rule + spacing + width;
            numbers = true;
        }
        if (m_ticketValueBoxes[i]->isHidden() == show)
            m_ticketValueBoxes[i]->setVisible(show);
    }
    if (m_ticketDivider->isHidden() == numbers)
        m_ticketDivider->setVisible(numbers);
    const int width = std::min(m_ticketPage->width() - (need - words), TICKET_WORDS_MAX);
    const bool badgeOnly = !exitButton->isHidden() && width < 60;
    m_ticketTitle->setVisible(!badgeOnly);
    m_ticketSub->setVisible(!badgeOnly);
    m_ticketBadge->parentWidget()->setToolTip(badgeOnly ? m_ticketTitleText : QString());
    m_ticketTitle->setText(QFontMetrics(m_ticketTitle->font()).elidedText(m_ticketTitleText, Qt::ElideRight, std::max(0, width)));
    // No wider than its words, so the numbers sit right after them: the title
    // or the line under it, whichever is longer, up to TICKET_WORDS_MAX.
    // Short of room it shrinks (the words elide).
    const int title = QFontMetrics(m_ticketTitle->font()).horizontalAdvance(m_ticketTitleText);
    const int natural = badgeOnly ? 30
                                  : 30 + spacing + std::min(std::max(title, m_ticketSub->sizeHint().width()), TICKET_WORDS_MAX) + 2;
    if (m_ticketIdentity->maximumWidth() != natural)
        m_ticketIdentity->setMaximumWidth(natural);

    // The group centered in the bar, as the idle launcher is (fitBrowseActions):
    // what it doesn't take, half each side. Short of room it runs edge to edge.
    auto* lay = static_cast<QBoxLayout*>(m_ticketPage->layout());
    int group = natural;
    for (QWidget* part : { m_ticketDivider, m_ticketValueBoxes[0], m_ticketValueBoxes[1], static_cast<QWidget*>(m_ticketLeave),
                           static_cast<QWidget*>(m_ticketDrop), static_cast<QWidget*>(m_ticketAction) })
    {
        if (!part->isHidden())
            group += spacing + lay->itemAt(lay->indexOf(part))->sizeHint().width();
    }
    const int spare = std::max(0, m_ticketPage->width() - group);
    const QMargins margins(spare / 2, 0, spare - spare / 2, 0);
    if (lay->contentsMargins() != margins)
        lay->setContentsMargins(margins);
}

void RollbackLobbyDialog::onPlayBarActionClicked()
{
    if (m_currentRoomId != 0)
    {
        // The room's page in the lobby, or its own window to the front.
        switchToInRoomView();
    }
    else if (m_pingCheck.roomId != 0)
    {
        cancelPendingPingCheck();
    }
    else if (m_quickMatchActive)
    {
        m_client->quickMatchCancel();
    }
    else if (m_spectatingMatchId != 0)
    {
        m_pendingSpectate = PendingSpectate{};
        emit spectateStreamClosed(QStringLiteral("stopped"));
    }
}

void RollbackLobbyDialog::refreshPlayBarButtons()
{
    if (!m_quickMatchBtn || !m_createRoomBtn || !m_client)
        return;
    const bool free = m_client->state() == LobbyClient::ConnectionState::Connected && m_currentRoomId == 0 &&
                      m_outgoingChallenge.id == 0;
    m_quickMatchBtn->setEnabled(free);
    m_createRoomBtn->setEnabled(free && !m_quickMatchActive);
}

// The players panel's count. The top bar no longer counts players and rooms:
// the panels' headings do (Open rooms counts its own).
void RollbackLobbyDialog::updateServerMeta()
{
    if (!m_playersCount)
        return;
    if (m_client->state() != LobbyClient::ConnectionState::Connected)
    {
        m_playersCount->clear();
        return;
    }
    m_playersCount->setText(QString::number(m_client->users().size()));
}

// ──────────────────────────────────────────────────────────────────────
//  Presence
// ──────────────────────────────────────────────────────────────────────

void RollbackLobbyDialog::onPresenceFull()
{
    clearPlayerRows();
    for (auto it = m_client->users().constBegin(); it != m_client->users().constEnd(); ++it)
    {
        auto* row = new QTreeWidgetItem();
        m_userItems.insert(it.key(), row);
        refreshPlayerRow(row, it.value());
    }
    refreshPlayerGroups();
    updateServerMeta();
    updateUserChip();
    noteSelfPresence();
    scheduleChallengeTrayRefresh();
    // Who's watching is named by presence.
    refreshSpectatorStrip();
}

void RollbackLobbyDialog::onUserAdded(quint64 userId)
{
    // Someone in the challenge log may be back.
    scheduleChallengeTrayRefresh();
    const auto& users = m_client->users();
    auto it = users.constFind(userId);
    if (it == users.constEnd()) return;

    auto* row = new QTreeWidgetItem();
    m_userItems.insert(userId, row);
    refreshPlayerRow(row, it.value());
    refreshPlayerGroups();
    updateServerMeta();
    // A viewer the list only counted until now.
    if (m_spectatorListBox->isVisibleTo(m_spectatorListBox->parentWidget()))
        refreshSpectatorStrip();
}

void RollbackLobbyDialog::onUserRemoved(quint64 userId)
{
    scheduleChallengeTrayRefresh();
    m_privateChats->markGone(userId);
    if (m_spectatorListBox->isVisibleTo(m_spectatorListBox->parentWidget()))
        refreshSpectatorStrip();
    auto it = m_userItems.find(userId);
    if (it == m_userItems.end()) return;
    delete it.value();
    m_userItems.erase(it);
    refreshPlayerGroups();
    updateServerMeta();
}

void RollbackLobbyDialog::onUserUpdated(quint64 userId)
{
    // In a match or out of one, challenges on or off: the log's rows follow.
    scheduleChallengeTrayRefresh();
    if (userId == m_client->selfUserId())
        noteSelfPresence();
    auto it = m_userItems.find(userId);
    if (it == m_userItems.end()) return;
    const auto& users = m_client->users();
    auto userIt = users.constFind(userId);
    if (userIt == users.constEnd()) return;
    refreshPlayerRow(it.value(), userIt.value());
    refreshPlayerGroups();
    refreshPrivateMessageStatus(userId);
    if (userId == m_client->selfUserId())
        updateUserChip();
    for (auto& seat : m_seats)
    {
        if (seat.userId == userId && seat.row)
        {
            seat.row->setConnection(userIt->connection);
            const QString country = userIt->anonymous ? QString() : userIt->country;
            seat.row->setCountry(country, countryTooltip(country));
            break;
        }
    }
    refreshSpectatorRow(userId);
}

// Their row in the list of who's watching, if they have one.
void RollbackLobbyDialog::refreshSpectatorRow(quint64 userId)
{
    const auto user = m_client->users().constFind(userId);
    if (user == m_client->users().constEnd())
        return;
    for (int i = 0; i < m_spectatorList->topLevelItemCount(); ++i)
    {
        if (m_spectatorList->topLevelItem(i)->data(0, Qt::UserRole).toULongLong() == userId)
        {
            fillPlayerItem(m_spectatorList->topLevelItem(i), user.value());
            break;
        }
    }
}

void RollbackLobbyDialog::clearPlayerRows()
{
    qDeleteAll(m_userItems);
    m_userItems.clear();
    if (m_selfRowBox)
        m_selfRowBox->hide();
    refreshPlayerGroups();
}

// Which heading a presence state lists under.
QTreeWidgetItem* RollbackLobbyDialog::playerGroupForState(const QString& state) const
{
    enum { Searching, Playing, Watching, InRooms, Online };
    if (m_playerGroups.size() <= Online)
        return nullptr;
    if (state == QLatin1String("searching"))  return m_playerGroups[Searching];
    if (state == QLatin1String("playing"))    return m_playerGroups[Playing];
    if (state == QLatin1String("spectating")) return m_playerGroups[Watching];
    if (state == QLatin1String("hosting") || state == QLatin1String("in_room"))
        return m_playerGroups[InRooms];
    return m_playerGroups[Online];
}

void RollbackLobbyDialog::placePlayerRow(QTreeWidgetItem* item, const LobbyClient::LobbyUser& u)
{
    // This PC's other players are listed in the roster instead.
    if (m_client->isLocalPlayer(u.id))
    {
        if (QTreeWidgetItem* parent = item->parent())
            parent->removeChild(item);
        else if (m_playersTree->indexOfTopLevelItem(item) >= 0)
            return;
        m_playersTree->addTopLevelItem(item);
        item->setHidden(true);
        return;
    }

    // This client's own row has its own place above the list.
    if (u.id == m_client->selfUserId())
    {
        if (m_selfRow->indexOfTopLevelItem(item) >= 0)
            return;
        if (QTreeWidgetItem* parent = item->parent())
            parent->removeChild(item);
        else if (const int index = m_playersTree->indexOfTopLevelItem(item); index >= 0)
            m_playersTree->takeTopLevelItem(index);
        m_selfRow->addTopLevelItem(item);
        m_selfRowBox->show();
        return;
    }

    QTreeWidgetItem* group = playerGroupForState(u.state);
    if (group == nullptr)
        return;
    // Already under the right heading: it only moves if the sort says so, say
    // because a ping landed.
    if (item->parent() == group)
    {
        const int index = group->indexOfChild(item);
        const bool inOrder = (index == 0 || !playerRowBefore(item, group->child(index - 1))) &&
                             (index == group->childCount() - 1 || !playerRowBefore(group->child(index + 1), item));
        if (inOrder)
            return;
    }
    const bool selected = item->isSelected();
    if (QTreeWidgetItem* parent = item->parent())
        parent->removeChild(item);
    else if (const int index = m_playersTree->indexOfTopLevelItem(item); index >= 0)
        m_playersTree->takeTopLevelItem(index);

    int position = 0;
    while (position < group->childCount() && playerRowBefore(group->child(position), item))
        ++position;
    group->insertChild(position, item);
    group->setExpanded(true);
    item->setSelected(selected);
}

bool RollbackLobbyDialog::playerRowBefore(const QTreeWidgetItem* a, const QTreeWidgetItem* b) const
{
    if (m_playerSort == PlayerSort::Ping)
    {
        // Unknown pings go last.
        const int pingA = a->data(0, kPingMsRole).toInt();
        const int pingB = b->data(0, kPingMsRole).toInt();
        const int keyA = pingA < 0 ? std::numeric_limits<int>::max() : pingA;
        const int keyB = pingB < 0 ? std::numeric_limits<int>::max() : pingB;
        if (keyA != keyB)
            return keyA < keyB;
    }
    else if (m_playerSort == PlayerSort::Region)
    {
        // In the regions' own order, then by country; unknown regions last.
        const int regionA = LobbyRegions::regionIndex(a->data(0, kRegionRole).toString());
        const int regionB = LobbyRegions::regionIndex(b->data(0, kRegionRole).toString());
        const int keyA = regionA < 0 ? std::numeric_limits<int>::max() : regionA;
        const int keyB = regionB < 0 ? std::numeric_limits<int>::max() : regionB;
        if (keyA != keyB)
            return keyA < keyB;
        const int country = a->data(0, kCountryRole).toString().compare(b->data(0, kCountryRole).toString());
        if (country != 0)
            return country < 0;
    }
    return a->text(0).compare(b->text(0), Qt::CaseInsensitive) < 0;
}

void RollbackLobbyDialog::resortPlayers()
{
    for (QTreeWidgetItem* group : m_playerGroups)
    {
        QList<QTreeWidgetItem*> rows = group->takeChildren();
        QSet<QTreeWidgetItem*> selected;
        for (QTreeWidgetItem* row : rows)
        {
            if (row->isSelected())
                selected.insert(row);
        }
        std::stable_sort(rows.begin(), rows.end(), [this](const QTreeWidgetItem* a, const QTreeWidgetItem* b) {
            return playerRowBefore(a, b);
        });
        group->addChildren(rows);
        for (QTreeWidgetItem* row : selected)
            row->setSelected(true);
    }
    refreshPlayerGroups();
}

bool RollbackLobbyDialog::playersFiltered() const
{
    return !m_playerRegionFilter.isEmpty() || m_playerHideWifi || m_playerMaxPing > 0;
}

// Every choice applies as it's ticked, with the menu still open.
void RollbackLobbyDialog::showPlayersFilterMenu()
{
    LobbyMenu menu(this);
    const auto save = [this]() {
        QSettings settings("RMG-K", "n02");
        settings.beginGroup("RollbackLobby/PlayerFilters");
        settings.setValue("Sort", static_cast<int>(m_playerSort));
        settings.setValue("Region", m_playerRegionFilter);
        settings.setValue("HideWifi", m_playerHideWifi);
        settings.setValue("MaxPing", m_playerMaxPing);
        settings.endGroup();
    };

    menu.addHeading(QString(), tr("Sort each list by"), false);
    auto* sorts = new QActionGroup(&menu);
    const auto addSort = [&](const QString& label, PlayerSort sort) {
        QAction* action = menu.addCheckItem(QString(), label, m_playerSort == sort, sorts);
        connect(action, &QAction::toggled, this, [this, sort, save](bool on) {
            if (!on)
                return;
            m_playerSort = sort;
            save();
            resortPlayers();
        });
    };
    addSort(tr("Name"), PlayerSort::Name);
    addSort(tr("Ping"), PlayerSort::Ping);
    addSort(tr("Region"), PlayerSort::Region);

    menu.addHeading(QString(), tr("Hide"), false);
    QAction* wifi = menu.addCheckItem(QStringLiteral("wifi-line"), tr("Players on Wi-Fi"), m_playerHideWifi);
    connect(wifi, &QAction::toggled, this, [this, save](bool on) {
        m_playerHideWifi = on;
        save();
        refreshPlayerGroups();
    });

    menu.addHeading(QString(), tr("Your ping to them"), false);
    auto* pings = new QActionGroup(&menu);
    for (const int limit : CreateRoomDialog::pingLimits())
    {
        QAction* action = menu.addPingItem(limit, CreateRoomDialog::pingLimitText(limit), m_playerMaxPing == limit, pings);
        connect(action, &QAction::toggled, this, [this, limit, save](bool on) {
            if (!on)
                return;
            m_playerMaxPing = limit;
            save();
            refreshPlayerGroups();
        });
    }

    // Only the regions someone is in, with how many.
    QMap<int, int> regions;
    for (const auto& user : m_client->users())
    {
        const int region = LobbyRegions::regionIndex(user.region);
        if (region >= 0)
            ++regions[region];
    }
    menu.addHeading(QString(), tr("Region"), false);
    auto* regionGroup = new QActionGroup(&menu);
    const auto addRegion = [&](const QString& label, const QString& code) {
        QAction* action = menu.addCheckItem(QString(), label, m_playerRegionFilter == code, regionGroup);
        connect(action, &QAction::toggled, this, [this, code, save](bool on) {
            if (!on)
                return;
            m_playerRegionFilter = code;
            save();
            refreshPlayerGroups();
        });
    };
    addRegion(tr("Every region"), QString());
    for (auto it = regions.constBegin(); it != regions.constEnd(); ++it)
    {
        const auto& region = LobbyRegions::kRegions[it.key()];
        const QString code = QString::fromUtf8(region.code.data(), int(region.code.size()));
        addRegion(QStringLiteral("%1 (%2)").arg(LobbyRegions::labelFor(code)).arg(it.value()), code);
    }
    // A region nobody's in any more stays listed while it's the filter.
    if (!m_playerRegionFilter.isEmpty() && !regions.contains(LobbyRegions::regionIndex(m_playerRegionFilter)))
        addRegion(QStringLiteral("%1 (0)").arg(LobbyRegions::labelFor(m_playerRegionFilter)), m_playerRegionFilter);

    menu.execBelow(m_playersFilterButton, Qt::AlignRight);
}

// Each heading shows how many players match the search and filters, and hides
// when none do.
void RollbackLobbyDialog::refreshPlayerGroups()
{
    if (!m_playersSearch)
        return;
    const QString search = m_playersSearch->text().trimmed();
    if (m_playersFilterButton)
        m_playersFilterButton->setIconColorOverride(playersFiltered() ? LobbyTheme::tokens().accentInk : QColor());
    for (QTreeWidgetItem* group : m_playerGroups)
    {
        int shown = 0;
        for (int i = 0; i < group->childCount(); ++i)
        {
            QTreeWidgetItem* child = group->child(i);
            const int ping = child->data(0, kPingMsRole).toInt();
            const bool match = (search.isEmpty() || child->text(0).contains(search, Qt::CaseInsensitive)) &&
                (m_playerRegionFilter.isEmpty() || child->data(0, kRegionRole).toString() == m_playerRegionFilter) &&
                (!m_playerHideWifi || !isWireless(child->data(0, kConnectionTypeRole).toString())) &&
                (m_playerMaxPing <= 0 || (ping >= 0 && ping <= m_playerMaxPing));
            child->setHidden(!match);
            shown += match ? 1 : 0;
        }
        group->setData(0, kGroupCountRole, shown);
        group->setHidden(shown == 0);
    }
}

void RollbackLobbyDialog::refreshPlayerRow(QTreeWidgetItem* item, const LobbyClient::LobbyUser& u)
{
    fillPlayerItem(item, u);
    placePlayerRow(item, u);
}

// What a player's row shows (PlayersItemDelegate), here and on the
// Spectators tab's list of who's watching.
void RollbackLobbyDialog::fillPlayerItem(QTreeWidgetItem* item, const LobbyClient::LobbyUser& u)
{
    const bool isSelf = (u.id == m_client->selfUserId());
    item->setText(0, u.username);
    item->setData(0, Qt::UserRole, QVariant::fromValue(u.id));
    item->setData(0, kSelfRole, isSelf);
    item->setData(0, kStateRole, u.state);

    // The server geolocates the ISO country code; the delegate paints the
    // bundled flag. No flag for anonymous users — and deliberately no
    // region-badge fallback for them either, that's the coarse location leak
    // the option exists to prevent. Old servers that send no country just show
    // no flag.
    const QString flagResource = QString(":/flags/%1.svg").arg(u.country.toLower());
    QString countryName;
    if (!u.anonymous && !u.country.isEmpty() && QFile::exists(flagResource))
    {
        item->setData(0, kCountryRole, u.country);
        const QLocale::Territory territory = QLocale::codeToTerritory(u.country);
        countryName = (territory != QLocale::AnyTerritory)
            ? QLocale::territoryToString(territory)
            : u.country;
    }
    else
    {
        item->setData(0, kCountryRole, QString());
    }

    // Signal bars: a real measurement wins; the predicted ping stands in
    // translucently until one lands; -1 draws the empty skeleton. Self shows no
    // bars. Anonymity does not hide this match-quality signal.
    const int measured = isSelf ? -1 : m_client->measuredPingMs(u.id);
    const int estimate = m_client->predictedPingMs(u.id);
    const int effective = isSelf ? -1
        : measured >= 0 ? measured
        : estimate > 0  ? estimate
                        : -1;
    item->setData(0, kPingMsRole, effective);
    item->setData(0, kPingEstimateRole, measured < 0);
    item->setData(0, kConnectionTypeRole, u.connection);
    item->setData(0, kRegionRole, u.region);
    item->setData(0, kSocialRole, !isSelf && u.social && m_client->socialSupported());
    item->setData(0, kNoChallengesRole, u.noChallenges);
    item->setData(0, kNoMessagesRole, !isSelf && !canMessage(u));

    // Built as lines so an absent field just doesn't contribute, rather than
    // leaving a stray separator. The region is deliberately not among them: it's
    // a coarse server-side bucket that can disagree with the geolocated country,
    // so the country is the only location we state.
    QStringList tipLines;
    // While searching, the tip shows which ROM they're queued for.
    if (u.state == "searching" && !u.searchingRom.isEmpty())
        tipLines << QString(tr("Searching for: %1")).arg(u.searchingRom);
    else
        tipLines << stateGlyph(u.state);
    if (!countryName.isEmpty())
        tipLines << QString(tr("Country: %1")).arg(countryName);
    // Self-reported transport medium ("wifi"/"lan"/...) and build, when the
    // peer's client and the server are new enough to relay them.
    const QString connLabel = ConnectionGlyph::displayName(u.connection);
    if (!connLabel.isEmpty())
        tipLines << QString(tr("Connection: %1")).arg(connLabel);
    if (!u.clientVersion.isEmpty())
        tipLines << QString(tr("Build: %1")).arg(u.clientVersion);
    if (!isSelf && u.noChallenges)
        tipLines << tr("Not taking challenges");
    if (!isSelf && u.noPrivateMessages)
        tipLines << tr("Not taking private messages");
    if (!isSelf)
    {
        // The bars give the tier; the tooltip gives the number. An estimate is
        // hedged, and with neither a measurement nor an estimate there is
        // nothing to state.
        if (measured >= 0)
            tipLines << QString(tr("Ping: %1 ms")).arg(measured);
        else if (estimate > 0)
            tipLines << QString(tr("Ping: ~%1 ms (estimate)")).arg(estimate);
    }
    item->setToolTip(0, tipLines.join(QChar('\n')));
}

// Who's watching the stream the Spectators tab shows: you first, then by
// name. Anyone the lobby doesn't list (yet) is counted under them.
void RollbackLobbyDialog::refreshSpectatorList(const QList<quint64>& viewerIds, int viewerCount)
{
    const auto& users = m_client->users();
    QList<const LobbyClient::LobbyUser*> viewers;
    for (const quint64 id : viewerIds)
    {
        const auto found = users.constFind(id);
        if (found != users.constEnd())
            viewers.append(&found.value());
    }
    const quint64 self = m_client->selfUserId();
    std::sort(viewers.begin(), viewers.end(), [self](const LobbyClient::LobbyUser* a, const LobbyClient::LobbyUser* b) {
        if ((a->id == self) != (b->id == self))
            return a->id == self;
        return a->username.compare(b->username, Qt::CaseInsensitive) < 0;
    });
    // Rows are reused: a change keeps the list where it's scrolled.
    while (m_spectatorList->topLevelItemCount() > viewers.size())
        delete m_spectatorList->takeTopLevelItem(m_spectatorList->topLevelItemCount() - 1);
    while (m_spectatorList->topLevelItemCount() < viewers.size())
        new QTreeWidgetItem(m_spectatorList);
    for (int i = 0; i < viewers.size(); ++i)
        fillPlayerItem(m_spectatorList->topLevelItem(i), *viewers.at(i));
    const int others = std::max(0, viewerCount - int(viewers.size()));
    m_spectatorListMore->setText(tr("+%1 more").arg(others));
    m_spectatorListMore->setVisible(others > 0);
}

QString RollbackLobbyDialog::stateGlyph(const QString& state) const
{
    if (state == "idle")       return tr("Online");
    if (state == "browsing")   return tr("Browsing");
    if (state == "hosting")    return tr("Hosting");
    if (state == "in_room")    return tr("In Room");
    if (state == "searching")  return tr("Searching");
    if (state == "playing")    return tr("In Game");
    if (state == "spectating") return tr("Watching");
    if (state == "away")       return tr("Away");
    return state;
}

// ──────────────────────────────────────────────────────────────────────
//  Rooms list
// ──────────────────────────────────────────────────────────────────────

void RollbackLobbyDialog::onRoomListChanged()
{
    refreshContentRequest();
    refreshRoomWatchButton();
    refreshPlayerSpectatorChat();
    const bool connected = m_client->state() == LobbyClient::ConnectionState::Connected;
    const QVariantMap selectedRom = selectedBrowseRom();
    const QString selectedMd5 = selectedRom.value("md5").toString().trimmed();
    const QString selectedName = selectedRom.value("name").toString().trimmed();

    // Rows are matched to players by name, the only key playerNames offers.
    QHash<QString, QString> countries;
    QHash<QString, QString> connections;
    QSet<quint64> wirelessPresenceRooms;
    if (connected)
    {
        for (const auto& user : m_client->users())
        {
            if (!user.anonymous && !user.country.isEmpty())
                countries.insert(user.username, user.country);
            if (!user.connection.isEmpty())
                connections.insert(user.username, user.connection);
            if (user.currentRoomId != 0 && isWireless(user.connection))
                wirelessPresenceRooms.insert(user.currentRoomId);
        }
    }
    // Everyone on this PC shares its connection.
    const bool selfWireless = connected && isWireless(m_client->selfConnection());

    QList<LiveMatchView> matches;
    QList<RoomRowView> rooms;
    QHash<QString, GameSettingsCatalog> catalogs;
    for (auto it = m_client->rooms().constBegin(); connected && it != m_client->rooms().constEnd(); ++it)
    {
        const LobbyClient::LobbyRoomSummary& r = it.value();

        BrowseGameSettings settings;
        if (!r.gameOptions.isEmpty())
        {
            if (!catalogs.contains(r.romMd5))
                catalogs.insert(r.romMd5, GameSettingsCatalog::forRom(r.romMd5));
            settings = browseGameSettings(r, *catalogs.constFind(r.romMd5));
        }
        markModded(r, settings);

        const bool sameMd5 =
            !selectedMd5.isEmpty() && !r.romMd5.isEmpty() &&
            selectedMd5.compare(r.romMd5, Qt::CaseInsensitive) == 0;
        const bool sameName =
            (selectedMd5.isEmpty() || r.romMd5.isEmpty()) &&
            !selectedName.isEmpty() &&
            selectedName.compare(r.romName, Qt::CaseInsensitive) == 0;
        const bool sameGame = sameMd5 || sameName;
        const bool hasRom = r.romMd5.isEmpty() || !localRomPathForMd5(r.romMd5).isEmpty();
        // The lobby only adds a PC on the host's exact build to a running
        // match, so on another build there's no seat in it for this one.
        const QString hostBuild = lobbyClientVersion(r.hostId);
        const QString selfBuild = lobbyClientVersion(m_client->selfUserId());
        const bool otherBuild = r.state == "in_game" && r.id != m_currentRoomId &&
            !hostBuild.isEmpty() && !selfBuild.isEmpty() && hostBuild != selfBuild;

        // A room that's playing is a live match — show it in the gallery. It
        // stays in the joinable list only while a late joiner can take a seat.
        if (r.state == "in_game")
        {
            LiveMatchView match;
            match.roomId = r.id;
            match.matchId = r.broadcasting ? r.matchId : 0;
            match.game = r.romName;
            match.roomName = r.name;
            match.host = r.hostName;
            match.coverPath = coverPathForMd5(r.romMd5);
            match.startedAtMs = r.startedAtMs;
            match.viewers = r.viewerCount;
            match.openSeats = r.lateJoin && !otherBuild ? std::max(0, r.maxPlayers - r.players) : 0;
            match.seatsNeeded = m_client->seatsOnThisPc();
            match.hasRom = hasRom;
            match.sameGame = sameGame;
            match.watchingInWindow = r.matchId != 0 && m_viewerHost->has(r.matchId);
            match.watching = (m_spectatingMatchId != 0 && m_spectatingMatchId == r.matchId) || match.watchingInWindow;
            match.watchingOther = m_spectatingMatchId != 0 && m_spectatingMatchId != r.matchId;
            match.inRoom = m_currentRoomId != 0;
            match.canSwitchRooms = r.id != m_currentRoomId && aloneInRoom();
            match.mine = isOwnMatch(r);
            for (const QString& name : r.playerNames)
                match.players.append({ name, countries.value(name), connections.value(name) });
            match.settings = settings;
            matches.append(match);
            if (!r.lateJoin)
                continue;
        }
        // Made for a challenge, so there's nothing here for anyone else to join.
        if (r.privateRoom)
            continue;

        RoomRowView room;
        room.roomId = r.id;
        room.hostId = r.hostId;
        room.name = r.name;
        room.host = r.hostName;
        room.game = r.romName;
        room.players = r.players;
        room.maxPlayers = r.maxPlayers;
        room.hasPassword = r.hasPassword;
        room.inGame = r.state == "in_game";
        room.otherBuild = otherBuild;
        room.mine = r.id == m_currentRoomId;
        room.seatsNeeded = m_client->seatsOnThisPc();
        room.hasRom = hasRom;
        room.sameGame = sameGame;
        room.hostCountry = countries.value(r.hostName);
        // ROOM_LIST can arrive before presence reflects a join or leave.
        // Use its seated roster for membership whenever the server supplies it.
        if (r.playerNames.isEmpty())
            room.anyWifi = isWireless(connections.value(r.hostName)) || wirelessPresenceRooms.contains(r.id);
        else
            room.anyWifi = std::any_of(r.playerNames.cbegin(), r.playerNames.cend(),
                [&connections](const QString& name) { return isWireless(connections.value(name)); });
        room.maxPing = r.maxPing;
        room.wiredOnly = r.wiredOnly;
        room.settings = settings;

        // Your ping to the host — the real measurement once one exists, the
        // predicted ping until then — so a room can be judged before joining.
        // Nothing is probed in the background; joining a room with a ping
        // limit measures it first.
        if (r.hostId != 0 && r.hostId != m_client->selfUserId())
        {
            room.pingMs = m_client->measuredPingMs(r.hostId);
            room.pingMeasured = room.pingMs >= 0;
            if (!room.pingMeasured)
            {
                room.pingMs = m_client->predictedPingMs(r.hostId);
                if (room.pingMs == 0)
                    room.pingMs = -1;
            }
        }
        if (!room.mine && room.wiredOnly && selfWireless)
            room.refusal = RoomRowView::Refusal::WiredOnly;
        // Only a measurement turns a room away; an estimate can be far off.
        else if (!room.mine && room.maxPing > 0 && room.pingMeasured && room.pingMs > room.maxPing)
            room.refusal = RoomRowView::Refusal::PingTooHigh;
        room.measuring = m_pingCheck.roomId == r.id;
        rooms.append(room);
    }

    m_liveGallery->setMatches(matches);
    m_roomsColumn->setRooms(rooms);
    updateServerMeta();
    refreshPlayBar();   // seat counts may have changed in our own room
}

void RollbackLobbyDialog::updateMatchDurations()
{
    if (m_liveGallery)
        m_liveGallery->updateDurations();
    refreshMatchBanner();
}

void RollbackLobbyDialog::switchToRoomsView()
{
    m_roomPageRequested = false;
    layoutStage();
}

void RollbackLobbyDialog::switchToInRoomView()
{
    m_roomPageRequested = true;
    layoutStage();
    // Popped out, the room's window comes to the front.
    if (m_roomPopout && m_roomWindow->isPoppedOut() && m_roomPopout->isVisible())
    {
        if (m_roomPopout->isMinimized())
            m_roomPopout->showNormal();
        m_roomPopout->raise();
        m_roomPopout->activateWindow();
    }
    // In a panel of its own it's up already: it shows where.
    else if (m_roomApart && m_currentRoomId != 0)
        m_panelLayout->flashRoom();
}

// Whether the room is the current page in the main lobby.
bool RollbackLobbyDialog::roomWindowOpen() const
{
    return m_roomWindow && !m_roomWindow->isHidden() && !m_roomWindow->isPoppedOut();
}

QWidget* RollbackLobbyDialog::roomDialogParent()
{
    if (m_roomPopout && m_roomWindow->isPoppedOut() && m_roomPopout->isVisible())
        return m_roomPopout;
    return this;
}

void RollbackLobbyDialog::setRoomPoppedOut(bool out)
{
    if (!m_roomWindow || out == m_roomWindow->isPoppedOut())
        return;
    QSettings settings("RMG-K", "n02");
    settings.setValue("RollbackLobby/RoomPoppedOut", out);
    endSeatDrag(QPoint(), false);
    if (m_roomSettingsPanel)
        m_roomSettingsPanel->hide();
    if (out)
    {
        if (!m_roomPopout)
        {
            // A window of its own, not the lobby's child: it has its own
            // taskbar entry and can go behind the lobby. It takes the lobby's
            // look (applyStylesheet keeps it in step).
            m_roomPopout = new RoomPopout(nullptr);
            m_roomPopout->setStyleSheet(styleSheet());
            connect(m_roomPopout, &RoomPopout::dockRequested, this, [this]() { setRoomPoppedOut(false); });
            if (!m_roomPopout->restoreGeometry(settings.value("RollbackLobby/RoomPopoutGeometry").toByteArray()))
                m_roomPopout->resize(980, 700);
        }
        m_roomWindow->setPoppedOut(true);
        m_roomPopout->setRoom(m_roomWindow);
    }
    else
    {
        if (m_roomPopout)
        {
            settings.setValue("RollbackLobby/RoomPopoutGeometry", m_roomPopout->saveGeometry());
            m_roomPopout->hide();
        }
        // Back where it was: its own panel, or over the lists.
        (m_roomApart ? m_roomPanelHost : m_stage)->layout()->addWidget(m_roomWindow);
        m_roomWindow->setPoppedOut(false);
        // Back in the lobby, open.
        m_roomPageRequested = true;
    }
    layoutStage();
    if (out)
        switchToInRoomView();
    else if (m_currentRoomId != 0)
    {
        if (isMinimized())
            setWindowState(windowState() & ~Qt::WindowMinimized);
        raise();
        activateWindow();
    }
}

// The browser's card, with nothing along its foot (the launcher is in the app
// header): Live and Open rooms down to its border. And the room's action bar's
// frame, for Cards or Docked.
void RollbackLobbyDialog::applyRoomPanelStyle()
{
    m_browsePage->setDocked(m_docked);
    const int border = m_docked ? 0 : 1;
    m_browsePage->layout()->setContentsMargins(border, 0, border, border);
    // Keep scrolling highlights clear of exposed card corners without moving the splitter.
    const int inset = m_docked ? 0 : 4;
    m_liveGallery->layout()->setContentsMargins(0, 0, 0, inset);
    m_roomsColumn->layout()->setContentsMargins(0, 0, 0, inset);
    m_roomActions->setDocked(m_docked);
    fitBrowseActions();
}

void RollbackLobbyDialog::setDockedLayout(bool docked)
{
    if (docked == m_docked)
        return;
    m_docked = docked;
    // Either way it's written down: no setting means Docked now.
    QSettings("RMG-K", "n02").setValue(kPanelStyleSetting, docked ? QStringLiteral("docked") : QStringLiteral("cards"));
    applyDockedLayout();
}

// Docked panels meet at a 2 px divider beside the stage and 1 px elsewhere.
void RollbackLobbyDialog::applyDockedLayout()
{
    const bool docked = m_docked;

    for (LobbyCard* card : { static_cast<LobbyCard*>(m_liveGallery), static_cast<LobbyCard*>(m_roomsColumn), m_playersCard,
                             qobject_cast<LobbyCard*>(m_chatCard) })
    {
        if (card)
            card->setDocked(docked);
    }

    m_roomWindow->setDocked(docked);
    applyRoomPanelStyle();
    for (const auto& chat : std::as_const(m_chatPanels))
        chat.card->setDocked(docked);

    // Rebuild the splitters while preserving the current page.
    m_panelLayout->setDocked(docked);
    layoutStage();
}

void RollbackLobbyDialog::layoutStage()
{
    if (!m_stage || !m_roomWindow || !m_roomPanelHost)
        return;
    const bool popped = m_roomWindow->isPoppedOut();
    const bool inRoom = m_currentRoomId != 0;
    // In a panel of its own, the room is up beside the lists while there's one.
    const bool showRoom = inRoom && (popped || m_roomApart || m_roomPageRequested);
    if (!showRoom)
    {
        if (m_roomSettingsPanel)
            m_roomSettingsPanel->hide();
        endSeatDrag(QPoint(), false);
    }
    m_browsePage->setVisible(!showRoom || popped || m_roomApart);
    m_roomWindow->setVisible(showRoom);
    // Out of a room, its panel takes no space.
    m_roomPanelHost->setVisible(m_roomApart && inRoom && !popped);
    // Popped out, or in a panel of its own, the room leaves the lists in sight.
    m_browseRoomsBtn->setVisible(!popped && !m_roomApart);
    // The room's chat in it is read again with the room.
    if (showRoom && chatTabShown(kChatTabRoom))
    {
        setChatUnread(kChatTabRoom, 0);
        refreshMentionJump();
    }
    if (popped)
    {
        m_roomPopout->setWindowTitle(m_roomTitle && !m_roomTitle->text().isEmpty() ? m_roomTitle->text() : tr("Room"));
        m_roomPopout->setVisible(inRoom);
    }
    m_toast->raise();
    positionStageOverlays();
    // Switch between the browser's ticket and in-room navigation.
    refreshMatchBanner();
}

int RollbackLobbyDialog::roomFitHeight()
{
    if (!m_roomWindow || m_roomWindow->isPoppedOut())
        return 0;
    // In its own panel, that panel's height; over the lists, the stage's
    // (gutters and all). A panel not laid out yet goes by the lists' width.
    const bool apart = m_roomApart && m_roomPanelHost->isVisible() && m_roomPanelHost->width() > 0;
    const QMargins margins = m_roomApart ? QMargins() : m_stage->layout()->contentsMargins();
    const QMargins stageMargins = m_stage->layout()->contentsMargins();
    const int width = apart ? m_roomPanelHost->width() : m_stage->width() - stageMargins.left() - stageMargins.right();
    const int outside = margins.top() + margins.bottom();
    if (m_currentRoomId != 0)
    {
        const int height = m_roomWindow->fitHeight(width);
        return height > 0 ? outside + height : 0;
    }

    // No room yet: the page, as it would be for a room with every seat taken,
    // your delay on yours.
    const std::pair<QWidget*, bool> rows[] = {
        { m_seats[0].row, true }, { m_seats[1].row, true }, { m_seats[2].row, true }, { m_seats[3].row, true },
        { m_saveDataRow, false },
    };
    QList<bool> wereShown;
    for (const auto& [row, shown] : rows)
    {
        wereShown << !row->isHidden();
        row->setVisible(shown);
    }
    const LobbyClient::LobbyUser self = m_client->users().value(m_client->selfUserId());
    for (SeatRow& seat : m_seats)
        seat.row->setDelayControl(nullptr);
    for (int i = 0; i < 4; ++i)
    {
        PortCard* seat = m_seats[i].row;
        seat->showPlayer(i == 0 ? m_username : QStringLiteral("Player"), i == 0, i == 0, QString());
        seat->setCountry(self.country, QString());
        seat->setConnection(self.connection);
        if (i == 0)
        {
            seat->setDelayControl(m_delayControl);
            seat->setLinkLocal();
        }
        else
            seat->setLinkPing(50);
    }
    const int height = m_roomWindow->fitHeight(width);
    for (SeatRow& seat : m_seats)
    {
        seat.row->setCountry(QString(), QString());
        seat.row->setConnection(QString());
        seat.row->setDelayControl(nullptr);
        seat.row->showOpen(QString());
    }
    for (qsizetype i = 0; i < wereShown.size(); ++i)
        rows[i].first->setVisible(wereShown[i]);
    return height > 0 ? outside + height : 0;
}

// The room's subtitle went: its region, whether it's private and how many are
// watching are in the title's tooltip.
void RollbackLobbyDialog::refreshRoomTitleTip()
{
    if (!m_roomTitle)
        return;
    QStringList tip = m_roomSubText;
    if (m_client)
    {
        const auto room = m_client->rooms().constFind(m_currentRoomId);
        if (room != m_client->rooms().constEnd() && room->state == QLatin1String("in_game") && room->viewerCount > 0)
            tip << tr("%1 watching").arg(room->viewerCount);
    }
    // With no details, the title alone shows only while it's cut off (ElidedLabel).
    m_roomTitle->setToolTip(tip.join(QStringLiteral(" · ")));
    if (m_roomBadge)
        m_roomBadge->setToolTip(m_currentRoomGame);
}

void RollbackLobbyDialog::keyPressEvent(QKeyEvent* event)
{
    if (event->key() == Qt::Key_Escape && m_challengeTray && m_challengeTray->isLogOpen())
    {
        closeChallengeLog();
        return;
    }
    if (event->key() == Qt::Key_Escape && roomWindowOpen())
    {
        switchToRoomsView();
        return;
    }
    QDialog::keyPressEvent(event);
}

void RollbackLobbyDialog::resizeEvent(QResizeEvent* event)
{
    QDialog::resizeEvent(event);
    positionChallengeTray();
    placeRosterPopover();
}

// Under the header and its port stripe, its right edge in line with the account chip's.
QPoint RollbackLobbyDialog::headerDropCorner() const
{
    return QPoint(width() - MARGIN_STAGE, m_marquee->mapTo(this, QPoint(0, m_marquee->height())).y() + 10);
}

void RollbackLobbyDialog::positionChallengeTray()
{
    if (!m_challengeTray || !m_marquee)
        return;
    const QPoint corner = headerDropCorner();
    m_challengeTray->place(corner, width() - 2 * MARGIN_STAGE, height() - corner.y() - MARGIN_STAGE);
}

void RollbackLobbyDialog::clearServerRoomSnapshot()
{
    // None of this state owns gameplay transport. Once the lobby connection is
    // gone, retaining it can only display a room/roster that may no longer exist
    // (the server keeps rooms in memory and loses them across a restart).
    // A dropped connection skips onRoomLeft, so release the per-room .rmgr choice here,
    // except from a match that is running or about to: it goes on without the lobby.
    if (!matchTransportInProgress())
        CoreSetReplayRecordingForSession(true);
    if (m_rmgrRecordCheck)
    {
        const QSignalBlocker rmgrBlocker(m_rmgrRecordCheck);
        m_rmgrRecordCheck->setChecked(true);
        m_rmgrRecordCheck->setVisible(CoreSettingsGetBoolValue(SettingsID::Replay_MatchRecordingEnabled));
    }
    m_canReorderSeats = false;
    m_matchPorts = 0;
    // The answer to a pending swap or add went with the connection.
    m_reseatRequested = false;
    m_admitRequestedUserId = 0;
    // Read again for the next room, which can be on a server that takes them.
    m_roomCustomCodes.clear();
    m_hostCodes.clear();
    m_hostCodesMd5.clear();
    m_sentCustomCodes.clear();
    endSeatDrag(QPoint(), false);
    if (m_gameSettingsDialog)
        m_gameSettingsDialog->reject();

    m_currentRoomId = 0;
    m_currentRoomGame.clear();
    m_currentRoomName.clear();
    m_currentRoomMd5.clear();
    m_currentRoomRegion.clear();
    m_currentRoomState.clear();
    m_currentRoomDelay = 2;
    m_currentRoomPrediction = kDefaultPredictionWindow;
    m_currentRoomPacing = 0;
    m_currentRoomHostId = 0;
    m_currentRoomHostName.clear();
    m_iceWaitingMatchId = 0;
    m_iceMatchDeadlineMs = 0;
    m_gameClosingMatchId = 0;
    m_gameClosingDeadlineMs = 0;
    m_knownSeatedUsers.clear();
    m_roomSeatsSeen = false;
    m_localDelayPublished = false;
    m_probeFailureAnnounced.clear();
    updateRollbackSettingControls();

    for (auto& seat : m_seats)
    {
        renderSeatEmpty(seat);
        if (seat.row)
            seat.row->setVisible(true);
    }

    if (m_roomTitle) m_roomTitle->setText(QStringLiteral("—"));
    m_roomSubText.clear();
    m_roomHasJoinLimits = false;
    m_roomMaxPing = 0;
    m_roomWiredOnly = false;
    m_roomResizable = false;
    m_roomMaxPlayers = 0;
    m_roomSeatedCount = 0;
    m_roomRenamable = false;
    if (m_roomNameResync) m_roomNameResync->stop();
    m_sentRoomName.clear();
    if (m_chatViewRoom) m_chatViewRoom->clear();
    setRoomChatVisible(false);
    if (m_startBtn) m_startBtn->setEnabled(false);
    refreshMatchBanner();

    switchToRoomsView();
    refreshPlayBar();
}

void RollbackLobbyDialog::showAdminRoomMenu(quint64 roomId, const QPoint& globalPos)
{
    // A live match can be watched from its menu, here or in a window of its
    // own. Closing a room is a moderator tool.
    if (!m_client || roomId == 0)
        return;
    const auto room = m_client->rooms().constFind(roomId);
    if (room == m_client->rooms().constEnd())
        return;
    const bool moderator = m_client->isModerator();
    const bool live = room->state == QLatin1String("in_game") && room->broadcasting && room->matchId != 0;
    if (!moderator && !live)
        return;
    // Copies: the menu runs an event loop, and a room list arriving under it
    // replaces the client's rooms.
    const QString roomName = room->name;
    const bool inGame = room->state == QLatin1String("in_game");
    const bool hasRom = !romPathForMatch(room.value()).isEmpty();
    const bool watched = live && watchingStream(room->matchId);
    const bool own = isOwnMatch(room.value());

    LobbyMenu menu(this);
    QAction* watchAction = nullptr;
    QAction* windowAction = nullptr; // the way Watch doesn't go (kWatchOpensViewerWindow)
    if (live && own)
    {
        menu.addDisabledItem(QStringLiteral("eye-line"), tr("Watch"), tr("You're in this match"));
    }
    else if (live && hasRom)
    {
        watchAction = menu.addItem(QStringLiteral("eye-line"), watched ? tr("Bring to Front") : tr("Watch"));
        if (!kWatchOpensViewerWindow)
            windowAction = menu.addItem(QStringLiteral("external-link-line"), tr("Watch in New Window"));
        else if (!watched) // a watched match is on screen already, wherever it is
        {
            // The main window keeps its rules (requestWatch).
            if (m_currentRoomId != 0)
                menu.addDisabledItem(QStringLiteral("home-4-line"), tr("Watch in Main Window"), tr("You're in a room"));
            else
                windowAction = menu.addItem(QStringLiteral("home-4-line"), tr("Watch in Main Window"));
        }
    }
    else if (live)
    {
        menu.addDisabledItem(QStringLiteral("eye-line"), tr("Watch"), tr("Missing ROM"));
    }
    QAction* closeAction = nullptr;
    if (moderator)
    {
        if (live)
            menu.addSeparator();
        closeAction = menu.addDangerItem(QStringLiteral("close-circle-line"), inGame
            ? tr("End match && close room  (moderator)")
            : tr("Close room  (moderator)"));
    }
    QAction* chosen = menu.exec(globalPos);
    if (chosen == nullptr)
        return;
    if (chosen == watchAction || chosen == windowAction)
    {
        requestWatch(roomId, (chosen == watchAction) == kWatchOpensViewerWindow);
        return;
    }
    if (chosen != closeAction)
        return;

    if (QMessageBox::question(this, tr("Close room"),
            tr("Close \"%1\" for everyone?").arg(roomName)) != QMessageBox::Yes)
        return;

    m_client->sendModAction(QStringLiteral("closeroom"),
                            QString::number(roomId), QString(), QString());
}

void RollbackLobbyDialog::onCreateRoomClicked()
{
    if (m_client->state() != LobbyClient::ConnectionState::Connected)
        return;
    if (m_currentRoomId != 0)
    {
        QMessageBox::information(this, tr("Already in a room"),
            tr("Leave your current room before creating a new one."));
        return;
    }
    if (m_createRoomDialog)
    {
        m_createRoomDialog->raise();
        m_createRoomDialog->activateWindow();
        return;
    }
    cancelPendingPingCheck();
    // The room's game is whatever is selected in the lobby's shared picker — the
    // same source Quick Match uses. Require a real pick before opening the form.
    const QVariantMap romData = selectedBrowseRom();
    const QString romName = romData.value("name").toString();
    const QString romMd5  = romData.value("md5").toString();
    if (romMd5.isEmpty())
    {
        QMessageBox::information(this, tr("Select a game"),
            tr("Pick a game from the dropdown before creating a room."));
        return;
    }

    m_createRoomDialog = new CreateRoomDialog(
        m_username, m_lastRoomName, romName, romMd5, this);
    m_createRoomDialog->setCoverPath(coverPathForMd5(romMd5));
    m_createRoomDialog->setMinimumPlayers(m_client->seatsOnThisPc());
    m_createRoomDialog->setJoinLimitsAllowed(m_client->wiredOnlyLimitAllowed(), m_client->maxPingLimitAllowed());
    m_createRoomDialog->setGameOptionsCheck(
        [this, romMd5](const QStringList& ids, const QMap<QString, QString>& lists, QString& error) {
            return checkGameOptionsOnRom(romMd5, ids, lists, &error);
        });
    m_createRoomDialog->setRomPath(localRomPathForMd5(romMd5));
    connect(m_createRoomDialog, &CreateRoomDialog::createRequested,
            this, &RollbackLobbyDialog::onRoomCreateRequested);
    connect(m_createRoomDialog, &QDialog::finished, this, [this](int) {
        m_createRoomDialog->deleteLater();
        m_createRoomDialog = nullptr;
    });
    m_createRoomDialog->show();
}

void RollbackLobbyDialog::onRoomCreateRequested()
{
    if (!m_createRoomDialog) return;
    // Pacing is fixed to Smooth (the engine hardwires it); the room field only
    // survives for protocol compatibility.
    const int pacing = 1;
    m_client->createRoom(
        m_createRoomDialog->name(),
        m_createRoomDialog->romName(),
        m_createRoomDialog->romMd5(),
        m_createRoomDialog->romRegion(),
        m_createRoomDialog->maxPlayers(),
        m_createRoomDialog->delay(),
        m_createRoomDialog->prediction(),
        pacing,
        m_createRoomDialog->password(),
        m_createRoomDialog->maxPing(),
        m_createRoomDialog->wiredOnly());
}

void RollbackLobbyDialog::onRoomCreated(quint64 roomId)
{
    m_createdRoomMd5.clear();
    m_createdRoomRestored = false;
    m_createdRoomOptions.clear();
    m_createdRoomLists.clear();
    if (m_createRoomDialog)
    {
        const GameSettingsChoice choice = m_createRoomDialog->gameSettingsChoice();
        if (choice.Type == GameSettingsChoice::Kind::Custom)
        {
            m_createdRoomOptions = choice.Options;
            m_createdRoomLists = choice.Lists;
        }
        m_lastRoomName = m_createRoomDialog->name();
        m_createdRoomMd5 = m_createRoomDialog->romMd5();
        m_createRoomDialog->accept();
    }
    enterRoom(roomId,
        QString("<i>%1</i>").arg(tr("Room created — waiting for players")));
}

void RollbackLobbyDialog::onRoomJoinOk(quint64 roomId)
{
    m_joinSentRoomId = 0;
    m_createdRoomMd5.clear();
    QString roomName;
    auto it = m_client->rooms().constFind(roomId);
    if (it != m_client->rooms().constEnd())
        roomName = it.value().name;
    enterRoom(roomId,
        roomName.isEmpty()
            ? tr("<i>You joined the room</i>")
            : QString(tr("<i>You joined &quot;%1&quot;</i>")).arg(roomName.toHtmlEscaped()));
}

void RollbackLobbyDialog::onRoomJoinFailed(const QString& reason)
{
    m_joinSentRoomId = 0;
    QString human = reason;
    if (reason == "wrong_password")    human = tr("Wrong password.");
    else if (reason == "full")         human = tr("Room is full.");
    else if (reason == "already_started") human = tr("That game has already started.");
    else if (reason == "already_in_room") human = tr("You're already in a room.");
    else if (reason == "room_not_found")  human = tr("That room no longer exists.");
    else if (reason == "kicked_from_room") human =
        tr("You were removed from this room and cannot rejoin.");
    else if (reason == "kicked_recently") human =
        tr("You were recently removed from this room. Try again in a moment.");
    else if (reason == "not_enough_seats") human =
        tr("That room doesn't have a free seat for everyone on this PC.");
    else if (reason == "private_room") human =
        tr("That room is private.");
    else if (reason == "wired_only") human =
        tr("That room is wired only, and you're on Wi-Fi.");
    else if (reason == "ping_too_high") human =
        tr("Your ping to that room's host is higher than the room allows.");
    else if (reason == "needs_update") human =
        tr("That room needs a newer version of RMG-K.");
    else if (reason == "peer_needs_update") human =
        tr("Someone in that room is on an older RMG-K that can't play with several players on one PC. "
           "Remove the other players on this PC to join.");
    QMessageBox::warning(this, tr("Couldn't join room"), human);
}

void RollbackLobbyDialog::enterRoom(quint64 roomId, const QString& greetingChatLine)
{
    // In a room, by whatever way: a join still measuring the ping is moot.
    cancelPendingPingCheck();
    m_currentRoomId = roomId;
    m_roomSwitch = {};
    m_liveReplayPreferencePublished = false;
    // Word that the last room was closed for sitting idle is old news in a new one.
    m_idleClosed = IdleClosed::None;
    clearIdleWarning();

    // The dialog survives reconnects and room changes. Recheck storage and
    // reset the recording choice on entry, then preserve it for this room.
    CoreRefreshKailleraRecordingStorageStatus();
    const bool recordingDefault = CoreGetKailleraEffectiveRecordingDefault();
    n02_kaillera_recording_enabled = recordingDefault;
    m_roomHasLateJoinOption = false;
    m_roomLateJoinEnabled = false;
    if (m_recordCheck)
        m_recordCheck->setChecked(recordingDefault);
    // Every room starts with .rmgr recording on, and the box follows the
    // current setting.
    if (m_rmgrRecordCheck)
    {
        const QSignalBlocker rmgrBlocker(m_rmgrRecordCheck);
        m_rmgrRecordCheck->setChecked(true);
        m_rmgrRecordCheck->setVisible(CoreSettingsGetBoolValue(SettingsID::Replay_MatchRecordingEnabled));
    }
    CoreSetReplayRecordingForSession(true);

    // Being in a room is mutually exclusive with searching. A successful Quick
    // Match drops us straight into an auto-created room without the server ever
    // sending QUICK_MATCH_STATUS{searching:false}, so clear the toggle state
    // here. Otherwise m_quickMatchActive stays true through the game and onClick
    // sends quickMatchCancel() (a no-op once we're out of the queue) instead of
    // quickMatchJoin() — leaving the button unable to start a new search.
    m_quickMatchActive = false;

    // Restore only our selected mode/value, never an Auto calculation or a
    // remote player's delay. With remembering disabled, each room uses Auto.
    int preferredDelay = -1;
    if (CoreSettingsGetBoolValue(SettingsID::Rollback_RememberInputDelay))
    {
        QSettings settings("RMG-K", "n02");
        bool valid = false;
        const int savedDelay = settings.value("RollbackLobby/LastInputDelay", -1).toInt(&valid);
        if (valid && savedDelay >= 0 && savedDelay <= 9)
            preferredDelay = savedDelay;
    }
    m_delayAuto = preferredDelay == -1;
    m_predictionAuto = true;
    m_localDelayPublished = false;
    m_currentRoomDelay = m_delayAuto ? autoFrameDelayForPing(-1) : preferredDelay;
    m_currentRoomPrediction = kDefaultPredictionWindow;
    if (m_delayStepper && m_predictionStepper)
    {
        m_delayStepper->setAutomatic(m_delayAuto);
        const QSignalBlocker blocker(m_delayAutoCheck);
        m_delayAutoCheck->setChecked(m_delayAuto);
        setRoomDelayValue(m_currentRoomDelay);
        m_predictionStepper->setAutomatic(true);
        m_predictionStepper->setValue(kDefaultPredictionWindow);
    }

    // Fresh room — don't chime for the seats already present in the first
    // ROOM_STATE; only for players who join after we've settled in.
    m_knownSeatedUsers.clear();
    m_roomSeatsSeen = false;

    // Fresh room, fresh chat — never carry the previous room's messages in.
    if (m_chatViewRoom) m_chatViewRoom->clear();
    setRoomChatVisible(true);
    m_roomHasJoinLimits = false;
    m_roomMaxPing = 0;
    m_roomWiredOnly = false;
    updateJoinLimitControls();
    m_roomResizable = false;
    updateRoomSizeControls();
    m_roomRenamable = false;
    if (m_roomNameResync) m_roomNameResync->stop();
    m_sentRoomName.clear();
    updateRoomNameControls();
    switchToInRoomView();

    if (m_createRoomBtn) m_createRoomBtn->setEnabled(false);
    if (m_quickMatchBtn) m_quickMatchBtn->setEnabled(false);

    refreshPlayBar();
    onRoomListChanged();

    if (!greetingChatLine.isEmpty())
        appendChatLine(CHANNEL_ROOM, greetingChatLine);

    refreshLocalRoster();

    // Backstop in case ROOM_STATE seats arrive in a shape that didn't trigger a
    // per-peer probe — kick one sweep shortly after entry so every client starts
    // filling the room-wide ping matrix promptly. Harmless in an empty room:
    // onPingProbeTick skips self / unseated slots.
    QTimer::singleShot(600, this, &RollbackLobbyDialog::onPingProbeTick);
}

bool RollbackLobbyDialog::aloneInRoom() const
{
    return m_currentRoomId != 0 && m_roomSeatsSeen && m_currentRoomHostId == m_client->selfUserId() &&
        std::none_of(std::begin(m_seats), std::end(m_seats), [this](const auto& seat) {
            return seat.userId != 0 && seat.peerId != m_client->selfUserId();
        });
}

void RollbackLobbyDialog::onRoomJoinRequested(quint64 roomId)
{
    tryJoinRoom(roomId, std::nullopt);
}

void RollbackLobbyDialog::finishRoomSwitch()
{
    // ROOM_LEFT and shutdown of a solo match can arrive in either order.
    // The next room needs its own ICE mesh, so wait for both.
    if (!m_roomSwitch.roomId || m_currentRoomId != 0 || matchTransportInProgress())
        return;
    const auto next = std::exchange(m_roomSwitch, RoomSwitch{});
    tryJoinRoom(next.roomId, next.password);
}

void RollbackLobbyDialog::onRoomSwitchTimeout()
{
    if (m_roomSwitch.roomId == 0)
        return;
    m_roomSwitch = {};
    QMessageBox::warning(this, tr("Couldn't join room"), m_currentRoomId != 0
        ? tr("The lobby didn't answer when you left your room. Try again.")
        : tr("Your game took too long to close. Try joining again once it has."));
}

void RollbackLobbyDialog::tryJoinRoom(quint64 roomId, const std::optional<QString>& suppliedPassword)
{
    if (m_client->state() != LobbyClient::ConnectionState::Connected || m_roomSwitch.roomId != 0) return;
    if (roomId == m_currentRoomId)
    {
        switchToInRoomView();
        return;
    }
    const quint64 previous = m_currentRoomId;
    if (previous != 0 && !aloneInRoom())
    {
        QMessageBox::information(this, tr("Already in a room"),
            tr("Leave your current room before joining another."));
        return;
    }

    // This room's join is already on its way (a double-click, a second click
    // while its ping is measured): don't start another.
    constexpr qint64 kJoinPendingMs = 5'000;
    if (roomId == m_pingCheck.roomId ||
        (roomId == m_joinSentRoomId && QDateTime::currentMSecsSinceEpoch() - m_joinSentMs < kJoinPendingMs))
        return;

    auto it = m_client->rooms().constFind(roomId);
    if (it == m_client->rooms().constEnd())
    {
        if (suppliedPassword)
            onRoomJoinFailed(QStringLiteral("room_not_found"));
        return;
    }
    // A copy: the password prompt below runs an event loop, and a room list
    // arriving under it replaces the client's rooms.
    const LobbyClient::LobbyRoomSummary summary = it.value();

    if ((summary.state == "in_game" || summary.state == "starting") && !summary.lateJoin)
    {
        if (!suppliedPassword && summary.broadcasting && summary.matchId != 0)
        {
            requestWatch(roomId, kWatchOpensViewerWindow);
        }
        else
        {
            QMessageBox::information(this, tr("Match in progress"),
                tr("That room is already playing — try another or wait for it to finish."));
        }
        return;
    }

    // Don't join a room whose ROM we don't have. Otherwise we'd commit, make the
    // other players wait, then fail pre-match sync — which used to hang the whole
    // client. Matched by MD5, the same check onMatchBegin uses, so passing here
    // guarantees the ROM resolves at match start too.
    if (!summary.romMd5.isEmpty() && localRomPathForMd5(summary.romMd5).isEmpty())
    {
        QMessageBox::warning(this, tr("ROM not found"),
            QString(tr("You don't have the ROM for \"%1\" (%2).\n\n"
                    "Add it to your ROM directory and refresh the list, then try again."))
                .arg(summary.name, summary.romName));
        return;
    }

    // The room's limits, checked here so nobody types a password for nothing;
    // the server checks them again. Only a measured ping turns a join away:
    // the region estimate can be far off.
    const int measuredPing = summary.hostId != 0 ? m_client->measuredPingMs(summary.hostId) : -1;
    if (summary.wiredOnly && isWireless(m_client->selfConnection()))
    {
        QMessageBox::information(this, tr("Wired only"),
            tr("\"%1\" doesn't take players on Wi-Fi. Connect with a cable to join it.").arg(summary.name));
        return;
    }
    if (summary.maxPing > 0 && measuredPing > summary.maxPing)
    {
        QMessageBox::information(this, tr("Too far"),
            tr("\"%1\" takes players within %2 ms of the host. Your ping to them is %3 ms.")
                .arg(summary.name).arg(summary.maxPing).arg(measuredPing));
        return;
    }
    // Another room's ping check is moot once this one is asked for.
    cancelPendingPingCheck();

    if (summary.maxPlayers > 0 && summary.maxPlayers - summary.players < m_client->seatsOnThisPc())
    {
        onRoomJoinFailed(summary.maxPlayers == summary.players ? QStringLiteral("full") : QStringLiteral("not_enough_seats"));
        return;
    }
    // Custom codes and patches are accepted before entering the room; a yes
    // comes back here.
    if (askAboutContent(ContentUse::Join, roomId, suppliedPassword))
        return;

    QString password = suppliedPassword.value_or(QString());
    if (summary.hasPassword && !suppliedPassword)
    {
        bool ok = false;
        password = QInputDialog::getText(this, tr("Password required"),
            QString(tr("Enter password for \"%1\":")).arg(summary.name),
            QLineEdit::Password, QString(), &ok);
        if (!ok) return;
        // The prompt ran an event loop: the connection or the room may be gone.
        if (m_client->state() != LobbyClient::ConnectionState::Connected || m_currentRoomId != previous ||
            m_pingCheck.roomId != 0)
            return;
    }

    if (previous != 0)
    {
        if (!aloneInRoom())
            return;
        const QString prompt = inLiveMatch()
            ? tr("End your game, leave your room and join \"%1\"?")
            : tr("Leave your room and join \"%1\"?");
        QMessageBox question(QMessageBox::Question, tr("Switch rooms"), prompt.arg(summary.name),
                             QMessageBox::Yes | QMessageBox::Cancel, this);
        question.setTextFormat(Qt::PlainText);
        question.setDefaultButton(QMessageBox::Cancel);
        if (question.exec() != QMessageBox::Yes)
            return;
        // Both prompts run an event loop. Never close a room someone just joined.
        if (m_client->state() != LobbyClient::ConnectionState::Connected || m_currentRoomId != previous ||
            !aloneInRoom() || m_roomSwitch.roomId != 0)
            return;
        const auto target = m_client->rooms().constFind(roomId);
        if (target == m_client->rooms().constEnd() || target->hostId != summary.hostId)
        {
            onRoomJoinFailed(QStringLiteral("room_not_found"));
            return;
        }
        const bool full = target->maxPlayers > 0 && target->players + m_client->seatsOnThisPc() > target->maxPlayers;
        if (full ||
            ((target->state == "in_game" || target->state == "starting") && !target->lateJoin))
        {
            onRoomJoinFailed(full ? QStringLiteral("not_enough_seats") : QStringLiteral("already_started"));
            return;
        }
        m_roomSwitch = {roomId, password};
        if (!m_roomSwitchTimeout)
        {
            m_roomSwitchTimeout = new QTimer(this);
            m_roomSwitchTimeout->setSingleShot(true);
            m_roomSwitchTimeout->setInterval(10'000); // as long as a match start waits for a game to close
            connect(m_roomSwitchTimeout, &QTimer::timeout, this, &RollbackLobbyDialog::onRoomSwitchTimeout);
        }
        m_roomSwitchTimeout->start();
        onLeaveRoomClicked();
        return;
    }

    // A ping limit and no measurement: the lobby lets this PC measure the host
    // first (after the password, which it checks), so the limit is held to a
    // real number. Without a limit the room's own connection measures it.
    if (summary.maxPing > 0 && measuredPing < 0 && m_client->pingCheckSupported() &&
        m_client->startPingCheck(roomId, password, summary.hostId, summary.maxPing))
    {
        m_pingCheck.roomId = roomId;
        m_pingCheck.hostId = summary.hostId;
        m_pingCheck.password = password;
        m_pingCheck.roomName = summary.name;
        m_pingCheck.hostName = summary.hostName;
        m_pingCheck.maxPing = summary.maxPing;
        refreshPlayBar();
        onRoomListChanged();
        return;
    }
    sendRoomJoin(roomId, password, summary.hostId, measuredPing);
}

void RollbackLobbyDialog::sendRoomJoin(quint64 roomId, const QString& password, quint64 hostId, int measuredPingMs)
{
    int pingMs = measuredPingMs;
    if (pingMs < 0)
    {
        // Sent as an estimate, which never turns the join away.
        pingMs = m_client->predictedPingMs(hostId);
    }
    m_client->joinRoom(roomId, password, pingMs, measuredPingMs >= 0);
    m_joinSentRoomId = roomId;
    m_joinSentMs = QDateTime::currentMSecsSinceEpoch();
}

void RollbackLobbyDialog::cancelPendingPingCheck()
{
    if (m_pingCheck.roomId == 0)
        return;
    m_client->cancelPingCheck();
    m_pingCheck = PendingPingCheck{};
    refreshPlayBar();
    onRoomListChanged();
}

void RollbackLobbyDialog::onPingCheckFinished(quint64 roomId, int pingMs, bool measured)
{
    if (m_pingCheck.roomId == 0 || roomId != m_pingCheck.roomId)
        return;
    const PendingPingCheck check = m_pingCheck;
    m_pingCheck = PendingPingCheck{};
    refreshPlayBar();
    onRoomListChanged();
    if (m_client->state() != LobbyClient::ConnectionState::Connected || m_currentRoomId != 0)
        return;

    if (measured && pingMs > check.maxPing)
    {
        QMessageBox::information(this, tr("Too far"),
            tr("\"%1\" takes players within %2 ms of the host. Your ping to them is %3 ms.")
                .arg(check.roomName).arg(check.maxPing).arg(pingMs));
        return;
    }
    // Measured and within the limit, or not measured at all (the check was
    // refused or ran out of time): the lobby takes an unmeasured join.
    sendRoomJoin(roomId, check.password, check.hostId, measured ? pingMs : -1);
}

void RollbackLobbyDialog::onMatchWatchRequested(quint64 roomId)
{
    requestWatch(roomId, kWatchOpensViewerWindow);
}

void RollbackLobbyDialog::onMatchWatchInWindowRequested(quint64 roomId)
{
    requestWatch(roomId, true);
}

void RollbackLobbyDialog::requestWatch(quint64 roomId, bool newWindow)
{
    if (m_client->state() != LobbyClient::ConnectionState::Connected) return;
    const auto room = m_client->rooms().constFind(roomId);
    if (room != m_client->rooms().constEnd() && room->matchId != 0 && watchingStream(room->matchId))
    {
        // Watched already, here or in a window of its own: that comes forward.
        // One that's closing has to be gone first (onViewerWindowClosed).
        if (m_viewerHost->isClosing(room->matchId))
            m_watchOnceClosed.insert(room->matchId, { roomId, newWindow });
        else
            focusStream(room->matchId);
        return;
    }
    // Never a viewer of this PC's own match, from anywhere.
    if (room != m_client->rooms().constEnd() && isOwnMatch(room.value()))
        return;
    // A window of its own watches beside a room or a game; the main window
    // keeps its rules.
    if (!newWindow && m_currentRoomId != 0)
    {
        QMessageBox::information(this, tr("In a room"),
            tr("Leave your room before watching a match."));
        return;
    }
    if (room == m_client->rooms().constEnd())
        return;
    if (!room->broadcasting || room->matchId == 0)
    {
        QMessageBox::information(this, tr("Not live"),
            tr("That match isn't streaming a live replay, so there's nothing to watch."));
        return;
    }
    // Without the ROM there's nothing to ask: watching says it's missing.
    if (!romPathForMatch(room.value()).isEmpty() &&
        askAboutContent(newWindow ? ContentUse::WatchInWindow : ContentUse::Watch, roomId))
        return;
    m_watchRequests.insert(room->matchId, room.value());
    if (newWindow)
        openViewerWindow(room.value());
    else
        beginSpectate(room->matchId, room->romName, room->romMd5);
}

void RollbackLobbyDialog::onRoomCreateFailed(const QString& reason)
{
    if (m_createRoomDialog)
    {
        m_createRoomDialog->showCreateFailure(reason);
        return;
    }
    QMessageBox::warning(this, tr("Couldn't create room"), reason);
}

namespace
{
    // This client's own pack's entry for one of a game's options, if it has
    // one, named as players see it (GameSettingsCatalog::markedName).
    std::optional<CoreGameOptionInfo> ownGameOption(const QString& romMd5, const QString& id)
    {
        for (CoreGameOptionInfo& info : CoreGetGameOptions(romMd5.toStdString(), GameSettingsCatalog::language()))
        {
            if (QString::fromStdString(info.Id) == id)
            {
                info.Label = GameSettingsCatalog::markedName(id, QString::fromStdString(info.Label)).toStdString();
                return std::move(info);
            }
        }
        return std::nullopt;
    }

    // The server takes labels of up to 48 characters.
    QString roomLabel(const std::string& english)
    {
        QString label = QString::fromStdString(english);
        if (label.size() > 48)
            label.truncate(label.at(47).isHighSurrogate() ? 47 : 48);
        return label;
    }

    // A pack's option as the room's list carries it, with the English label:
    // other clients show their own pack's when they have it.
    LobbyClient::LobbyGameOption roomGameOption(const CoreGameOptionInfo& info)
    {
        return { QString::fromStdString(info.Id), roomLabel(info.EnglishLabel) };
    }

    // Likewise a preset, which the room carries in the same shape.
    LobbyClient::LobbyGameOption roomGameOptionsPreset(const CoreGameOptionPresetInfo& info)
    {
        return { QString::fromStdString(info.Id), roomLabel(info.EnglishLabel) };
    }

    QStringList gameOptionIds(const QList<LobbyClient::LobbyGameOption>& options)
    {
        QStringList ids;
        for (const auto& option : options)
            ids << option.id;
        return ids;
    }

    QMap<QString, QString> gameOptionLists(const QList<LobbyClient::LobbyGameOption>& options)
    {
        QMap<QString, QString> lists;
        for (const auto& option : options)
        {
            if (!option.param.isEmpty())
                lists.insert(option.id, option.param);
        }
        return lists;
    }

    // A room option's stage list as this client's pack reads it, or none.
    CoreStageList roomStageList(const QString& romMd5, const LobbyClient::LobbyGameOption& option,
                                CoreStageListInfo& info)
    {
        if (option.param.isEmpty() || !CoreGetStageList(romMd5.toStdString(), option.id.toStdString(),
                                                        GameSettingsCatalog::language(), info))
            return {};
        return stageListFor(info, option.param);
    }

    // "12 stages on 1 page: Dream Land, Battlefield, ... and 8 more", or empty.
    QString stageListLine(const QString& romMd5, const LobbyClient::LobbyGameOption& option)
    {
        CoreStageListInfo info;
        const CoreStageList all = roomStageList(romMd5, option, info);
        // Its stages by name.
        const std::vector<CoreStageListEntry>& entries = all.Stages;
        if (entries.empty())
            return QString();
        QStringList names;
        for (size_t i = 0; i < entries.size() && i < 5; i++)
        {
            if (const CoreStageListStage* s = info.stage(entries[i].Stage))
                names << QString::fromStdString(s->Name);
        }
        if (entries.size() > 5)
            names << RollbackLobbyDialog::tr("and %n more", nullptr, int(entries.size()) - 5);
        return QStringLiteral("%1: %2").arg(stageListCountText(info, all), names.join(QStringLiteral(", ")));
    }

    // A room option's stage list's name, in this client's language when it's
    // one of its pack's preset lists: the room's word for it, else this
    // client's preset list with the same stages (a host without names), else
    // empty.
    QString roomStageListName(const QString& romMd5, const LobbyClient::LobbyGameOption& option)
    {
        CoreStageListInfo info;
        const CoreStageList entries = roomStageList(romMd5, option, info);
        if (!option.paramPresetId.isEmpty())
        {
            const bool saved = SavedGameSettings::isPresetId(option.paramPresetId);
            const CoreStageListPreset* own = saved ? nullptr : info.preset(option.paramPresetId.toStdString());
            if (own)
                return QString::fromStdString(own->Label);
            // A lobby's ruleset's list goes by the ruleset's name.
            const QString ruleset = saved ? QString()
                : GameSettingsCatalog::forRom(romMd5).rulesetListName(option.id, option.paramPresetId, option.param);
            return !ruleset.isEmpty() ? ruleset : option.paramPresetLabel;
        }
        for (const CoreStageListPreset& preset : info.Presets)
        {
            if (!entries.empty() && preset.List == entries)
                return QString::fromStdString(preset.Label);
        }
        return QString();
    }

    // The room's options this client's packs don't hide: what's counted and
    // named. When only hidden ones are on, those, so the room doesn't pass
    // for the unchanged game.
    QList<LobbyClient::LobbyGameOption> shownGameOptions(const QString& romMd5,
                                                         const QList<LobbyClient::LobbyGameOption>& options)
    {
        const GameSettingsCatalog catalog = GameSettingsCatalog::forRom(romMd5);
        QList<LobbyClient::LobbyGameOption> shown;
        for (const auto& option : options)
        {
            if (!catalog.isHidden(option.id))
                shown << option;
        }
        return shown.isEmpty() ? options : shown;
    }
}

void RollbackLobbyDialog::onRoomStateChanged(const QJsonObject& roomState)
{
    const quint64 roomId = static_cast<quint64>(roomState.value("id").toDouble());
    if (roomId == 0 || roomId != m_currentRoomId)
        return;

    const bool wasAlone = aloneInRoom();
    const QString name = roomState.value("name").toString();
    const QJsonObject rom = roomState.value("rom").toObject();
    const QString romName = rom.value("name").toString();
    const QString romMd5 = rom.value("md5").toString();
    const QString romRegion = rom.value("region").toString();
    const int roomPrediction = std::clamp(
        roomState.value("prediction").toInt(kDefaultPredictionWindow), 1, 9);
    const bool roomPredictionAuto = roomState.value("predictionAuto").toBool(true);
    const int pacing = roomState.value("pacing").toInt() == 1 ? 1 : 0;
    const int maxPlayers = roomState.value("maxPlayers").toInt();
    const QString state = roomState.value("state").toString();
    const quint64 hostId = static_cast<quint64>(roomState.value("hostId").toDouble());
    const bool iAmHost = (hostId == m_client->selfUserId());

    // New servers publish the host's choice. With an older server, preserve the
    // host's local checkbox so an unrelated ROOM_STATE cannot silently disarm it;
    // non-hosts have no authoritative value to display and therefore show off.
    bool liveReplayEnabled = roomState.contains("liveReplayEnabled")
        ? roomState.value("liveReplayEnabled").toBool()
        : (iAmHost && m_broadcastCheck && m_broadcastCheck->isChecked());

    // Initialize each room we host from our own saved choice, including Quick
    // Match rooms. Remote hosts' settings must never replace that preference.
    if (iAmHost && state == "waiting" && !m_liveReplayPreferencePublished)
    {
        m_liveReplayPreferencePublished = true;
        const bool preferred = liveReplayPreference();
        if (roomState.contains("liveReplayEnabled") && liveReplayEnabled != preferred)
            m_client->updateRoomLiveReplay(preferred);
        liveReplayEnabled = preferred;
    }

    m_currentRoomGame       = romName;
    m_currentRoomMd5        = romMd5;
    m_currentRoomRegion     = romRegion;
    m_currentRoomPrediction = roomPrediction;
    m_predictionAuto        = roomPredictionAuto;
    m_currentRoomPacing     = pacing;
    m_currentRoomHostId     = hostId;
    m_serverAcceptsInGameSettings = roomState.value("inGameSettings").toBool(false);
    m_roomLateJoin = roomState.value("lateJoin").toBool(false);
    m_roomReseat = roomState.value("reseat").toBool(false);
    m_canStartAlone = roomState.value("canStartAlone").toBool(false);

    // The host's late join choice, on servers that have it.
    m_roomHasLateJoinOption = roomState.contains("lateJoinEnabled");
    m_roomLateJoinEnabled = roomState.value("lateJoinEnabled").toBool(false);
    if (m_lateJoinCheck)
    {
        m_suppressSettingsSignal = true;
        m_lateJoinCheck->setChecked(m_roomLateJoinEnabled);
        m_suppressSettingsSignal = false;
        m_lateJoinCheck->setVisible(m_roomHasLateJoinOption);
    }

    // Save data is the host's choice per room too: which save the next match
    // starts from.
    m_roomHasSaveDataOption = roomState.contains("saveData");
    {
        const QJsonObject saveData = roomState.value("saveData").toObject();
        QStringList kinds;
        for (const auto& kind : saveData.value("kinds").toArray())
            kinds << kind.toString();
        m_roomSaveDataEnabled = saveData.value("enabled").toBool(false);
        m_roomSaveDataLabel = saveData.value("label").toString();
        m_roomSaveDataKinds = kinds;
        m_roomSaveDataBytes = saveData.value("bytes").toInt();
        m_roomSaveDataHash = saveData.value("hash").toString();
    }
    if (m_saveDataCheck)
    {
        m_suppressSettingsSignal = true;
        m_saveDataCheck->setChecked(m_roomSaveDataEnabled);
        m_suppressSettingsSignal = false;
        m_saveDataCheck->setVisible(m_roomHasSaveDataOption);
    }
    // Game options are the host's choice per room too, and the server keeps
    // the list and the preset it makes up. The Game settings list shows them.
    m_roomGameOptionsOffered = roomState.value("gameOptionsOffered").toBool();
    m_roomGameOptionsMax = roomState.contains("gameOptionsMax")
        ? std::clamp(roomState.value("gameOptionsMax").toInt(), 1, CoreGameOptionsMaxOptions)
        : CoreGameOptionsLegacyMaxOptions;
    m_roomGameOptionParams = roomState.value("gameOptionParams").toBool();
    m_roomGameOptions = LobbyClient::parseGameOptions(roomState.value("gameOptions"));
    m_roomCustomCodes = LobbyClient::takeCustomCodes(m_roomGameOptions);
    if (!iAmHost)
        m_hostCodesMd5.clear();
    else if (m_hostCodesMd5 != m_currentRoomMd5)
        readHostCodes();
    m_roomGameOptionsPreset = LobbyClient::parseGameOptionsPreset(roomState.value("gameOptionsPreset"));
    if (!iAmHost || state != "waiting" ||
        (m_roomGameOptions == m_sentGameOptions && m_roomGameOptionsPreset == m_sentGameOptionsPreset &&
         gameOptionIds(m_roomCustomCodes) == m_sentCustomCodes))
        m_gameOptionsResync->stop();
    // Join limits are the host's too, and can change at any time.
    m_roomHasJoinLimits = roomState.contains("joinLimits");
    {
        const QJsonObject limits = roomState.value("joinLimits").toObject();
        m_roomMaxPing = std::max(0, limits.value("maxPing").toInt());
        m_roomWiredOnly = limits.value("wiredOnly").toBool();
    }
    updateJoinLimitControls();

    // A room made through Create Room starts with what was chosen in the last
    // one made for its game, once the server says what this room offers.
    if (iAmHost && state == "waiting" && !m_createdRoomRestored && !m_createdRoomMd5.isEmpty() &&
        m_createdRoomMd5.compare(romMd5, Qt::CaseInsensitive) == 0)
    {
        m_createdRoomRestored = true;
        restoreRoomChoices();
    }

    // Pacing is host-authoritative and applies to every seat. Mirror it into the
    // engine setting now (host included) so the match starts on the room's model;
    // reset_gekko_log() reads Rollback_PacingMode when the session begins.
    CoreSettingsSetValue(SettingsID::Rollback_PacingMode, pacing);

    // Auto-stop emulation if the room transitioned out of in_game while we
    // still had a live local match (host dropped it for everyone).
    const QString prevState = m_currentRoomState;
    m_currentRoomState = state;
    // So is the room's size, while it waits.
    m_roomResizable = roomState.value("resizable").toBool();
    m_roomMaxPlayers = maxPlayers;
    m_roomSeatedCount = int(roomState.value("players").toArray().size());
    m_currentRoomName = name;
    // Any room state answers a name we sent, taken or refused: the server's
    // name is the room's name. Older servers send no "renamable".
    m_roomRenamable = roomState.value("renamable").toBool();
    if (m_roomNameResync) m_roomNameResync->stop();
    m_sentRoomName.clear();
    // The app header: the room's name, its seats and its state.
    refreshPlayBar();
    refreshRosterAdd();
    updateRoomSizeControls();
    updateRoomNameControls();
    // A match that ended while it waited for our open game to close.
    if (state != "in_game")
        m_gameClosingMatchId = 0;
    if (prevState == "in_game" && state != "in_game" &&
        (m_emulationActive || m_awaitingEmulationStart))
    {
        appendChatSystemLine(CHANNEL_ROOM, tr("Host ended the match — stopping game."));
        emit closeMatchRequested();
    }

    // ── Title bar ──
    const QString title = name.isEmpty() ? romName
        : romName.isEmpty() || name == romName ? name
        : QStringLiteral("%1 — %2").arg(name, romName);
    m_roomTitle->setText(title);
    // A room in its own window carries its name there too (a rename).
    if (m_roomPopout && m_roomWindow && m_roomWindow->isPoppedOut())
        m_roomPopout->setWindowTitle(title.isEmpty() ? tr("Room") : title);
    m_roomBadge->setGame(romName, coverPathForMd5(romMd5));

    const QJsonArray players = roomState.value("players").toArray();
    m_currentRoomHostName.clear();
    for (const auto& v : players)
    {
        const auto p = v.toObject();
        if (static_cast<quint64>(p.value("userId").toDouble()) == hostId)
            m_currentRoomHostName = p.value("username").toString();
    }
    {
        m_roomSubText.clear();
        if (!romRegion.isEmpty())
            m_roomSubText << romRegion;
        if (roomState.value("private").toBool())
            m_roomSubText << tr("Private");
        refreshRoomTitleTip();
        refreshPlayerSpectatorChat();
    }

    // Delay remains local to every player. Prediction mirrors authoritative
    // room state; updateRollbackSettingControls() decides who may edit them.
    if (m_delayStepper && m_predictionStepper)
    {
        if (m_delayAuto)
            setRoomDelayValue(m_currentRoomDelay);
        m_predictionStepper->setAutomatic(roomPredictionAuto);
        m_predictionStepper->setValue(roomPrediction);
    }
    updateRollbackSettingControls();

    // The host's prediction reaches every seat through ROOM_STATE, the host's
    // own included, so each player's running match switches to it on receipt.
    // Players may switch a few frames apart: the window only limits how far
    // each client predicts ahead, so the match stays in sync either way.
    if (inLiveMatch() && roomPrediction != m_livePrediction)
    {
        m_livePrediction = roomPrediction;
        rmgk_gekko::set_live_prediction_window(roomPrediction);
        CoreAddCallbackMessage(CoreDebugMessageType::Info,
            QString("Rollback lobby live prediction=%1").arg(roomPrediction).toUtf8().constData());
    }

    // The host owns the room-wide live-replay choice, but every seated player
    // sees its authoritative value. Non-hosts get a disabled checkbox instead
    // of a hidden option. Local saving remains each player's separate choice.
    if (m_broadcastCheck)
    {
        m_suppressSettingsSignal = true;
        m_broadcastCheck->setChecked(liveReplayEnabled);
        m_suppressSettingsSignal = false;
        m_broadcastCheck->setVisible(true);
    }
    updateRecordingControls();

    // ── Seats ──
    QVector<bool> filled(4, false);
    for (const auto& v : players)
    {
        const auto p = v.toObject();
        const int slot = p.value("slot").toInt();
        if (slot < 1 || slot > 4) continue;
        const QString user = p.value("username").toString();
        const quint64 uid = static_cast<quint64>(p.value("userId").toDouble());
        const quint64 peerId = LobbyClient::seatPeerId(p);
        const bool slotIsHost = (uid == hostId);
        // Every seat on this PC: no connection to measure, and the same delay.
        const bool slotIsSelf = (peerId == m_client->selfUserId());
        const int pingMs = slotIsSelf ? 0 : m_client->measuredPingMs(peerId);
        const int frameDelay = slotIsSelf
            ? m_currentRoomDelay
            : p.value("frameDelay").toInt(-1);
        QString connectionType;
        QString country;
        bool anonymous = false;
        const auto userIt = m_client->users().constFind(uid);
        if (userIt != m_client->users().constEnd())
        {
            connectionType = userIt->connection;
            country = userIt->country;
            anonymous = userIt->anonymous;
        }
        // The host can remove any seated player except the ones on their own PC.
        const bool canKick = iAmHost && !slotIsSelf;
        if (m_seats[slot - 1].userId != uid)
        {
            m_seats[slot - 1].iceAttempt = 1;
            m_seats[slot - 1].iceMaxAttempts = 20;
        }
        m_seats[slot - 1].userId = uid;
        m_seats[slot - 1].peerId = peerId;
        // Older servers don't send inMatch; everyone seated then plays.
        m_seats[slot - 1].inMatch = state == "in_game" && p.value("inMatch").toBool(true);
        renderSeatFilled(m_seats[slot - 1], user, slotIsHost, slotIsSelf,
                         pingMs, frameDelay, canKick, connectionType);
        const QString seatCountry = anonymous ? QString() : country;
        m_seats[slot - 1].row->setCountry(seatCountry, countryTooltip(seatCountry));
        if (!slotIsSelf && pingMs < 0)
            m_seats[slot - 1].row->setLinkConnecting(m_seats[slot - 1].iceAttempt,
                                                     m_seats[slot - 1].iceMaxAttempts);
        // Older servers don't send inMatch; everyone seated then plays.
        m_seats[slot - 1].row->setWaitingToJoin(state == "in_game" && !p.value("inMatch").toBool(true));
        filled[slot - 1] = true;
    }
    for (int i = 0; i < 4; ++i)
    {
        // A seat past the room's size may be one the host just took away.
        if (!filled[i])
            renderSeatEmpty(m_seats[i]);
        m_seats[i].row->setVisible(i < maxPlayers);
    }
    placeDelayControl();
    // Whether you're seated, for your replay.
    refreshRoomSummary();

    // The next match's ROOM_STATE arrives before its MATCH_BEGIN, so the last
    // match's port count is forgotten here: 0 is not known yet.
    if (state == "waiting")
        m_matchPorts = 0;

    // Seat reorder is host-only. Show the drag grip on occupied, visible seats
    // so the host can drag one onto another to swap them. While a match runs,
    // only its players move, within the ports it emulates.
    const bool reseatInGame = state == "in_game" && m_roomReseat;
    m_canReorderSeats = iAmHost && (state == "waiting" || reseatInGame);
    for (int i = 0; i < 4; ++i)
    {
        const bool movable = state == "waiting" ||
            (m_seats[i].inMatch && (m_matchPorts == 0 || i < m_matchPorts));
        m_seats[i].row->setHostTools(
            m_canReorderSeats && i < maxPlayers && m_seats[i].userId != 0 && movable,
            m_seats[i].canKick && m_seats[i].userId != 0);
    }
    if (m_seatDraggingSlot != 0 && (!m_canReorderSeats || m_seats[m_seatDraggingSlot - 1].userId == 0))
        endSeatDrag(QPoint(), false);

    // Late join: track who sits outside the running match. Players in the
    // match hear about a newcomer waiting to join; the newcomer learns what
    // happens next.
    {
        const quint64 selfId = m_client->selfUserId();
        QSet<quint64> outOfMatch;
        QSet<quint64> playedThisMatch;
        m_lateJoinCapableUsers.clear();
        m_saveDataCapableUsers.clear();
        m_gameOptionsUserMax.clear();
        bool selfOutOfMatch = false;
        for (const auto& v : players)
        {
            const auto p = v.toObject();
            const quint64 uid = static_cast<quint64>(p.value("userId").toDouble());
            if (p.value("lateJoin").toBool())
                m_lateJoinCapableUsers.insert(uid);
            if (p.value("saveData").toBool())
                m_saveDataCapableUsers.insert(uid);
            // Clients from before presets don't say how many: they take 8.
            if (p.value("gameOptions").toBool())
                m_gameOptionsUserMax.insert(uid, p.contains("gameOptionsMax")
                    ? std::clamp(p.value("gameOptionsMax").toInt(), CoreGameOptionsLegacyMaxOptions, CoreGameOptionsMaxOptions)
                    : CoreGameOptionsLegacyMaxOptions);
            if (state == "in_game" && !p.value("inMatch").toBool(true))
            {
                outOfMatch.insert(uid);
                if (uid == selfId)
                    selfOutOfMatch = true;
            }
            else if (state == "in_game")
            {
                playedThisMatch.insert(uid);
            }
        }
        // Someone who drops stays known as a player of this match.
        if (state == "in_game")
            m_matchPlayedUsers.unite(playedThisMatch);
        else
            m_matchPlayedUsers.clear();
        // A refusal for another build holds only while that PC stays seated.
        QSet<quint64> seatedPcs;
        for (const auto& seat : m_seats)
        {
            if (seat.userId != 0)
                seatedPcs.insert(seat.peerId != 0 ? seat.peerId : seat.userId);
        }
        m_lateJoinOtherBuild.intersect(seatedPcs);
        const bool selfPlaying = m_emulationActive || m_awaitingEmulationStart;
        if (m_roomSeatsSeen && selfPlaying && m_roomLateJoin)
        {
            for (const quint64 uid : outOfMatch)
            {
                if (m_client->isOnThisPc(uid) || m_knownSeatedUsers.contains(uid))
                    continue;
                const QString who = lobbyUserName(uid);
                quint64 pc = uid;
                for (const auto& seat : m_seats)
                {
                    if (seat.userId == uid && seat.peerId != 0)
                        pc = seat.peerId;
                }
                const bool otherBuild = lateJoinOtherBuild(uid, pc);
                if (otherBuild)
                    appendChatSystemLine(CHANNEL_ROOM, iAmHost
                        ? tr("%1 is waiting to join, but they're on a different RMG-K version, so they can't be "
                             "added to this game. They can play in the next match.").arg(who)
                        : tr("%1 is waiting to join, but they're on a different RMG-K version from the host, so "
                             "they'll play in the next match.").arg(who),
                        QStringLiteral("error-warning-line"), Role::Warn);
                else
                    appendChatSystemLine(CHANNEL_ROOM, iAmHost
                        ? tr("%1 is waiting to join. Click Add to Game on their seat to bring them in.").arg(who)
                        : tr("%1 is waiting to join. The host can add them to the game.").arg(who),
                        QStringLiteral("user-add-line"), Role::Warn);
                constexpr qint64 kWaitingNoticeGapMs = 30000;
                const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
                const auto last = m_waitingNoticeMs.constFind(uid);
                if (last != m_waitingNoticeMs.constEnd() && nowMs - *last < kWaitingNoticeGapMs)
                    continue;
                m_waitingNoticeMs.insert(uid, nowMs);
                if (otherBuild)
                    emit overlayMessage(tr("%1 is waiting for the next match (different version)").arg(who));
                else
                    emit overlayMessage(iAmHost
                        ? tr("%1 is waiting to join (Add to Game in the lobby)").arg(who)
                        : tr("%1 is waiting to join").arg(who));
            }
        }
        if (selfOutOfMatch && m_roomLateJoin && m_lateJoin.role == LateJoinRole::None && !selfPlaying)
        {
            if (!m_announcedWaitingSelf)
            {
                m_announcedWaitingSelf = true;
                if (selfOtherBuildThanHost())
                {
                    const QString mine = lobbyClientVersion(m_client->selfUserId());
                    const QString theirs = lobbyClientVersion(m_currentRoomHostId);
                    appendChatSystemLine(CHANNEL_ROOM,
                        tr("A match is in progress. You're on a different RMG-K version from the host (you have %1, "
                           "they have %2), so you can't be added to it. You'll play in the next match.")
                            .arg(mine, theirs),
                        QStringLiteral("error-warning-line"), Role::Warn);
                }
                else
                {
                    appendChatSystemLine(CHANNEL_ROOM,
                        tr("A match is in progress. The host can add you to the game; it starts on its own when they do."),
                        QStringLiteral("time-line"));
                }
            }
        }
        else if (!selfOutOfMatch)
        {
            m_announcedWaitingSelf = false;
        }
        m_outOfMatchUsers = outOfMatch;
        // Waiting outside the game unlocks Record session (and joining locks it).
        updateRecordingControls();
    }

    // Flash + chime when a *new* player takes a seat. Compare this ROOM_STATE's
    // seated set against the last one; any id that's newly present (and isn't us)
    // is a join. The first ROOM_STATE after entering a room just seeds the set —
    // its occupants were already there, so they don't count as joins.
    {
        QSet<quint64> currentSeated;
        for (const auto& v : players)
        {
            const quint64 uid = static_cast<quint64>(v.toObject().value("userId").toDouble());
            if (uid != 0) currentSeated.insert(uid);
        }
        bool sawNewPeer = false;
        for (const auto& s : m_seats)
        {
            if (s.userId == 0 || m_client->isOnThisPc(s.userId) || m_knownSeatedUsers.contains(s.userId))
                continue;
            // Probe a newly-seated peer immediately so their ping appears within
            // an RTT instead of waiting on the next probe tick — and so this
            // player's Auto delay resolves from real ping before the match begins.
            m_client->requestPingProbe(s.peerId);
            sawNewPeer = true;
        }
        // Chime only once we've settled in: the first ROOM_STATE's occupants were
        // already here, so they don't count as joins.
        if (m_roomSeatsSeen && sawNewPeer)
            notifyPlayerJoined();
        m_knownSeatedUsers = currentSeated;
        m_roomSeatsSeen = true;
    }

    // The game settings, the seats or the last match may have changed what the
    // next match starts from; the room shows it once it's waiting.
    syncHostSaveChoice();
    syncHostCodes();
    askAboutRoomContent();

    // Start button gating (host-only): waiting, 2+ seated, every pair measured.
    // Re-resolve local Auto after seat changes too: a join/leave can change this
    // player's worst relevant path even before another probe result arrives.
    // Publish a restored fixed choice once the initial room state has arrived.
    if (m_delayAuto || !m_localDelayPublished)
        applyLocalFrameDelay(false);
    refreshStartButton();
    refreshAdmitButtons();
    refreshDelaySuggestions();
    if (wasAlone != aloneInRoom())
        onRoomListChanged();
}

void RollbackLobbyDialog::rememberRoomChoices(const QVariantMap& choices)
{
    if (m_createdRoomMd5.isEmpty() || m_createdRoomMd5.compare(m_currentRoomMd5, Qt::CaseInsensitive) != 0)
        return;
    QSettings s("RMG-K", "n02");
    s.beginGroup(CreateRoomDialog::romSettingsGroup(m_createdRoomMd5));
    // An empty value drops a choice this version no longer has.
    for (auto it = choices.cbegin(); it != choices.cend(); ++it)
    {
        if (it.value().isValid())
            s.setValue(it.key(), it.value());
        else
            s.remove(it.key());
    }
    s.endGroup();
}

// What the room doesn't offer, or can't take now, stays off without a word:
// an option the game's pack no longer has or that doesn't fit the ROM, or a
// save file that's gone. The changes come back in ROOM_STATE like the host's own.
void RollbackLobbyDialog::restoreRoomChoices()
{
    QSettings s("RMG-K", "n02");
    s.beginGroup(CreateRoomDialog::romSettingsGroup(m_currentRoomMd5));
    const QString romFile = localRomPathForMd5(m_currentRoomMd5);

    if (m_roomHasLateJoinOption && !m_roomLateJoinEnabled && s.value("LateJoin", false).toBool())
        m_client->updateRoomLateJoin(true);

    // A "SaveContinue" left by an older version is ignored: the picks say
    // themselves whether matches carry on from one another.
    if (m_roomHasSaveDataOption && !m_roomSaveDataEnabled && s.value("SaveData", false).toBool())
    {
        m_hostSaveChoice = StartingSaveDialog::pickAgain(s.value("SaveSource").toString(), s.value("SaveFile").toString(),
                                                         s.value("SaveKeepFile", false).toBool(),
                                                         romFile, m_currentRoomMd5);
        if (m_hostSaveChoice)
        {
            m_matchSaveFromPick = false;
            m_keepCopyOfMatch = false;
            if (m_hostSaveChoice->KeepFileUpdated)
            {
                m_keepCopyFile = m_hostSaveChoice->File;
                m_keepCopyEnabled = true;
                m_keepCopyFromPick = true;
                m_keepCopyHolds = m_hostSaveChoice->Data;
            }
            publishHostSaveChoice();
        }
    }

    // Game settings, as picked in Create Room: a preset by its id, so it gets
    // the options the pack gives it now; a saved set by its id, as it is now
    // (none once it's deleted); or the custom set made there. Nothing
    // remembered is Default.
    const GameSettingsCatalog catalog = GameSettingsCatalog::forRom(m_currentRoomMd5);
    const QList<SavedGameSettings> saved = catalog.savedSets(m_currentRoomMd5);
    const GameSettingsChoice gameSettings = m_createdRoomOptions.isEmpty()
        ? catalog.rememberedChoice(s, saved) : catalog.choiceFor(m_createdRoomOptions, m_createdRoomLists, saved);
    s.endGroup();
    if (m_roomGameOptionsOffered && m_roomGameOptions.isEmpty() && !gameSettings.Options.isEmpty())
        publishGameOptions(gameSettings.Options, gameSettings.Lists, nullptr,
                           gameSettings.Type == GameSettingsChoice::Kind::Saved ? gameSettings.Id : QString());
}

void RollbackLobbyDialog::updateRecordingControls()
{
    updateSaveDataControls();
    updateGameOptionControls();
    if (!m_recordCheck || !m_broadcastCheck)
        return;

    const bool iAmHost = m_client && m_currentRoomId != 0 &&
        m_currentRoomHostId == m_client->selfUserId();
    const bool editable = m_currentRoomState == "waiting" && !matchTransportInProgress();
    // A player waiting outside a running game still picks for their own
    // replay: if they're added, it starts from the frame they join.
    const bool waitingOutsideGame = m_client && m_currentRoomState == QLatin1String("in_game") &&
        m_outOfMatchUsers.contains(m_client->selfUserId()) && !matchTransportInProgress();
    const bool recordEditable = editable || waitingOutsideGame;

    if (m_rmgrRecordCheck)
        m_rmgrRecordCheck->setEnabled(recordEditable);
    m_recordCheck->setEnabled(recordEditable);
    if (!recordEditable)
    {
        m_recordCheck->setToolTip(
            tr("Recording can't be changed during a match."));
    }
    else
    {
        m_recordCheck->setToolTip(
            tr("Saves a .krec file on your PC.\n"
                           "Each player chooses for themselves."));
    }

    m_broadcastCheck->setEnabled(iAmHost && editable);
    if (!iAmHost)
    {
        m_broadcastCheck->setToolTip(tr("Set by the host."));
    }
    else if (!editable)
    {
        m_broadcastCheck->setToolTip(
            tr("Can't be changed during a match."));
    }
    else
    {
        m_broadcastCheck->setToolTip(QString());
    }

    m_lateJoinCheck->setEnabled(iAmHost && editable);
    if (!iAmHost)
    {
        m_lateJoinCheck->setToolTip(tr("Set by the host."));
    }
    else if (!editable)
    {
        m_lateJoinCheck->setToolTip(
            tr("Late join can't be changed during a match."));
    }
    else
    {
        m_lateJoinCheck->setToolTip(
            tr("Let players join while a game is running. You add them with Add to Game."));
    }
    // The room settings say why their switches are greyed out mid-match.
    m_sessionLockNote->setVisible(m_currentRoomId != 0 && !editable);
    refreshRoomSummary();
}

void RollbackLobbyDialog::refreshRoomSummary()
{
    if (!m_roomSummary || !m_recordCheck || !m_broadcastCheck || !m_lateJoinCheck || !m_saveDataCheck)
        return;
    QString lead;
    QStringList items;
    if (m_currentRoomId != 0)
    {
        // The game settings as their list shows them, a pick on its way to the
        // server included. The game played unchanged has none to name.
        const bool iAmHost = m_client && m_currentRoomHostId == m_client->selfUserId();
        const bool pending = iAmHost && m_currentRoomState == "waiting" && !matchTransportInProgress() &&
                             m_gameOptionsResync->isActive();
        if (m_roomGameOptionsOffered)
            lead = gameOptionsTag(m_currentRoomMd5, pending ? m_sentGameOptions : m_roomGameOptions,
                                  pending ? m_sentGameOptionsPreset : m_roomGameOptionsPreset);
        // Then the switches, only the ones that are on.
        if (m_broadcastCheck->isChecked())
            items << tr("Spectators", "room summary: spectators are allowed");
        if (!m_lateJoinCheck->isHidden() && m_lateJoinCheck->isChecked())
            items << tr("Late joins", "room summary: players can join after the match starts");
        if (!m_saveDataCheck->isHidden() && m_saveDataCheck->isChecked())
            items << tr("Synced save", "room summary: the match starts from the host's save data");
        // Only a player in a seat records the match.
        const quint64 selfId = m_client ? m_client->selfUserId() : 0;
        const bool seated = std::any_of(std::begin(m_seats), std::end(m_seats),
                                        [selfId](const SeatRow& seat) { return selfId != 0 && seat.userId == selfId; });
        if (seated && m_recordCheck->isChecked())
            items << tr("Your replay saved", "room summary: this player saves a replay file");
    }
    m_roomSummary->setSummary(lead, items);
    const bool shown = !m_roomSummary->isEmpty();
    m_roomSummary->setToolTip(m_roomSummary->summaryText());
    m_roomSummary->setVisible(shown);
    // With the line under it, the name is a size smaller so both fit the bar.
    const QFont titleFont = LobbyTheme::uiFont(shown ? 16 : 17, QFont::Bold);
    if (m_roomTitle->font() != titleFont)
        m_roomTitle->setFont(titleFont);
}

void RollbackLobbyDialog::updateJoinLimitControls()
{
    if (!m_joinLimitsBox)
        return;
    const bool iAmHost = m_client && m_currentRoomId != 0 && m_currentRoomHostId == m_client->selfUserId();
    // Only the limits the lobby allows; with neither, not the label either.
    const bool pingAllowed = !m_client || m_client->maxPingLimitAllowed();
    const bool wiredAllowed = !m_client || m_client->wiredOnlyLimitAllowed();
    m_joinLimitsBox->setVisible(m_roomHasJoinLimits && (pingAllowed || wiredAllowed));
    m_joinPingCombo->setVisible(pingAllowed);
    // Without the ping list, Wired only goes in its place beside the label
    // rather than under an empty row.
    const bool wiredBesideLabel = m_joinLimitsRow->indexOf(m_wiredOnlyCheck) >= 0;
    if (pingAllowed == wiredBesideLabel)
    {
        if (pingAllowed)
        {
            m_joinLimitsRow->removeWidget(m_wiredOnlyCheck);
            static_cast<QBoxLayout*>(m_wiredOnlyRow->layout())->insertWidget(0, m_wiredOnlyCheck);
        }
        else
        {
            m_wiredOnlyRow->layout()->removeWidget(m_wiredOnlyCheck);
            m_joinLimitsRow->addWidget(m_wiredOnlyCheck, 1);
        }
    }
    m_wiredOnlyCheck->setVisible(wiredAllowed);
    m_wiredOnlyRow->setVisible(pingAllowed && wiredAllowed);
    const bool wasSuppressed = m_suppressSettingsSignal;
    m_suppressSettingsSignal = true;
    const int index = m_joinPingCombo->findData(m_roomMaxPing);
    if (index >= 0)
    {
        m_joinPingCombo->setCurrentIndex(index);
    }
    else
    {
        // A limit this client doesn't offer, set by some other client.
        m_joinPingCombo->addItem(CreateRoomDialog::pingLimitText(m_roomMaxPing), m_roomMaxPing);
        m_joinPingCombo->setCurrentIndex(m_joinPingCombo->count() - 1);
    }
    m_wiredOnlyCheck->setChecked(m_roomWiredOnly);
    m_suppressSettingsSignal = wasSuppressed;
    m_joinPingCombo->setEnabled(iAmHost);
    m_wiredOnlyCheck->setEnabled(iAmHost);
    if (m_roomSettingsButton)
    {
        // A tinted gear says something under it isn't the default.
        const bool custom = !m_predictionAuto || (pingAllowed && m_roomMaxPing > 0) || (wiredAllowed && m_roomWiredOnly);
        m_roomSettingsButton->setIconColorOverride(custom ? LobbyTheme::tokens().accentInk : QColor());
    }
}

void RollbackLobbyDialog::updateRoomSizeControls()
{
    if (!m_roomSizeBox)
        return;
    const bool iAmHost = m_client && m_currentRoomId != 0 && m_currentRoomHostId == m_client->selfUserId();
    const bool waiting = m_currentRoomState == QLatin1String("waiting") && !matchTransportInProgress();
    m_roomSizeBox->setVisible(m_roomResizable);
    for (QAbstractButton* button : m_roomSizeGroup->buttons())
    {
        const int seats = m_roomSizeGroup->id(button);
        if (seats == m_roomMaxPlayers)
            button->setChecked(true);
        // Fewer seats than players seated would leave someone without one.
        button->setEnabled(iAmHost && waiting && seats >= m_roomSeatedCount);
    }
    if (iAmHost && !waiting)
        m_roomSizeHint->setText(tr("Can't be changed during a match."));
    else if (iAmHost && m_roomSeatedCount > 2)
        m_roomSizeHint->setText(tr("Not fewer than the %1 players seated.").arg(m_roomSeatedCount));
    else
        m_roomSizeHint->clear();
    m_roomSizeHint->setVisible(!m_roomSizeHint->text().isEmpty());
}

void RollbackLobbyDialog::updateRoomNameControls()
{
    if (!m_roomNameBox)
        return;
    const bool iAmHost = m_client && m_currentRoomId != 0 && m_currentRoomHostId == m_client->selfUserId();
    m_roomNameBox->setVisible(m_roomRenamable);
    m_roomNameEdit->setEnabled(iAmHost);
    // What the host is typing stays; otherwise the room's name, or the one
    // just sent while the server has yet to answer.
    if (m_roomNameEdit->hasFocus() && m_roomNameEdit->isModified())
        return;
    const QString shown = m_roomNameResync->isActive() ? m_sentRoomName : m_currentRoomName;
    if (m_roomNameEdit->text() != shown)
    {
        m_roomNameEdit->setText(shown);
        m_roomNameEdit->setCursorPosition(0);
    }
}

void RollbackLobbyDialog::commitRoomName()
{
    if (!m_roomNameEdit)
        return;
    const bool iAmHost = m_client && m_currentRoomId != 0 && m_currentRoomHostId == m_client->selfUserId();
    const QString current = m_roomNameResync->isActive() ? m_sentRoomName : m_currentRoomName;
    // Trimmed as in Create Room; left empty, the room keeps its name.
    const QString name = m_roomNameEdit->text().trimmed();
    if (!iAmHost || !m_roomRenamable || name.isEmpty() || name == current)
    {
        m_roomNameEdit->setText(current);
        return;
    }
    m_sentRoomName = name;
    m_roomNameResync->start();
    m_roomNameEdit->setText(name);
    m_client->updateRoomName(name);
}

// ── Save data ─────────────────────────────────────────────────────────
//
// With the room's Save data option on, the host picks the save the next
// match starts from. It reaches every player in the pre-match manifest, and
// during the match the game saves to memory only (the core's save sandbox),
// so no player's own save files are read or changed. Rollbacks restore the
// saves with the rest of the state. Once every peer has confirmed the frames
// after a change, the engine publishes the new save; any player can write it
// to a file, and keep that file updated as the game saves.

void RollbackLobbyDialog::updateSaveDataControls()
{
    if (!m_saveDataRow || !m_saveDataCheck)
        return;

    const bool iAmHost = m_client && m_currentRoomId != 0 &&
        m_currentRoomHostId == m_client->selfUserId();
    const bool editable = m_currentRoomState == "waiting" && !matchTransportInProgress();
    const bool inRoom = m_currentRoomId != 0;

    // Game settings that need a blank save leave nothing to sync: the switch
    // shows off and can't be turned on, and shows the host's own choice again
    // once they don't (the room keeps it meanwhile). For anyone else, only
    // when the room's save is blank, as the host's client made it.
    const QStringList blankNeeded = inRoom ? blankSaveGameOptions() : QStringList();
    const bool syncLocked = !blankNeeded.isEmpty() && (iAmHost || !m_roomSaveDataEnabled || m_roomSaveDataKinds.isEmpty());
    {
        const QSignalBlocker blocker(m_saveDataCheck);
        m_saveDataCheck->setChecked(m_roomSaveDataEnabled && !syncLocked);
    }
    m_saveDataCheck->setEnabled(iAmHost && editable && !syncLocked);
    m_saveDataCheck->setToolTip(syncLocked
        ? tr("%1 needs a blank save, so there's no save data to sync. It comes back with other game settings.")
              .arg(gameOptionsTag(m_currentRoomMd5, m_roomGameOptions, m_roomGameOptionsPreset))
        : !iAmHost
        ? (m_roomSaveDataEnabled ? tr("Set by the host.")
                                 : tr("Matches in this room start from a blank save."))
        : !editable ? tr("Save data can't be changed during a match.")
                    : tr("Start the match from a save you pick.\n"
                         "Nobody's own save files are touched."));
    // Under the box in the room settings: why it's off.
    m_saveDataLockNote->setText(syncLocked
        ? tr("%1 needs a blank save").arg(gameOptionsTag(m_currentRoomMd5, m_roomGameOptions, m_roomGameOptionsPreset))
        : QString());
    m_saveDataLockNote->setVisible(syncLocked && m_roomHasSaveDataOption);
    refreshRoomSummary();

    const bool haveMatchSave = m_matchSave.has_value() && (m_matchSaveActive || m_matchSaveChanged || m_keepCopyEnabled);
    const bool showRow = (inRoom && m_roomSaveDataEnabled) || haveMatchSave;
    m_saveDataRow->setVisible(showRow);
    if (!showRow)
        return;

    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    auto ago = [nowMs](qint64 ms) {
        const qint64 seconds = std::max<qint64>(0, (nowMs - ms) / 1000);
        if (seconds < 60)
            return tr("%n s ago", nullptr, int(seconds));
        return tr("%n min ago", nullptr, int(seconds / 60));
    };

    // "The game saved" means in memory: say so until a file holds the change,
    // or it reads as if the progress were already safe on disk.
    const bool unsavedChange = m_matchSaveChanged && m_matchSave && m_keepCopyWrittenMs < m_matchSaveChangedMs;
    // It's the host's progress, so only the host's copy reads as a warning.
    const QString unsavedText = tr("in memory only: use Save As to keep it");
    const QString unsavedHtml = !iAmHost ? unsavedText
        : QStringLiteral("<span style='color:%1; font-weight:600;'>%2</span>").arg(LobbyTheme::tokens().warn.name(), unsavedText);

    // Game settings that need a blank save: the host's client starts the
    // match from one, whatever was picked. Anyone else says so only when the
    // room's save is blank, as the host's client then made it.
    const QStringList blankFor = m_roomSaveDataEnabled ? blankSaveGameOptions() : QStringList();
    const bool locked = !blankFor.isEmpty() && (iAmHost || m_roomSaveDataKinds.isEmpty());
    const QString settingsName = gameOptionsTag(m_currentRoomMd5, m_roomGameOptions, m_roomGameOptionsPreset);
    const QString lockedText = tr("%1 needs a blank save").arg(settingsName).toHtmlEscaped();

    QStringList parts;
    // The host's label is in the host's language; a blank save reads in ours.
    const QString label = m_roomSaveDataEnabled && m_roomSaveDataKinds.isEmpty() ? tr("Blank save")
        : m_roomSaveDataLabel.isEmpty() ? tr("the host's save") : m_roomSaveDataLabel;
    if (m_matchSaveActive)
    {
        parts << tr("<b>Save data:</b> %1").arg(label.toHtmlEscaped());
        parts << (m_matchSaveChanged ? tr("the game saved %1").arg(ago(m_matchSaveChangedMs))
                                     : tr("not changed yet"));
        if (unsavedChange)
            parts << unsavedHtml;
    }
    else if (m_matchSaveChanged && m_matchSave)
    {
        parts << tr("<b>Save data:</b> the last match changed the save");
        if (unsavedChange)
            parts << unsavedHtml;
        // What the next match starts from, as the pick says: only where the
        // last match left off and a kept file carry on, and the file only when
        // it holds that match: not one picked since.
        if (iAmHost && m_hostSaveChoice && m_roomSaveDataEnabled)
        {
            const bool carriesOn = m_hostSaveChoice->FromLastMatch ||
                (m_hostSaveChoice->KeepFileUpdated && m_keepCopyEnabled && m_keepCopyFromPick &&
                 m_keepCopyHolds && *m_keepCopyHolds == *m_matchSave);
            parts << (locked ? lockedText
                      : carriesOn ? tr("the next match continues from it")
                                  : tr("the next match starts from %1 again").arg(label.toHtmlEscaped()));
        }
    }
    else
    {
        parts << tr("<b>Starting save:</b> %1").arg(label.toHtmlEscaped());
        if (!m_roomSaveDataKinds.isEmpty())
            parts << QStringLiteral("%1 · %2").arg(m_roomSaveDataKinds.join(QStringLiteral(" + ")),
                                                   tr("%1 KB").arg((m_roomSaveDataBytes + 1023) / 1024));
        if (locked)
            parts << lockedText;
        else if (!iAmHost)
            parts << tr("picked by the host");
    }
    // A file picked before the first match: nothing's in it until the match starts.
    const bool keepArmed = m_keepCopyEnabled && !m_keepCopyFile.isEmpty() && !m_keepCopyHolds && !m_matchSaveActive;
    if (m_keepCopyEnabled && !m_keepCopyFile.isEmpty())
    {
        const QString name = QFileInfo(m_keepCopyFile).completeBaseName().toHtmlEscaped();
        if (m_matchSaveActive && !m_keepCopyThisMatch)
            parts << tr("%1 isn't updated: this match didn't start from it").arg(name);
        else if (keepArmed)
            parts << tr("kept in %1 from the start of the match").arg(name);
        else
            parts << (m_keepCopyWrittenMs > 0 && m_keepCopyOfMatch ? tr("kept in %1 (%2)").arg(name, ago(m_keepCopyWrittenMs))
                                                                   : tr("kept in %1").arg(name));
    }
    m_saveDataNote->setText(parts.join(QStringLiteral(" · ")));

    // The same buttons in the same places before, during and after a match:
    // what doesn't apply yet is greyed out and says why. Change... is the
    // host's alone.
    m_saveDataChangeBtn->setVisible(iAmHost && m_roomSaveDataEnabled);
    m_saveDataChangeBtn->setEnabled(editable && !locked);
    m_saveDataChangeBtn->setToolTip(!editable
        ? tr("The starting save can be changed between matches.")
        : !locked
        ? (m_saveDataChangeBtn->text().isEmpty() ? tr("Change...") : QString())
        : tr("Matches start from a blank save while %1 is on (%2).\nThe save you picked comes back when it's off.")
              .arg(settingsName, GameSettingsCatalog::forRom(m_currentRoomMd5).labels(blankFor).join(QStringLiteral(", "))));
    const bool canSaveAs = m_matchSave.has_value() && (m_matchSaveActive || m_matchSaveChanged);
    m_saveDataSaveAsBtn->setVisible(true);
    m_saveDataSaveAsBtn->setEnabled(canSaveAs);
    m_saveDataSaveAsBtn->setToolTip(canSaveAs ? (m_saveDataSaveAsBtn->text().isEmpty() ? tr("Save As...") : QString())
        : m_matchSave ? tr("Nothing to save yet: the last match didn't change the save.")
                      : tr("Saves the game's save data to a file on your PC, once a match has started."));
    m_saveDataKeepCheck->setVisible(true);
    {
        const QSignalBlocker blocker(m_saveDataKeepCheck);
        m_saveDataKeepCheck->setChecked(m_keepCopyEnabled);
    }
    m_saveDataKeepCheck->setToolTip(!m_keepCopyFile.isEmpty()
        ? tr("Rewrite %1 each time the game saves.").arg(QDir::toNativeSeparators(m_keepCopyFile))
        : m_matchSave ? tr("Pick a file, then rewrite it each time the game saves.")
                      : tr("Pick a file now. It's rewritten each time the game saves."));
}

bool RollbackLobbyDialog::pickStartingSave()
{
    // Nothing to pick while the game settings need a blank save.
    if (!blankSaveGameOptions().isEmpty())
        return false;
    const QString romFile = localRomPathForMd5(m_currentRoomMd5);
    // How this room's last match with save data ended, changed or not.
    std::optional<CoreNetplaySaveData> lastMatch;
    if (m_matchSave && !m_matchSaveActive)
        lastMatch = m_matchSave;

    StartingSaveDialog dialog(romFile, m_currentRoomMd5, m_currentRoomGame, m_hostSaveChoice, lastMatch,
                              roomDialogParent());
    dialog.setCoverPath(coverPathForMd5(m_currentRoomMd5));
    if (dialog.exec() != QDialog::Accepted)
        return false;
    // The room may have moved on while the dialog was open.
    if (m_currentRoomId == 0 || !m_client || m_currentRoomHostId != m_client->selfUserId() ||
        m_currentRoomState != "waiting")
        return false;

    m_hostSaveChoice = dialog.choice();
    // The last match has no part in a save picked after it.
    if (!m_hostSaveChoice->FromLastMatch)
        m_matchSaveFromPick = false;
    // The next room made for the game starts from the same pick, read again.
    // It has no last match, so picking that one leaves the earlier pick
    // remembered. Continue was a switch of its own before; it's dropped.
    QVariantMap remembered = { { QStringLiteral("SaveData"), true },
                               { QStringLiteral("SaveContinue"), QVariant() } };
    if (!m_hostSaveChoice->FromLastMatch)
    {
        remembered.insert(QStringLiteral("SaveSource"), m_hostSaveChoice->Source);
        remembered.insert(QStringLiteral("SaveFile"), m_hostSaveChoice->File);
        remembered.insert(QStringLiteral("SaveKeepFile"), m_hostSaveChoice->KeepFileUpdated);
    }
    rememberRoomChoices(remembered);
    // A kept netplay save is played on: the game's saves go back into it.
    if (m_hostSaveChoice->KeepFileUpdated)
    {
        m_keepCopyFile = m_hostSaveChoice->File;
        m_keepCopyEnabled = true;
        m_keepCopyFromPick = true;
        m_keepCopyHolds = m_hostSaveChoice->Data;
        m_keepCopyOfMatch = false;
    }
    else if (m_keepCopyFromPick && !m_hostSaveChoice->FromLastMatch)
    {
        // Another save was picked: its progress doesn't belong in that file.
        // (Picking where the last match left off carries on in the same file.)
        m_keepCopyFile.clear();
        m_keepCopyEnabled = false;
        m_keepCopyFromPick = false;
        m_keepCopyHolds.reset();
        m_keepCopyOfMatch = false;
    }
    updateSaveDataControls();
    return true;
}

CoreNetplaySaveData RollbackLobbyDialog::hostStartingSave(QString* label) const
{
    if (!m_hostSaveChoice || !blankSaveGameOptions().isEmpty())
    {
        if (label)
            *label = tr("Blank save");
        return {};
    }
    if (label)
        *label = m_hostSaveChoice->Label;
    return m_hostSaveChoice->Data;
}

void RollbackLobbyDialog::publishHostSaveChoice()
{
    if (!m_client || !m_hostSaveChoice)
        return;
    QString label;
    const CoreNetplaySaveData data = hostStartingSave(&label);
    m_client->updateRoomSaveData(true, label, netplaySaveKindLabels(data), int(data.TotalBytes()), netplaySaveHash(data));
    m_sentSaveDataLabel = label;
}

void RollbackLobbyDialog::syncHostSaveChoice()
{
    // The server takes save data changes only while the room waits; the next
    // ROOM_STATE that says so gets here again.
    const bool iAmHost = m_client && m_currentRoomId != 0 && m_currentRoomHostId == m_client->selfUserId();
    if (!iAmHost || m_currentRoomState != QLatin1String("waiting") || !m_roomSaveDataEnabled || !m_hostSaveChoice)
        return;
    // The name can change without the bytes: a match that didn't save, kept in
    // a new file. It's checked against the one sent, as the server may shorten it.
    QString label;
    if (netplaySaveHash(hostStartingSave(&label)) != m_roomSaveDataHash || label != m_sentSaveDataLabel)
        publishHostSaveChoice();
}

void RollbackLobbyDialog::beginMatchSave()
{
    // The manifest just applied staged the starting save (blank without one).
    m_matchSaveActive = m_roomSaveDataEnabled || !CoreGetNetplaySaveData().IsEmpty();
    if (!m_matchSaveActive)
    {
        updateSaveDataControls();
        return;
    }

    m_matchSave = CoreGetNetplaySaveData();
    m_matchSaveChanged = false;
    m_matchSaveChangedMs = 0;
    m_keepCopyWrittenMs = 0;
    m_keepCopyOfMatch = false;
    // Game settings that need a blank save start the match from one, not from
    // the pick. Read from the match itself: the room's settings may already be
    // the next match's when this client joins late.
    QStringList matchOptions;
    for (const CoreNetplayGameOption& option : CoreGetNetplayGameOptions().Options)
        matchOptions << QString::fromStdString(option.Id);
    m_matchSaveFromPick = GameSettingsCatalog::forRom(m_currentRoomMd5).blankSaveOptions(matchOptions).isEmpty();
    // A file picked before the first match holds nothing yet: it starts with
    // this match's save.
    if (m_keepCopyEnabled && !m_keepCopyFile.isEmpty() && !m_keepCopyHolds)
    {
        QString error;
        if (!writeMatchSave(m_keepCopyFile, &error))
        {
            m_keepCopyEnabled = false;
            appendChatSystemLine(CHANNEL_ROOM, tr("Couldn't update %1 (%2). Keep updated is off.")
                .arg(QDir::toNativeSeparators(m_keepCopyFile), error));
        }
    }
    // A kept file goes on from where it is only with a match that starts
    // there too.
    m_keepCopyThisMatch = m_keepCopyEnabled && !m_keepCopyFile.isEmpty() && m_keepCopyHolds &&
        *m_keepCopyHolds == *m_matchSave;
    m_keepCopyOfMatch = m_keepCopyOfMatch || m_keepCopyThisMatch;
    if (m_keepCopyEnabled && !m_keepCopyThisMatch)
        CoreAddCallbackMessage(CoreDebugMessageType::Info,
            "Save data: this match didn't start from the kept file's save, so it isn't written to it");
    if (!m_saveDataTimer)
    {
        m_saveDataTimer = new QTimer(this);
        m_saveDataTimer->setInterval(500);
        connect(m_saveDataTimer, &QTimer::timeout, this, &RollbackLobbyDialog::onSaveDataTick);
    }
    m_saveDataTimer->start();
    updateSaveDataControls();
}

void RollbackLobbyDialog::onSaveDataTick()
{
    CoreNetplaySaveData data;
    uint32_t generation = 0;
    if (CoreTakeConfirmedSaveData(data, generation))
    {
        m_matchSave = std::move(data);
        m_matchSaveChanged = true;
        m_matchSaveChangedMs = QDateTime::currentMSecsSinceEpoch();
        if (m_keepCopyEnabled && m_keepCopyThisMatch && !m_keepCopyFile.isEmpty())
        {
            QString error;
            if (!writeMatchSave(m_keepCopyFile, &error))
            {
                m_keepCopyEnabled = false;
                appendChatSystemLine(CHANNEL_ROOM, tr("Couldn't update %1 (%2). Keep updated is off.")
                    .arg(QDir::toNativeSeparators(m_keepCopyFile), error));
            }
        }
    }
    updateSaveDataControls();
}

void RollbackLobbyDialog::finishMatchSave()
{
    if (!m_matchSaveActive)
        return;
    onSaveDataTick();
    if (m_saveDataTimer)
        m_saveDataTimer->stop();
    m_matchSaveActive = false;
    // Nothing after this match may boot with its save by accident.
    CoreClearNetplaySaveData();

    const bool iAmHost = m_client && m_currentRoomId != 0 &&
        m_currentRoomHostId == m_client->selfUserId();
    const bool kept = m_keepCopyEnabled && m_keepCopyThisMatch && !m_keepCopyFile.isEmpty();
    if (m_matchSaveChanged && m_matchSave)
    {
        if (kept)
            appendChatSystemLine(CHANNEL_ROOM, tr("The game's save is kept in %1.")
                .arg(QDir::toNativeSeparators(m_keepCopyFile)));
        else
            appendChatSystemLine(CHANNEL_ROOM, tr("The game saved during this match. Use Save As to keep a copy."));
    }

    // Only two picks move on with the match: where the last match left off,
    // and a kept file this match wrote to. Every other pick starts the next
    // match from the same save again.
    if (iAmHost && m_hostSaveChoice && m_matchSave && m_roomSaveDataEnabled && m_hostSaveChoice->FromLastMatch)
    {
        m_hostSaveChoice->Data = *m_matchSave;
        // The room may already be waiting again (our game can close after
        // the server's ROOM_STATE says so); otherwise that ROOM_STATE syncs it.
        syncHostSaveChoice();
    }
    // And the file Keep updated wrote to, however it was chosen: picked with
    // its keep box, Save As, or the switch.
    m_keepCopyThisMatch = false;
    followKeptFile();
    updateSaveDataControls();
}

void RollbackLobbyDialog::followKeptFile()
{
    const bool iAmHost = m_client && m_currentRoomId != 0 && m_currentRoomHostId == m_client->selfUserId();
    // The file has to hold the save as the last match left it: one picked
    // before any match holds nothing yet, and one a later match didn't start
    // from was left behind. Where the last match left off already carries on.
    // Game settings that need a blank save now don't matter: the pick moves on
    // for when they're off (hostStartingSave).
    if (!iAmHost || !m_hostSaveChoice || !m_roomSaveDataEnabled || m_matchSaveActive ||
        m_hostSaveChoice->FromLastMatch ||
        !m_keepCopyEnabled || m_keepCopyFile.isEmpty() || !m_matchSave || !m_keepCopyHolds ||
        !(*m_keepCopyHolds == *m_matchSave))
        return;

    const bool sameFile = m_hostSaveChoice->Source == QLatin1String("file") &&
        QFileInfo(m_hostSaveChoice->File) == QFileInfo(m_keepCopyFile);
    // A match that didn't start from the pick doesn't replace it, unless Save
    // As put that match in the picked file itself.
    if (!m_matchSaveFromPick && !sameFile)
        return;
    const bool wasKept = sameFile && m_hostSaveChoice->KeepFileUpdated;
    m_hostSaveChoice->Data = *m_matchSave;
    if (!sameFile)
    {
        // Its name, as writeMatchSave put it in the file.
        m_hostSaveChoice->Label = QFileInfo(m_keepCopyFile).completeBaseName();
        m_hostSaveChoice->File = m_keepCopyFile;
        m_hostSaveChoice->Source = QStringLiteral("file");
    }
    m_hostSaveChoice->KeepFileUpdated = true;
    m_keepCopyFromPick = true;
    if (!wasKept)
    {
        // The next room made for the game goes on in the file too.
        rememberRoomChoices({ { QStringLiteral("SaveSource"), m_hostSaveChoice->Source },
                              { QStringLiteral("SaveFile"), m_hostSaveChoice->File },
                              { QStringLiteral("SaveKeepFile"), true } });
    }
    // The room may already be waiting again, or its next ROOM_STATE syncs it.
    syncHostSaveChoice();
}

void RollbackLobbyDialog::rememberKeepUpdated()
{
    const bool iAmHost = m_client && m_currentRoomId != 0 && m_currentRoomHostId == m_client->selfUserId();
    if (!iAmHost || !m_hostSaveChoice || m_hostSaveChoice->Source != QLatin1String("file") ||
        m_keepCopyFile.isEmpty() || QFileInfo(m_hostSaveChoice->File) != QFileInfo(m_keepCopyFile))
        return;
    m_hostSaveChoice->KeepFileUpdated = m_keepCopyEnabled;
    rememberRoomChoices({ { QStringLiteral("SaveKeepFile"), m_keepCopyEnabled } });
}

void RollbackLobbyDialog::saveMatchSaveAs()
{
    if (!m_matchSave)
        return;
    SaveNetplaySaveDialog dialog(m_currentRoomGame, m_keepCopyFile, m_keepCopyEnabled || m_keepCopyFile.isEmpty(),
                                 roomDialogParent());
    dialog.setCoverPath(coverPathForMd5(m_currentRoomMd5));
    if (dialog.exec() != QDialog::Accepted)
        return;

    const QString file = dialog.filePath();
    QString error;
    if (!writeMatchSave(file, &error))
    {
        QMessageBox::warning(roomDialogParent(), tr("Save Game Save"), tr("Couldn't save %1: %2")
            .arg(QDir::toNativeSeparators(file), error));
        return;
    }
    m_keepCopyFile = file;
    m_keepCopyFromPick = false;
    // Between matches too: the next match in this room then updates the file,
    // when it starts where this one left off.
    m_keepCopyEnabled = dialog.keepUpdated();
    if (m_matchSaveActive)
        m_keepCopyThisMatch = m_keepCopyEnabled;
    rememberKeepUpdated();
    // The host's next match starts from it, so it goes on being kept.
    followKeptFile();
    appendChatSystemLine(CHANNEL_ROOM, m_keepCopyEnabled
        ? tr("Saved to %1. It's kept updated while you play.").arg(QDir::toNativeSeparators(file))
        : tr("Saved to %1.").arg(QDir::toNativeSeparators(file)));
    updateSaveDataControls();
}

bool RollbackLobbyDialog::writeMatchSave(const QString& file, QString* error)
{
    if (!m_matchSave)
        return false;

    CoreNetplaySaveInfo info;
    info.Name = QFileInfo(file).completeBaseName().toStdString();
    info.GoodName = m_currentRoomGame.toStdString();
    info.RomMD5 = m_currentRoomMd5.toStdString();
    info.CreatedUnix = QDateTime::currentSecsSinceEpoch();
    for (const auto& seat : m_seats)
    {
        if (seat.userId != 0)
            info.Players.push_back(lobbyUserName(seat.userId).toStdString());
    }
    if (!CoreWriteNetplaySaveFile(file.toStdU32String(), *m_matchSave, info))
    {
        if (error)
            *error = QString::fromStdString(CoreGetError());
        return false;
    }
    m_keepCopyWrittenMs = QDateTime::currentMSecsSinceEpoch();
    // Every write goes to the file kept, or to the one Save As keeps next.
    m_keepCopyHolds = m_matchSave;
    m_keepCopyOfMatch = true;
    return true;
}

// ── Game options ──────────────────────────────────────────────────────
//
// The host turns on options the game options packs offer for the room's
// game (say, Vanilla CSS for Smash Remix), as one of the packs' presets or
// one by one. The server only keeps the list and the preset's name, for the
// room and the room list. At match start the host's client resolves them, and
// the manifest and replay carry their ids: every player, late joiner, live
// viewer and replay makes the patches from its own pack, so everyone needs it.
// In the room, everyone sees their own pack's labels, or the host's.

QStringList RollbackLobbyDialog::gameOptionLabels(const QString& romMd5,
                                                  const QList<LobbyClient::LobbyGameOption>& options) const
{
    QStringList labels;
    for (const auto& option : options)
    {
        const std::optional<CoreGameOptionInfo> own = ownGameOption(romMd5, option.id);
        labels << (own ? QString::fromStdString(own->Label) : GameSettingsCatalog::markedName(option.id, option.label));
    }
    return labels;
}

QString RollbackLobbyDialog::gameOptionsTip(const QString& romMd5,
                                            const QList<LobbyClient::LobbyGameOption>& options,
                                            const LobbyClient::LobbyGameOption& preset) const
{
    QStringList lines;
    // The preset first, with what it's for, then what it turns on.
    const QString presetName = gameOptionsPresetName(romMd5, options, preset);
    if (!presetName.isEmpty())
    {
        const GameSettingsCatalog catalog = GameSettingsCatalog::forRom(romMd5);
        const CoreGameOptionPresetInfo* own = !preset.id.isEmpty()
            ? catalog.presetAsPicked(preset.id, gameOptionIds(options), gameOptionLists(options))
            : catalog.presetFor(gameOptionIds(options), gameOptionLists(options));
        // An older host may advertise the same preset ID with a different stage list.
        if (own && !own->Description.empty() && GameSettingsCatalog::presetLists(*own) == gameOptionLists(options))
            lines << QStringLiteral("%1: %2").arg(presetName, QString::fromStdString(own->Description));
        else if (!own && SavedGameSettings::isPresetId(preset.id))
            lines << tr("%1: the host's own saved settings").arg(presetName);
        else
            lines << presetName;
    }
    const QList<LobbyClient::LobbyGameOption> shown = shownGameOptions(romMd5, options);
    if (presetName.isEmpty() && shown.size() > 1)
    {
        lines << tr("Custom game settings:");
    }
    for (const auto& option : shown)
    {
        const std::optional<CoreGameOptionInfo> own = ownGameOption(romMd5, option.id);
        QString line;
        // A stage list says its name and what's on it rather than what the
        // option is.
        const QString stages = stageListLine(romMd5, option);
        const QString listName = roomStageListName(romMd5, option);
        if (own && !stages.isEmpty() && !listName.isEmpty())
            line = tr("%1: %2 (%3)", "stage list option: list name (stages)").arg(QString::fromStdString(own->Label), listName, stages);
        else if (own && !stages.isEmpty())
            line = QStringLiteral("%1: %2").arg(QString::fromStdString(own->Label), stages);
        else if (own && !own->Description.empty())
            line = QStringLiteral("%1: %2").arg(QString::fromStdString(own->Label), QString::fromStdString(own->Description));
        else
            line = own ? QString::fromStdString(own->Label) : GameSettingsCatalog::markedName(option.id, option.label);
        lines << (lines.isEmpty() ? line : QStringLiteral("• ") + line);
    }
    return lines.join(QLatin1Char('\n'));
}

QString RollbackLobbyDialog::gameOptionsPresetName(const QString& romMd5,
                                                   const QList<LobbyClient::LobbyGameOption>& options,
                                                   const LobbyClient::LobbyGameOption& preset) const
{
    if (options.isEmpty())
        return QString();
    const GameSettingsCatalog catalog = GameSettingsCatalog::forRom(romMd5);
    if (!preset.id.isEmpty())
    {
        // A lobby's ruleset by the version the room has.
        const CoreGameOptionPresetInfo* own =
            catalog.presetAsPicked(preset.id, gameOptionIds(options), gameOptionLists(options));
        return own ? QString::fromStdString(own->Label) : GameSettingsCatalog::markedName(preset.id, preset.label);
    }
    const CoreGameOptionPresetInfo* own = catalog.presetFor(gameOptionIds(options), gameOptionLists(options));
    return own ? QString::fromStdString(own->Label) : QString();
}

BrowseGameSettings RollbackLobbyDialog::browseGameSettings(const LobbyClient::LobbyRoomSummary& room,
                                                           const GameSettingsCatalog& catalog) const
{
    using Kind = StatusTag::Kind;
    BrowseGameSettings result;
    if (!catalog.isSmashRemix())
    {
        const QString text = gameOptionsTag(room.romMd5, room.gameOptions, room.gameOptionsPreset);
        if (text.isEmpty())
            return result;
        result.tags.append({text, Kind::Accent, {}});
    }
    else
    {
        // Read the actual settings, including older option IDs and their lists.
        GameOptionLists lists = gameOptionLists(room.gameOptions);
        const QStringList ids = catalog.fromStored(gameOptionIds(room.gameOptions), &lists);
        const bool vanilla = ids.contains("vanilla-css");
        const bool japan = ids.contains("j-gameplay");
        const QString roster = vanilla ? tr("Vanilla") : tr("Remix");
        result.hasRoster = true;
        result.tags.append({roster, vanilla ? Kind::Gold : Kind::Red, QStringLiteral("roster")});
        if (japan)
            result.tags.append({tr("J version"), Kind::Japan, {}});

        // Only a Remix roster with the default Remix stage select leaves
        // the stages implied. Vanilla characters and stages get separate tags.
        const bool originalStages = ids.contains("vanilla-sss");
        const QString stageIcon = QStringLiteral("stage-badge");
        BrowseGameSettings::Tag stages{tr("Remix"), Kind::Red, stageIcon};
        if (ids.contains("stage-list"))
        {
            const QString list = catalog.stageListChoiceFor("stage-list", lists.value("stage-list"), {}).Id;
            if (list == "dream-land")
                stages = {tr("Dream Land"), Kind::Green, stageIcon};
            else if (list == "competitive")
                stages = {vanilla ? tr("Remix Comp") : tr("Competitive"), Kind::Blue, stageIcon};
            else if (list == "dream-land-variants")
                stages = {tr("DL variants"), Kind::Teal, stageIcon};
            else
                stages = {tr("Custom"), Kind::Purple, stageIcon};
        }
        else if (originalStages)
            stages = {tr("Vanilla"), Kind::Gold, stageIcon};
        if (ids.contains("stage-list") || originalStages || vanilla)
            result.tags.append(stages);
        result.tip = tr("%1 characters · %2 · %3 stages").arg(roster, japan ? tr("Japan") : tr("North America"), stages.text);
    }
    const QString details = gameOptionsTip(room.romMd5, room.gameOptions, room.gameOptionsPreset);
    if (!details.isEmpty())
        result.tip += (result.tip.isEmpty() ? QString() : QStringLiteral("\n")) + details;
    return result;
}

QString RollbackLobbyDialog::gameOptionsTag(const QString& romMd5,
                                            const QList<LobbyClient::LobbyGameOption>& options,
                                            const LobbyClient::LobbyGameOption& preset) const
{
    if (options.isEmpty())
        return QString();
    const QString presetName = gameOptionsPresetName(romMd5, options, preset);
    if (!presetName.isEmpty())
        return presetName;
    const QList<LobbyClient::LobbyGameOption> shown = shownGameOptions(romMd5, options);
    return shown.size() == 1 ? gameOptionLabels(romMd5, shown).value(0)
                             : tr("Custom (%1)", "game settings that aren't a preset, with how many options are on")
                                   .arg(shown.size());
}

void RollbackLobbyDialog::markModded(const LobbyClient::LobbyRoomSummary& room, BrowseGameSettings& settings)
{
    const bool patched = std::any_of(room.gameOptions.cbegin(), room.gameOptions.cend(),
        [](const LobbyClient::LobbyGameOption& option) { return CustomContent::isCustomOption(option.id); });
    if (!patched && room.customCodes.isEmpty())
        return;
    settings.modded = true;
    // The wrench stands for a custom pack's name, which is in the tip.
    if (patched && !settings.hasRoster)
        settings.tags.clear();
    const QString details = settings.tip;
    settings.tip = tr("The host uses codes or patches that don't come with RMG-K. You're asked before you join or watch.");
    if (!details.isEmpty())
        settings.tip += QLatin1Char('\n') + details;
}

QString RollbackLobbyDialog::gameOptionsNames(const QString& romMd5,
                                              const QList<LobbyClient::LobbyGameOption>& options,
                                              const LobbyClient::LobbyGameOption& preset) const
{
    const QString presetName = gameOptionsPresetName(romMd5, options, preset);
    return !presetName.isEmpty() ? presetName
                                 : gameOptionLabels(romMd5, shownGameOptions(romMd5, options)).join(QStringLiteral(", "));
}

int RollbackLobbyDialog::gameOptionsLimit() const
{
    return std::min(CoreGameOptionsMaxOptions, m_roomGameOptionsMax);
}

int RollbackLobbyDialog::seatedPlayers() const
{
    int players = 0;
    for (const auto& seat : m_seats)
        players += seat.userId != 0 ? 1 : 0;
    return players;
}

QStringList RollbackLobbyDialog::matchGameOptionIds(int players) const
{
    const QStringList on = gameOptionIds(m_roomGameOptions);
    if (on.isEmpty())
        return on;
    return GameSettingsCatalog::forRom(m_currentRoomMd5).matchOptions(on, m_roomGameOptionsPreset.id, players,
                                                                      gameOptionLists(m_roomGameOptions));
}

QStringList RollbackLobbyDialog::blankSaveGameOptions() const
{
    if (m_currentRoomId == 0 || m_roomGameOptions.isEmpty())
        return {};
    return GameSettingsCatalog::forRom(m_currentRoomMd5).blankSaveOptions(matchGameOptionIds(seatedPlayers()));
}

void RollbackLobbyDialog::updateGameOptionControls()
{
    if (!m_gameSettingsRow)
        return;
    // The line under the room's name leads with them.
    refreshRoomSummary();
    const bool iAmHost = m_client && m_currentRoomId != 0 && m_currentRoomHostId == m_client->selfUserId();
    const bool editable = iAmHost && m_currentRoomState == "waiting" && !matchTransportInProgress();

    // Shown when this client's packs have options for the room's game, or the
    // host turned some on. Quick match and older servers get none.
    const GameSettingsCatalog catalog = m_currentRoomId != 0 && m_roomGameOptionsOffered
        ? GameSettingsCatalog::forRom(m_currentRoomMd5) : GameSettingsCatalog();
    const bool shown = m_currentRoomId != 0 && m_roomGameOptionsOffered &&
        (!catalog.isEmpty() || !m_roomGameOptions.isEmpty());
    m_gameSettingsRow->setVisible(shown);
    if (!shown)
        return;

    const bool pending = editable && m_gameOptionsResync->isActive();
    const auto& options = pending ? m_sentGameOptions : m_roomGameOptions;
    const auto& preset = pending ? m_sentGameOptionsPreset : m_roomGameOptionsPreset;
    const QStringList on = gameOptionIds(options);
    const QString tag = gameOptionsTag(m_currentRoomMd5, options, preset);
    const int limit = gameOptionsLimit();
    QList<GameSettingsListItem> items;
    int current = 0;
    // The host's saved set the room is on, when it is one: by the room's
    // preset, else by its options (its name went as custom).
    std::optional<SavedGameSettings> hostSaved;
    // Likewise a lobby ruleset: its id and the name the room carries.
    QString rulesetId, rulesetName;
    if (editable && !catalog.isEmpty())
    {
        // Default, the presets, the host's saved sets, the host's own set,
        // then their last unsaved one.
        const QList<SavedGameSettings> saved = catalog.savedSets(m_currentRoomMd5);
        const QString hint = SavedGameSettings::isPresetId(preset.id)
            ? preset.id.mid(5) : QString();
        const GameSettingsChoice choice = catalog.choiceFor(on, gameOptionLists(options), saved, hint);
        items = catalog.listItems(saved, choice, catalog.lastUnsaved(saved), limit, &current);
        if (const SavedGameSettings* set = choice.Type == GameSettingsChoice::Kind::Saved
                ? GameSettingsCatalog::findSaved(saved, choice.Id) : nullptr)
            hostSaved = *set;
        if (const CoreGameOptionPresetInfo* info = choice.Type == GameSettingsChoice::Kind::Preset
                ? catalog.offeredPreset(choice.Id) : nullptr; info && info->Server)
        {
            rulesetId = choice.Id;
            rulesetName = roomGameOptionsPreset(*info).label;
        }
    }
    else
    {
        // Everyone else sees the room's choice, which only the host changes.
        items.append({ on.isEmpty() ? tr("Default") : tag, QString(), QString() });
    }
    // Rebuilt only when the choices change, so an open list stays open.
    if (m_gameSettingsCombo->setItems(m_currentRoomMd5, items))
        m_gameSettingsPick->stop();
    {
        // A pick about to go out keeps showing.
        const QSignalBlocker blocker(m_gameSettingsCombo);
        if (!m_gameSettingsPick->isActive())
            m_gameSettingsCombo->setCurrentIndex(current);
    }
    m_gameSettingsCombo->setEnabled(editable && !catalog.isEmpty());

    // What the choice does, then who decides.
    QString what = on.isEmpty() ? tr("The game plays unchanged.")
                                : gameOptionsTip(m_currentRoomMd5, options, preset);
    if (hostSaved && preset.id != hostSaved->presetId() && m_refusedSavedNames.contains(hostSaved->Name))
        what += QLatin1Char('\n') + tr("The lobby server didn't take the name \"%1\", so other players see "
                                       "these settings as custom.").arg(hostSaved->Name);
    else if (!rulesetId.isEmpty() && preset.id != rulesetId && m_refusedSavedNames.contains(rulesetName))
        what += QLatin1Char('\n') + tr("The lobby server didn't take the name \"%1\", so other players see "
                                       "these settings as custom.").arg(rulesetName);
    const QString who = !iAmHost ? tr("The host picks the game settings.")
                      : !editable ? tr("Game settings can't be changed during a match.")
                      : !on.isEmpty() ? tr("Every player's game is changed for the match, and so is its replay.")
                                      : QString();
    m_gameSettingsCombo->setToolTip(who.isEmpty() ? what : what + QLatin1Char('\n') + who);

    const bool canEdit = editable && !catalog.isEmpty();
    m_gameSettingsButton->setText(canEdit ? tr("Customize...") : tr("View..."));
    m_gameSettingsButton->setIconName(canEdit ? QStringLiteral("edit-line") : QStringLiteral("eye-line"));
    m_gameSettingsButton->setEnabled(!catalog.isEmpty() || !on.isEmpty());

    // A view that's open follows the room.
    if (m_gameSettingsDialog && !m_gameSettingsDialog->property("editable").toBool())
        m_gameSettingsDialog->showRoomOptions(m_roomGameOptions,
            gameOptionsPresetName(m_currentRoomMd5, m_roomGameOptions, m_roomGameOptionsPreset),
            roomPresetIsHostsSavedSet());
}

bool RollbackLobbyDialog::roomPresetIsHostsSavedSet() const
{
    return SavedGameSettings::isPresetId(m_roomGameOptionsPreset.id) &&
        !GameSettingsCatalog::forRom(m_currentRoomMd5).preset(m_roomGameOptionsPreset.id);
}

bool RollbackLobbyDialog::onGameSettingsPicked(int index)
{
    if (m_currentRoomId == 0 || !m_client || m_currentRoomHostId != m_client->selfUserId() ||
        m_currentRoomState != "waiting" || matchTransportInProgress())
        return false;
    const QString choice = m_gameSettingsCombo->itemData(index).toString();
    // "Custom (n)" is listed only while the room has it: nothing to change.
    if (choice == QLatin1String("custom"))
    {
        updateGameOptionControls();
        return true;
    }

    QStringList ids;
    QMap<QString, QString> lists;
    QString name = tr("Default");
    QString savedId;
    const GameSettingsCatalog catalog = GameSettingsCatalog::forRom(m_currentRoomMd5);
    if (choice.startsWith(QLatin1String("preset:")) || choice.startsWith(QLatin1String("saved:")))
    {
        const GameSettingsChoice picked = catalog.choiceFromData(choice, catalog.savedSets(m_currentRoomMd5), {});
        if (picked.Type == GameSettingsChoice::Kind::Default)
        {
            // Gone since the list was filled.
            updateGameOptionControls();
            return false;
        }
        ids = picked.Options;
        lists = picked.Lists;
        if (picked.Type == GameSettingsChoice::Kind::Preset)
        {
            name = QString::fromStdString(catalog.preset(picked.Id)->Label);
        }
        else
        {
            savedId = picked.Id;
            name = m_gameSettingsCombo->itemText(index);
        }
    }
    else if (choice == QLatin1String("unsaved"))
    {
        const GameSettingsChoice unsaved = catalog.lastUnsaved(catalog.savedSets(m_currentRoomMd5));
        if (unsaved.Type != GameSettingsChoice::Kind::Custom)
        {
            updateGameOptionControls();
            return false;
        }
        ids = unsaved.Options;
        lists = unsaved.Lists;
        name = m_gameSettingsCombo->itemText(index);
    }
    QString why;
    if (!publishGameOptions(ids, lists, &why, savedId))
    {
        updateGameOptionControls();
        QMessageBox box(QMessageBox::Warning, tr("Game Settings"), tr("Couldn't use %1.").arg(name), QMessageBox::Ok,
                        roomDialogParent());
        box.setInformativeText(why);
        box.exec();
        return false;
    }
    return true;
}

void RollbackLobbyDialog::openGameSettings()
{
    if (m_currentRoomId == 0 || !m_client || m_gameSettingsDialog)
        return;
    const bool editable = m_currentRoomHostId == m_client->selfUserId() && m_currentRoomState == "waiting" &&
        !matchTransportInProgress();
    GameSettingsCatalog catalog = GameSettingsCatalog::forRom(m_currentRoomMd5);
    // Without this client's pack there's nothing to pick from, only to look at.
    const bool canEdit = editable && !catalog.isEmpty();
    const int limit = gameOptionsLimit();
    // Customize commits the highlighted pick even inside the arrow-key debounce.
    // Seed the editor from that validated choice until ROOM_STATE catches up.
    if (canEdit && m_gameSettingsPick->isActive())
    {
        m_gameSettingsPick->stop();
        if (!onGameSettingsPicked(m_gameSettingsCombo->currentIndex()))
            return;
    }
    const bool pending = canEdit && m_gameOptionsResync->isActive();
    const auto& options = pending ? m_sentGameOptions : m_roomGameOptions;
    const auto& preset = pending ? m_sentGameOptionsPreset : m_roomGameOptionsPreset;
    auto* dialog = new GameSettingsDialog(m_currentRoomGame, std::move(catalog), gameOptionIds(options),
                                          gameOptionLists(options), canEdit, limit, roomDialogParent());
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setProperty("editable", canEdit);
    dialog->setRomPath(localRomPathForMd5(m_currentRoomMd5));
    if (canEdit)
        dialog->setListsUnavailable(stageListsUnavailable());
    if (limit < CoreGameOptionsMaxOptions)
        dialog->setLimitNote(tr("This lobby server takes at most %1.").arg(limit));
    if (!canEdit)
        dialog->showRoomOptions(options,
            gameOptionsPresetName(m_currentRoomMd5, options, preset),
            roomPresetIsHostsSavedSet());
    // The host saves and manages their sets; anyone else can save the room's
    // set into their own, to host with it later.
    dialog->enableSavedSets(m_currentRoomMd5, SavedGameSettings::isPresetId(preset.id)
        ? preset.id.mid(5) : QString());
    connect(dialog, &GameSettingsDialog::savedSetsChanged, this, &RollbackLobbyDialog::onSavedGameSettingsChanged);
    dialog->setApplyCheck([this](const QStringList& ids, const QMap<QString, QString>& lists, QString& error) {
        // The room may have moved on while the view was open.
        if (m_currentRoomId == 0 || !m_client || m_currentRoomHostId != m_client->selfUserId() ||
            m_currentRoomState != "waiting")
        {
            error = tr("Game settings can't be changed now.");
            return false;
        }
        return publishGameOptions(ids, lists, &error);
    });
    // Window-modal without a nested event loop: the room keeps going while it's
    // open, and a read-only view follows it (updateGameOptionControls).
    m_gameSettingsDialog = dialog;
    connect(dialog, &QDialog::finished, this, [this]() {
        m_gameSettingsDialog = nullptr;
        updateGameOptionControls();
    });
    dialog->open();
}

bool RollbackLobbyDialog::checkGameOptionsOnRom(const QString& romMd5, const QStringList& ids,
                                                const QMap<QString, QString>& lists, QString* error) const
{
    if (ids.isEmpty())
        return true;
    std::vector<std::string> stdIds;
    for (const QString& id : ids)
        stdIds.push_back(id.toStdString());
    std::map<std::string, std::string> stdLists;
    for (auto it = lists.cbegin(); it != lists.cend(); ++it)
        stdLists[it.key().toStdString()] = it.value().toStdString();
    CoreNetplayGameOptions resolved;
    if (!CoreResolveGameOptions(localRomPathForMd5(romMd5).toStdU32String(), romMd5.toStdString(), stdIds, stdLists,
                                resolved))
    {
        if (error)
            *error = QString::fromStdString(CoreGetError());
        return false;
    }
    return true;
}

QMap<QString, QString> RollbackLobbyDialog::roomGameOptionLists() const
{
    return gameOptionLists(m_roomGameOptions);
}

QString RollbackLobbyDialog::stageListsUnavailable() const
{
    return m_roomGameOptionParams ? QString()
                                  : tr("This lobby server can't carry a stage list. It needs an update first.");
}

bool RollbackLobbyDialog::publishGameOptions(const QStringList& ids, const QMap<QString, QString>& lists, QString* error,
                                             const QString& savedHint, bool remember)
{
    const GameSettingsCatalog catalog = GameSettingsCatalog::forRom(m_currentRoomMd5);
    const QStringList ordered = catalog.ordered(ids);
    const QMap<QString, QString> orderedLists = catalog.listsFor(ordered, lists);
    const QList<LobbyClient::LobbyGameOption> codes = hostCodeEntries(ordered.size());
    if (ordered.size() > gameOptionsLimit())
    {
        if (error)
            *error = tr("This lobby server takes at most %1 game options.").arg(gameOptionsLimit());
        return false;
    }
    // An older server would drop the list, and the match couldn't start.
    const bool needsList = std::any_of(ordered.begin(), ordered.end(), [&](const QString& id) { return catalog.takesList(id); });
    if (needsList && !m_roomGameOptionParams)
    {
        if (error)
            *error = stageListsUnavailable();
        return false;
    }

    // Checked against the ROM now, so a ROM the pack doesn't fit (or a set the
    // pack's rules don't allow) says so before anyone joins expecting it; the
    // match start checks again.
    if (!checkGameOptionsOnRom(m_currentRoomMd5, ordered, orderedLists, error))
        return false;
    // The preset they make up: a pack's or the lobby's, else a saved set of
    // the host's by its own name (once the server refused that name, none:
    // custom).
    const QList<SavedGameSettings> saved = catalog.savedSets(m_currentRoomMd5);
    const GameSettingsChoice choice = catalog.choiceFor(ordered, orderedLists, saved, savedHint);
    const CoreGameOptionPresetInfo* ruleset =
        choice.Type == GameSettingsChoice::Kind::Preset ? catalog.offeredPreset(choice.Id) : nullptr;
    if (ruleset && !ruleset->Server)
        ruleset = nullptr;

    QList<LobbyClient::LobbyGameOption> list;
    QMap<QString, QString> savedListNames;
    for (const QString& id : ordered)
    {
        LobbyClient::LobbyGameOption option = roomGameOption(*catalog.option(id));
        // A stage list goes as its code: everyone sees it, and the host's
        // client makes the patches from it when the match starts. With it its
        // name, when it has one: a preset list's English label, a lobby
        // ruleset's own list by the ruleset's, or the host's name for a saved
        // list (the one the room has first, unless the server refused that
        // name).
        option.param = orderedLists.value(id);
        if (!option.param.isEmpty())
        {
            const QList<SavedStageList> savedLists = catalog.savedStageLists(id);
            QString hint;
            for (const auto& roomOption : std::as_const(m_roomGameOptions))
            {
                if (roomOption.id == id && SavedGameSettings::isPresetId(roomOption.paramPresetId))
                    hint = roomOption.paramPresetId.mid(5);
            }
            const StageListChoice listChoice = catalog.stageListChoiceFor(id, option.param, savedLists, hint);
            CoreStageListInfo info;
            const bool known = catalog.stageList(id, info);
            const CoreStageListPreset* preset = listChoice.Type == StageListChoice::Kind::Preset && known
                ? info.preset(listChoice.Id.toStdString()) : nullptr;
            const QString name = catalog.stageListName(id, listChoice, savedLists);
            const auto rulesetList = ruleset ? ruleset->Lists.find(id.toStdString()) : std::map<std::string, std::string>::const_iterator();
            // By the ruleset's id, unless that's a preset list's (which
            // other clients would name the list by).
            const bool fromRuleset = ruleset && rulesetList != ruleset->Lists.end() &&
                QString::fromStdString(rulesetList->second) == option.param && known && !info.preset(ruleset->Id) &&
                !m_refusedSavedNames.contains(roomLabel(ruleset->EnglishLabel));
            if (preset)
            {
                option.paramPresetId = listChoice.presetId();
                option.paramPresetLabel = roomLabel(preset->EnglishLabel);
            }
            else if (fromRuleset)
            {
                // The lobby's moderation filter may refuse it, like a saved
                // list's name (onGameOptionsResyncTimeout).
                option.paramPresetId = QString::fromStdString(ruleset->Id);
                option.paramPresetLabel = roomLabel(ruleset->EnglishLabel);
                savedListNames.insert(id, option.paramPresetLabel);
            }
            else if (listChoice.Type == StageListChoice::Kind::Saved && !m_refusedSavedNames.contains(name))
            {
                option.paramPresetId = listChoice.presetId();
                option.paramPresetLabel = name;
                savedListNames.insert(id, name);
            }
        }
        list.append(option);
    }

    LobbyClient::LobbyGameOption presetEntry;
    if (choice.Type == GameSettingsChoice::Kind::Preset)
    {
        // A lobby ruleset's name the lobby's own filter refused goes as
        // custom, like a saved set's.
        presetEntry = roomGameOptionsPreset(*catalog.preset(choice.Id));
        if (ruleset && m_refusedSavedNames.contains(presetEntry.label))
            presetEntry = {};
    }
    else if (choice.Type == GameSettingsChoice::Kind::Saved)
    {
        const SavedGameSettings* set = GameSettingsCatalog::findSaved(saved, choice.Id);
        if (!m_refusedSavedNames.contains(set->Name))
            presetEntry = { set->presetId(), set->Name };
    }
    if (remember && choice.Type != GameSettingsChoice::Kind::Custom)
        rememberRoomChoices(choice.settingsValues());
    // Not what the room already has: that may be another host's.
    else if (remember && (ordered != catalog.ordered(gameOptionIds(m_roomGameOptions)) ||
                          orderedLists != gameOptionLists(m_roomGameOptions)))
        catalog.storeLastUnsaved(choice);
    // Compare with the most recent send, including a quick change back to
    // the current room settings while another preset is still in flight.
    const bool pending = m_gameOptionsResync->isActive();
    if (list == (pending ? m_sentGameOptions : m_roomGameOptions) &&
        presetEntry == (pending ? m_sentGameOptionsPreset : m_roomGameOptionsPreset) &&
        gameOptionIds(codes) == (pending ? m_sentCustomCodes : gameOptionIds(m_roomCustomCodes)))
    {
        updateGameOptionControls();
        return true;
    }
    m_client->updateRoomGameOptions(list + codes, presetEntry);
    m_sentCustomCodes = gameOptionIds(codes);
    m_sentGameOptions = list;
    m_sentGameOptionsPreset = presetEntry;
    m_sentSavedListNames = savedListNames;
    // Keep the host's choice until the matching ROOM_STATE. A server can
    // refuse a change silently, so fall back to its settings on timeout.
    m_gameOptionsResync->start();
    // The line under the room's name shows the pick on its way.
    refreshRoomSummary();
    return true;
}

void RollbackLobbyDialog::onGameOptionsResyncTimeout()
{
    // A saved set's name is the one thing in a change the server may refuse
    // that this client can't check first (its moderation filter): once the
    // room didn't take it, the same options go again without it.
    // The same goes for a saved stage list's name, and a lobby ruleset's
    // (its operator's filter may not let its own name through); when the
    // change carried several, all go without (the server refuses a change
    // whole).
    const LobbyClient::LobbyGameOption sent = m_sentGameOptionsPreset;
    const QMap<QString, QString> sentLists = m_sentSavedListNames;
    m_sentGameOptionsPreset = {};
    m_sentSavedListNames.clear();
    // The same goes for the custom codes' names.
    const bool codesRefused = !m_sentCustomCodes.isEmpty() && gameOptionIds(m_roomCustomCodes) != m_sentCustomCodes;
    m_sentCustomCodes.clear();
    const bool iAmHost = m_client && m_currentRoomId != 0 && m_currentRoomHostId == m_client->selfUserId();
    const CoreGameOptionPresetInfo* sentPreset =
        sent.id.isEmpty() ? nullptr : GameSettingsCatalog::forRom(m_currentRoomMd5).preset(sent.id);
    const bool named = SavedGameSettings::isPresetId(sent.id) || (sentPreset && sentPreset->Server);
    const bool presetRefused = named && m_roomGameOptionsPreset.id != sent.id;
    bool listRefused = false;
    for (auto it = sentLists.cbegin(); it != sentLists.cend(); ++it)
    {
        bool kept = false;
        for (const auto& option : std::as_const(m_roomGameOptions))
            kept = kept || (option.id == it.key() && option.paramPresetLabel == it.value());
        listRefused = listRefused || !kept;
    }
    if (iAmHost && m_currentRoomState == "waiting" && (presetRefused || listRefused || codesRefused))
    {
        if (codesRefused && m_hostCodeNamesRefused)
        {
            m_hostCodesRefused = true;
            appendChatSystemLine(CHANNEL_ROOM, tr("The lobby server didn't take your custom GameShark codes, so "
                                                  "they're off in this room."),
                                 QStringLiteral("error-warning-line"), Role::Warn);
        }
        m_hostCodeNamesRefused = m_hostCodeNamesRefused || codesRefused;
        if (named)
            m_refusedSavedNames.insert(sent.label);
        for (const QString& name : sentLists)
            m_refusedSavedNames.insert(name);
        if (publishGameOptions(gameOptionIds(m_sentGameOptions), gameOptionLists(m_sentGameOptions), nullptr,
                               SavedGameSettings::isPresetId(sent.id) ? sent.id.mid(5) : QString(), false))
            return;
    }
    updateGameOptionControls();
    // Codes changed while the last list was on its way.
    syncHostCodes();
}

void RollbackLobbyDialog::readHostCodes()
{
    const QString romFile = localRomPathForMd5(m_currentRoomMd5);
    std::vector<CoreCheat> cheats;
    QList<CustomContent::Code> codes;
    if (!romFile.isEmpty() && CoreGetEnabledNetplayCheats(romFile.toStdU32String(), cheats))
        codes = CustomContent::customCodes(romFile, cheats);
    const auto same = [](const CustomContent::Code& a, const CustomContent::Code& b) {
        return a.Key == b.Key && a.Name == b.Name;
    };
    if (m_hostCodesMd5 != m_currentRoomMd5 ||
        !std::equal(codes.cbegin(), codes.cend(), m_hostCodes.cbegin(), m_hostCodes.cend(), same))
    {
        m_hostCodeNamesRefused = false;
        m_hostCodesRefused = false;
        m_hostCodesNoPlaceTold = false;
    }
    m_hostCodes = codes;
    m_hostCodesMd5 = m_currentRoomMd5;
}

QList<LobbyClient::LobbyGameOption> RollbackLobbyDialog::hostCodeEntries(qsizetype gameOptions) const
{
    if (!m_roomGameOptionsOffered || m_hostCodesRefused)
        return {};
    return CustomContent::codeEntries(m_hostCodes, gameOptionsLimit() - int(gameOptions), m_hostCodeNamesRefused);
}

void RollbackLobbyDialog::syncHostCodes()
{
    if (!m_client || m_currentRoomId == 0 || m_currentRoomHostId != m_client->selfUserId() ||
        m_currentRoomState != "waiting" || !m_roomGameOptionsOffered || matchTransportInProgress())
        return;
    // The last change is still on its way.
    if (m_gameOptionsResync->isActive())
        return;
    const QList<LobbyClient::LobbyGameOption> entries = hostCodeEntries(m_roomGameOptions.size());
    if (!m_hostCodes.isEmpty() && entries.isEmpty() && !m_hostCodesRefused && !m_hostCodesNoPlaceTold)
    {
        m_hostCodesNoPlaceTold = true;
        appendChatSystemLine(CHANNEL_ROOM, tr("The room has as many game options on as it can hold, so your custom "
                                              "GameShark codes are off. Turn an option off to use them."),
                             QStringLiteral("error-warning-line"), Role::Warn);
    }
    if (gameOptionIds(entries) == gameOptionIds(m_roomCustomCodes))
        return;
    if (!publishGameOptions(gameOptionIds(m_roomGameOptions), gameOptionLists(m_roomGameOptions), nullptr,
                            SavedGameSettings::isPresetId(m_roomGameOptionsPreset.id) ? m_roomGameOptionsPreset.id.mid(5)
                                                                                      : QString(), false))
        m_hostCodesRefused = true;
}

void RollbackLobbyDialog::cheatsChanged()
{
    if (!m_client || m_currentRoomId == 0 || m_currentRoomHostId != m_client->selfUserId())
        return;
    readHostCodes();
    syncHostCodes();
}

QList<CustomContent::Item> RollbackLobbyDialog::listedContent(quint64 roomId) const
{
    if (roomId == m_currentRoomId)
        return CustomContent::customItems(m_currentRoomMd5, localRomPathForMd5(m_currentRoomMd5), m_roomGameOptions,
                                          m_roomGameOptionsPreset.id, m_roomCustomCodes);
    const LobbyClient::LobbyRoomSummary room = m_client->rooms().value(roomId);
    return CustomContent::customItems(room.romMd5, romPathForMatch(room), room.gameOptions,
                                      room.gameOptionsPreset.id, room.customCodes);
}

QList<CustomContent::Item> RollbackLobbyDialog::contentToAccept(quint64 roomId) const
{
    QList<CustomContent::Item> items = listedContent(roomId);
    // With another list, the host may send something else too.
    const SentContent sent = m_sentContent.value(roomId);
    if (sent.listed == items)
    {
        // "N more codes" gives way to their names.
        const bool codes = std::any_of(sent.items.cbegin(), sent.items.cend(), [](const CustomContent::Item& item) {
            return !item.Patch;
        });
        if (codes)
            items.removeIf([](const CustomContent::Item& item) { return item.More > 0; });
        items += sent.items;
    }
    const QSet<QString> accepted = m_acceptedContent.value(roomId);
    const bool all = std::all_of(items.cbegin(), items.cend(), [&accepted](const CustomContent::Item& item) {
        return accepted.contains(item.Key);
    });
    return all ? QList<CustomContent::Item>() : items;
}

bool RollbackLobbyDialog::askAboutContent(ContentUse use, quint64 roomId, const std::optional<QString>& password)
{
    const QList<CustomContent::Item> items = contentToAccept(roomId);
    if (items.isEmpty())
        return false;
    if (m_contentRequest.dialog && (m_contentRequest.use != use || m_contentRequest.roomId != roomId))
        closeContentRequest();
    m_contentRequest.use = use;
    m_contentRequest.roomId = roomId;
    m_contentRequest.password = password;
    showContentRequest(items);
    return true;
}

void RollbackLobbyDialog::showContentRequest(QList<CustomContent::Item> items)
{
    if (m_contentRequest.dialog && m_contentRequest.items == items)
        return;
    m_contentRequest.items = items;

    const bool inRoom = m_contentRequest.use == ContentUse::InRoom;
    const LobbyClient::LobbyRoomSummary room = m_client->rooms().value(m_contentRequest.roomId);
    const QString md5 = inRoom ? m_currentRoomMd5 : room.romMd5;
    CustomContent::measurePatches(md5, inRoom ? localRomPathForMd5(md5) : romPathForMatch(room), items);

    CustomContentDialog* dialog = m_contentRequest.dialog;
    if (!dialog)
    {
        dialog = new CustomContentDialog(inRoom ? roomDialogParent() : this);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        m_contentRequest.dialog = dialog;
        connect(dialog, &QDialog::finished, this, [this](int result) {
            m_contentRequest.dialog = nullptr;
            onContentAnswered(result == QDialog::Accepted);
        });
    }
    dialog->setContent(room.name, inRoom ? m_currentRoomGame : room.romName,
                       inRoom ? m_currentRoomHostName : room.hostName, items);
    // Window-modal without a nested event loop: the room keeps going.
    if (!dialog->isVisible())
        dialog->open();
}

void RollbackLobbyDialog::closeContentRequest()
{
    if (!m_contentRequest.dialog)
        return;
    m_contentRequest.dialog->disconnect(this);
    m_contentRequest.dialog->close();
    m_contentRequest = ContentRequest{};
}

void RollbackLobbyDialog::refreshContentRequest()
{
    if (!m_contentRequest.dialog)
        return;
    const ContentUse use = m_contentRequest.use;
    const quint64 roomId = m_contentRequest.roomId;
    bool open = m_client->state() == LobbyClient::ConnectionState::Connected;
    if (use == ContentUse::InRoom)
    {
        open = open && m_currentRoomId == roomId && m_currentRoomHostId != m_client->selfUserId();
    }
    else
    {
        const auto room = m_client->rooms().constFind(roomId);
        const bool there = room != m_client->rooms().constEnd() &&
            (use == ContentUse::Join || (room->broadcasting && room->matchId != 0));
        if (open && !there)
            appendChatSystemLine(CHANNEL_LOBBY, use == ContentUse::Join ? tr("The room closed.")
                                                                        : tr("That live replay just ended."));
        // A room this PC is alone in is left for the new one.
        open = open && there && (use != ContentUse::Join || m_currentRoomId == 0 ||
                                 (m_currentRoomId != roomId && aloneInRoom()));
    }
    if (!open)
    {
        closeContentRequest();
        return;
    }
    const QList<CustomContent::Item> items = contentToAccept(roomId);
    if (!items.isEmpty())
    {
        showContentRequest(items);
        return;
    }
    // Turned off again: nothing left to ask, so the join or watch goes on.
    const std::optional<QString> password = m_contentRequest.password;
    closeContentRequest();
    continueAfterContent(use, roomId, password);
}

void RollbackLobbyDialog::continueAfterContent(ContentUse use, quint64 roomId, const std::optional<QString>& password)
{
    if (use == ContentUse::InRoom)
        return;
    QTimer::singleShot(0, this, [this, use, roomId, password]() {
        if (use == ContentUse::Join)
            tryJoinRoom(roomId, password);
        else
            requestWatch(roomId, use == ContentUse::WatchInWindow);
    });
}

void RollbackLobbyDialog::onContentAnswered(bool accepted)
{
    const ContentRequest request = m_contentRequest;
    m_contentRequest = ContentRequest{};
    if (accepted)
    {
        QSet<QString>& keys = m_acceptedContent[request.roomId];
        for (const CustomContent::Item& item : request.items)
            keys.insert(item.Key);
        if (request.roomId == m_currentRoomId)
            m_client->setAcceptedContent(keys);
        continueAfterContent(request.use, request.roomId, request.password);
    }
    else if (request.use == ContentUse::InRoom && request.roomId == m_currentRoomId)
    {
        onLeaveRoomClicked();
    }
    else
    {
        // Another room's question may have replaced this room's.
        askAboutRoomContent();
    }
}

void RollbackLobbyDialog::askAboutRoomContent()
{
    // During a match the list can't change; what the host changes after it
    // counts for the next one.
    if (m_currentRoomId == 0 || m_currentRoomHostId == m_client->selfUserId() ||
        m_emulationActive || m_awaitingEmulationStart)
    {
        refreshContentRequest();
        return;
    }
    if (!askAboutContent(ContentUse::InRoom, m_currentRoomId))
        refreshContentRequest();
}

void RollbackLobbyDialog::noteSentContent(quint64 roomId, const QString& romMd5, const QString& romFile,
                                          const QByteArray& manifest)
{
    std::vector<CoreCheat> cheats;
    CoreNetplayGameOptions gameOptions;
    if (!LobbyClient::readManifestContent(manifest, cheats, gameOptions))
        return;
    const QList<CustomContent::Item> listed = listedContent(roomId);
    QSet<QString> known;
    for (const CustomContent::Item& item : listed)
        known.insert(item.Key);
    m_sentContent[roomId] = { listed, CustomContent::sentItems(romMd5, romFile, cheats, gameOptions, known) };
}

void RollbackLobbyDialog::onSavedGameSettingsChanged()
{
    updateGameOptionControls();
    // The room has one of the host's saved sets by its name: it hears the new
    // name, or that its options are custom now (replaced or deleted). What's
    // remembered for the next room still names the set (gone: Default).
    // A saved stage list the room has (or now matches) does the same.
    const bool iAmHost = m_client && m_currentRoomId != 0 && m_currentRoomHostId == m_client->selfUserId();
    const bool pending = iAmHost && m_gameOptionsResync->isActive();
    const auto& options = pending ? m_sentGameOptions : m_roomGameOptions;
    const auto& preset = pending ? m_sentGameOptionsPreset : m_roomGameOptionsPreset;
    // The room's custom set was saved: that's the named choice now.
    if (iAmHost && preset.id.isEmpty() && !options.isEmpty())
    {
        const GameSettingsCatalog catalog = GameSettingsCatalog::forRom(m_currentRoomMd5);
        const GameSettingsChoice choice = catalog.choiceFor(gameOptionIds(options), gameOptionLists(options),
                                                            catalog.savedSets(m_currentRoomMd5));
        if (choice.Type == GameSettingsChoice::Kind::Saved)
            rememberRoomChoices(choice.settingsValues());
    }
    const bool hasList = !gameOptionLists(options).isEmpty();
    if (iAmHost && m_currentRoomState == "waiting" && !matchTransportInProgress() && !options.isEmpty() &&
        (SavedGameSettings::isPresetId(preset.id) || hasList))
        publishGameOptions(gameOptionIds(options), gameOptionLists(options), nullptr,
                           SavedGameSettings::isPresetId(preset.id) ? preset.id.mid(5) : QString(), false);
}

void RollbackLobbyDialog::onGameRulesetsChanged()
{
    CoreSetGameOptionRulesets(m_client->gameRulesets().toStdString());
    // Rooms named by a ruleset, in the list and the room (its line under the
    // name, and the start button's reasons).
    onRoomListChanged();
    updateGameOptionControls();
    if (m_currentRoomId != 0)
        refreshStartButton();
    if (m_gameSettingsDialog)
        m_gameSettingsDialog->refreshPresets();
    if (m_createRoomDialog)
        m_createRoomDialog->refreshGameSettings();
}

void RollbackLobbyDialog::refreshStartButton()
{
    if (!m_startBtn)
        return;

    const quint64 selfId = m_client ? m_client->selfUserId() : 0;
    const bool iAmHost = (m_client && m_currentRoomHostId == selfId);
    const bool waiting = (m_currentRoomState == "waiting");
    const bool inGame = (m_currentRoomState == "in_game");
    const bool playing = m_emulationActive || m_awaitingEmulationStart;

    // Seats may be sparse — two players in P1 and P3 is a legitimate 3-port
    // match with P2 empty, so this counts occupants without requiring them to
    // run contiguously from P1. The core sizes the GekkoNet session by the
    // highest occupied seat and feeds empty ports zeroed input.
    int seated = 0;
    bool otherPcSeated = false;
    QList<quint64> seatedPeerIds;
    for (const auto& s : m_seats)
    {
        if (s.userId == 0)
            continue;
        ++seated;
        otherPcSeated = otherPcSeated || s.peerId != selfId;
        seatedPeerIds.append(s.peerId);
    }

    // With nobody on another PC there are no paths to measure. Players on this
    // PC are enough for a match; one player alone is only allowed when whoever
    // joins later can be added to the running match.
    const bool alone = seated >= 1 && !otherPcSeated && m_canStartAlone;
    const bool enoughPlayers = otherPcSeated || seated >= 2 || alone;
    bool pingsReady = !otherPcSeated;
    if (m_client && otherPcSeated)
        m_client->worstRoomPingMs(seatedPeerIds, &pingsReady);
    // Every player's client must take the save, or the match can't start.
    QStringList needSaveData;
    if (m_roomSaveDataEnabled)
    {
        for (const auto& s : m_seats)
        {
            if (s.userId != 0 && !m_saveDataCapableUsers.contains(s.userId))
                needSaveData << lobbyUserName(s.userId);
        }
    }
    // Likewise the game options: their game has to be changed the same way,
    // and clients from before presets take only so many.
    QStringList needGameOptions;
    QStringList needMoreGameOptions;
    int fewestGameOptions = CoreGameOptionsMaxOptions;
    // The room's list, where custom codes take places too, or what the match
    // has on, if that's more: the room's preset can add options for the
    // players seated (Teams at 4), which aren't in the list.
    const int listed = int(m_roomCustomCodes.size() + m_roomGameOptions.size());
    const int gameOptionCount = iAmHost ? std::max(listed, int(matchGameOptionIds(seated).size())) : listed;
    const QString gameOptionNames = m_roomGameOptions.isEmpty() ? tr("custom codes")
        : gameOptionsNames(m_currentRoomMd5, m_roomGameOptions, m_roomGameOptionsPreset);
    if (gameOptionCount > 0)
    {
        for (const auto& s : m_seats)
        {
            if (s.userId == 0)
                continue;
            const auto max = m_gameOptionsUserMax.constFind(s.userId);
            if (max == m_gameOptionsUserMax.constEnd())
            {
                needGameOptions << lobbyUserName(s.userId);
            }
            else if (*max < gameOptionCount)
            {
                needMoreGameOptions << lobbyUserName(s.userId);
                fewestGameOptions = std::min(fewestGameOptions, *max);
            }
        }
    }
    const bool canStart      = iAmHost && waiting && enoughPlayers && pingsReady && needSaveData.isEmpty() &&
                               needGameOptions.isEmpty() && needMoreGameOptions.isEmpty();

    m_startBtn->setEnabled(canStart);
    m_startBtn->setText(alone && seated == 1 ? tr("Start alone") : tr("Start Game"));
    m_startBtn->setVisible(iAmHost && waiting);
    refreshRoomWatchButton();
    m_startBtn->setToolTip(
        !iAmHost         ? tr("Only the host can start the game.")
        : !waiting       ? tr("Already in a match.")
        : !needSaveData.isEmpty() ? tr("This room uses save data, which %1 can't play with yet. "
                                       "They need a newer RMG-K, or turn off Sync save data.")
                                       .arg(needSaveData.join(QStringLiteral(", ")))
        : !needGameOptions.isEmpty() ? tr("This room uses %1, which %2 can't play with yet. "
                                          "They need a newer RMG-K, or turn %1 off.")
                                          .arg(gameOptionNames, needGameOptions.join(QStringLiteral(", ")))
        : !needMoreGameOptions.isEmpty() ? tr("This room has %1 game options on, but %2 can play with at most %3. "
                                              "They need a newer RMG-K, or turn some off.")
                                              .arg(QString::number(gameOptionCount),
                                                   needMoreGameOptions.join(QStringLiteral(", ")),
                                                   QString::number(fewestGameOptions))
        : !enoughPlayers ? (seated == 1 && m_roomHasLateJoinOption && !m_roomLateJoinEnabled
                              ? tr("Need at least 2 players to start. To start alone, turn on Allow joins after start.")
                              : tr("Need at least 2 players to start."))
        : !pingsReady    ? tr("Measuring every player-to-player path…")
        : alone          ? tr("You can add anyone who joins the room.")
                         : QString());

    // Waiting to join a live game still leaves the room. Once playing, Drop
    // ends local play without also sending a leave-room request.
    const bool live = inLiveMatch();
    m_leaveBtn->setVisible(!live);
    m_dropBtn->setVisible(live);
    m_backToGameBtn->setVisible(live);
    const QString dropTip = iAmHost ? tr("Stop the match for everyone in the room.")
                                    : tr("Drop out of the match. Other players keep playing.");
    m_dropBtn->setToolTip(dropTip);
    m_ticketDrop->setToolTip(dropTip);
    // Lag stats stay up after the match, for a look back at what happened.
    m_lagStatsBtn->setVisible(live || (m_currentRoomId != 0 && m_lagStatsRoomId == m_currentRoomId));
    labelLeaveRoomButton(m_leaveBtn, iAmHost && m_currentRoomId != 0, inGame);
    labelLeaveRoomButton(m_ticketLeave, iAmHost && m_currentRoomId != 0, inGame);
    auto* close = m_roomWindow->closeButton();
    close->setVisible(!live);
    close->setToolTip(m_leaveBtn->text());
    close->setAccessibleName(m_leaveBtn->text());

    const Tokens& t = LobbyTheme::tokens();
    const auto showWhy = [&](const QString& icon, const QColor& ink, const QColor& fill,
                             const QString& title, const QString& detail) {
        m_whySpinner->setVisible(icon.isEmpty());
        m_whyBadge->setVisible(!icon.isEmpty());
        if (!icon.isEmpty())
            m_whyBadge->setIconAndColors(icon, ink, fill);
        else
            m_whySpinner->setColors(fill, ink);
        m_whyTitle->setText(title);
        m_whyTitle->show();
        // The title alone shows only while it's cut off (ElidedLabel); with a detail, always.
        m_whyTitle->setToolTip(detail.isEmpty() ? QString() : title + QStringLiteral("\n") + detail);
    };

    const auto clearWhy = [this]() {
        m_whySpinner->hide();
        m_whyBadge->hide();
        m_whyTitle->hide();
        m_whyTitle->setText(QString());
        m_whyTitle->setToolTip(QString());
    };

    if (inGame)
    {
        // Someone the host can add comes first; one on another build can only
        // wait for the next match.
        quint64 waitingUser = 0;
        quint64 otherBuildUser = 0;
        for (const auto& s : m_seats)
        {
            if (s.userId == 0 || !m_outOfMatchUsers.contains(s.userId) || !m_lateJoinCapableUsers.contains(s.userId))
                continue;
            if (!lateJoinOtherBuild(s.userId, s.peerId))
            {
                waitingUser = s.userId;
                break;
            }
            if (otherBuildUser == 0)
                otherBuildUser = s.userId;
        }
        const bool selfWaiting = m_outOfMatchUsers.contains(selfId);
        if (selfWaiting && m_roomLateJoin && selfOtherBuildThanHost())
            showWhy(QStringLiteral("error-warning-line"), t.warn, t.warnTint, tr("You'll play in the next match"),
                    tr("You're on a different RMG-K version from the host, so you can't join the game that's running."));
        else if (selfWaiting && m_roomLateJoin)
            showWhy(QString(), t.warn, t.warnTint, tr("A match is in progress"),
                    tr("The host can add you to the game. It starts on its own when they do."));
        else if (iAmHost && playing && waitingUser != 0 && m_roomLateJoin)
            showWhy(QStringLiteral("user-add-line"), t.warn, t.warnTint,
                    tr("%1 is waiting to join").arg(lobbyUserName(waitingUser)), QString());
        else if (iAmHost && playing && otherBuildUser != 0 && m_roomLateJoin)
            showWhy(QStringLiteral("error-warning-line"), t.warn, t.warnTint,
                    tr("%1 can't join this game").arg(lobbyUserName(otherBuildUser)),
                    tr("They're on a different RMG-K version. They can play in the next match."));
        else if (playing)
            clearWhy();
        else
            showWhy(QStringLiteral("gamepad-line"), t.accentInk, t.accentTint, tr("A match is in progress"),
                    tr("It's playing without you. You'll be back here when it ends."));
    }
    else if (m_currentRoomState == "starting")
    {
        showWhy(QString(), t.warn, t.warnTint, tr("Starting…"), QString());
    }
    else if (iAmHost && waiting)
    {
        if (!needSaveData.isEmpty())
        {
            showWhy(QStringLiteral("error-warning-line"), t.warn, t.warnTint,
                    tr("%1 can't play with save data").arg(needSaveData.join(QStringLiteral(", "))),
                    tr("They need a newer RMG-K, or turn off Sync save data."));
        }
        else if (!needGameOptions.isEmpty())
        {
            showWhy(QStringLiteral("error-warning-line"), t.warn, t.warnTint,
                    tr("%1 can't play with %2").arg(needGameOptions.join(QStringLiteral(", ")), gameOptionNames),
                    tr("They need a newer RMG-K, or turn %1 off.").arg(gameOptionNames));
        }
        else if (!needMoreGameOptions.isEmpty())
        {
            showWhy(QStringLiteral("error-warning-line"), t.warn, t.warnTint,
                    tr("%1 can't play with %2 game options").arg(needMoreGameOptions.join(QStringLiteral(", ")),
                                                                 QString::number(gameOptionCount)),
                    tr("They can play with at most %1. They need a newer RMG-K, or turn some off.").arg(fewestGameOptions));
        }
        else if (!enoughPlayers)
        {
            showWhy(QStringLiteral("time-line"), t.muted, t.tint, tr("Waiting for players"), QString());
        }
        else if (!pingsReady)
        {
            QString slowest;
            for (const auto& s : m_seats)
            {
                if (s.userId != 0 && s.peerId != selfId && m_client->measuredPingMs(s.peerId) < 0)
                {
                    slowest = s.username;
                    break;
                }
            }
            showWhy(QString(), t.warn, t.warnTint,
                    slowest.isEmpty() ? tr("Measuring connections") : tr("Waiting for %1's connection").arg(slowest), QString());
        }
        else
            clearWhy();
    }
    else
    {
        showWhy(QStringLiteral("time-line"), t.muted, t.tint, tr("Waiting for the match to start"),
                tr("It launches by itself when it does."));
    }

    refreshMatchBanner();
}

void RollbackLobbyDialog::refreshMatchBanner()
{
    if (!m_matchBanner)
        return;

    refreshPlayBar();
    // In the lobby the app header has the match's status; a room in a window
    // of its own shows it over its seats.
    const bool inGame = m_currentRoomId != 0 && m_currentRoomState == QLatin1String("in_game");
    const bool shown = inGame && m_roomWindow->isPoppedOut();
    m_matchBanner->setVisible(shown);
    if (!shown)
        return;

    const Tokens& t = LobbyTheme::tokens();
    m_matchBanner->setBorderColor(LobbyTheme::mix(t.accent, t.line, 0.7));
    m_matchBanner->setFillTint(t.accentTint);
    m_matchLed->setColor(t.accentInk);

    // Its whole line shows as a tooltip only while it's cut off (ElidedLabel).
    const MatchStatus status = matchStatus();
    m_matchTitle->setText(status.title);
    m_matchSub->setText(status.sub);
    m_matchClock->setVisible(!status.clock.isEmpty());
    m_matchClock->setText(status.clock);
}

RollbackLobbyDialog::MatchStatus RollbackLobbyDialog::matchStatus() const
{
    MatchStatus status;
    status.playing = m_emulationActive || m_awaitingEmulationStart;
    if (status.playing)
    {
        status.title = tr("Match live").toUpper();
        status.sub = m_emulationActive ? tr("Your game is running in the game window.")
                                       : tr("Starting…");
    }
    else
    {
        // Outside the match there's no game on this PC to time. The words are
        // the action bar's own, so the two never tell different stories.
        const bool selfWaiting = m_client && m_outOfMatchUsers.contains(m_client->selfUserId());
        status.title = tr("Match in progress").toUpper();
        status.sub = selfWaiting && m_roomLateJoin && selfOtherBuildThanHost()
            ? tr("You're on a different RMG-K version from the host, so you can't join the game that's running.")
            : selfWaiting && m_roomLateJoin
            ? tr("The host can add you to the game. It starts on its own when they do.")
            : tr("It's playing without you. You'll be back here when it ends.");
    }
    if (m_emulationActive && m_matchClockStartMs > 0)
        status.clock = formatMatchDuration(m_matchClockStartMs);
    return status;
}

void RollbackLobbyDialog::onDropGameClicked()
{
    if (!inLiveMatch())
        return;

    // No local "you dropped" line — the server announces the drop as a chat from
    // this player (see broadcastMatchPeerLeft) and echoes it back to us, so every
    // seat (including ours) shows the same "<name>: I dropped from the game." line.
    emit closeMatchRequested();
    if (m_currentMatchId != 0)
        m_client->reportMatchFinished(m_currentMatchId);
}

void RollbackLobbyDialog::onLeaveRoomClicked()
{
    if (m_emulationActive || m_awaitingEmulationStart)
    {
        emit closeMatchRequested();
        if (m_currentMatchId != 0)
            m_client->reportMatchFinished(m_currentMatchId);
    }
    m_client->leaveRoom();
}

void RollbackLobbyDialog::notifyEmulationStarted()
{
    m_localGameOpen = true;
    if (!m_awaitingEmulationStart) return;
    m_awaitingEmulationStart = false;
    m_emulationActive = true;
    m_matchClockStartMs = QDateTime::currentMSecsSinceEpoch();
    updateRollbackSettingControls();
    refreshStartButton();
    emit gameWindowRequested();

    if (m_currentMatchId == 0) return;

    {
        char buf[128];
        std::snprintf(buf, sizeof(buf), "Lobby→notifyEmulationStarted matchId=%llu",
            (unsigned long long)m_currentMatchId);
        CoreAddCallbackMessage(CoreDebugMessageType::Info, buf);
    }
    if (!m_matchWatchTimer)
    {
        m_matchWatchTimer = new QTimer(this);
        m_matchWatchTimer->setInterval(kMatchWatchMs);
        connect(m_matchWatchTimer, &QTimer::timeout, this, &RollbackLobbyDialog::onMatchWatchTick);
    }
    m_matchWatchEpoch = -1;
    m_matchWatchSeenSlots.clear();
    m_matchWatchDroppedSlots.clear();
    m_matchWatchTimer->start();
    refreshAdmitButtons();
    if (m_lateJoin.role == LateJoinRole::Joiner)
        return;
    // Tells the lobby when this PC's controllers are played, if it closes
    // matches nobody plays. A joiner starts once it's in the game.
    startIdleReports(m_currentMatchId);
    m_client->reportMatchConnected(m_currentMatchId, 0);
    appendChatSystemLine(CHANNEL_ROOM, tr("Match started — playing now."));
}

void RollbackLobbyDialog::notifyEmulationFinished()
{
    m_localGameOpen = false;
    // A watch that waited for this game to close can start, once the window
    // has finished putting the game away.
    if (m_pendingSpectate.matchId != 0)
        QTimer::singleShot(0, this, &RollbackLobbyDialog::startPendingSpectate);
    // Always close out a broadcast if one is running, even on paths that fall
    // through the early-return below (it flushes the tail + sends BROADCAST_END).
    stopBroadcast();

    const bool ownedMatchTransport = m_client && m_client->matchTransportActive();
    if (!m_emulationActive && !m_awaitingEmulationStart && !ownedMatchTransport)
    {
        if (std::exchange(m_clearSettingsOnClose, false))
            clearMatchSettings();
        return;
    }
    m_clearSettingsOnClose = false;
    const quint64 matchId = m_currentMatchId;
    m_emulationActive = false;
    m_awaitingEmulationStart = false;
    stopMatchWatch();
    stopIdleReports();
    endLiveRollbackSettings();
    clearMatchSettings();
    if (m_client)
        m_client->setMatchTransportActive(false);
    updateRecordingControls();

    {
        char buf[128];
        std::snprintf(buf, sizeof(buf), "Lobby→notifyEmulationFinished matchId=%llu",
            (unsigned long long)matchId);
        CoreAddCallbackMessage(CoreDebugMessageType::Info, buf);
    }
    if (matchId != 0)
        m_client->reportMatchFinished(matchId);
    m_currentMatchId = 0;
    emit liveReplayViewerCountCleared();
    // A hand-off can't outlive our game. A joiner's game starts at launch;
    // before that, the game that closed is the one it replaces.
    if (m_lateJoin.role != LateJoinRole::None &&
        (m_lateJoin.role != LateJoinRole::Joiner || m_lateJoin.launched))
        abortLateJoin(QStringLiteral("game_closed"), true);
    refreshAdmitButtons();
    askAboutRoomContent();
    // The room may have gone back to waiting before the game was closed.
    refreshRosterAdd();
    // Queued: joining can open a message box, and the main window is still
    // putting the game away.
    QTimer::singleShot(0, this, &RollbackLobbyDialog::finishRoomSwitch);

    // A disconnect prompt suppressed during play becomes safe once the game no
    // longer owns ICE. Offer reconnection now without ever stealing focus from
    // active emulation.
    if (m_client && isVisible() && !m_connectPromptOpen &&
        (m_client->state() == LobbyClient::ConnectionState::Disconnected ||
         m_client->state() == LobbyClient::ConnectionState::Failed))
    {
        QTimer::singleShot(0, this, [this]() {
            if (!isVisible() || m_connectPromptOpen || matchTransportInProgress() ||
                m_client->state() == LobbyClient::ConnectionState::Connected)
                return;
            const QString message = m_connectPromptMessage;
            m_connectPromptMessage.clear();
            promptForUsername(message);
        });
    }

}

// A game that has lost its match plays on alone, and while it runs it holds
// on to the lobby: the player can't reconnect, or be added back. End it once
// that has happened:
//  - Off the lobby, the server has dropped us from the match, and the other
//    players stop sending us input, so the game stands still. (When the lobby
//    itself restarts, everyone keeps playing.)
//  - Every other player has gone, after GekkoNet's long silence timeout,
//    without the lobby saying so. The host can play on and add players.
// Also tells who the match is waiting for, and who was dropped.
void RollbackLobbyDialog::onMatchWatchTick()
{
    if (!m_emulationActive)
    {
        stopMatchWatch();
        return;
    }
    if (m_lateJoin.role != LateJoinRole::None)
    {
        setMatchNotice(QString());
        return;
    }

    RollbackLagStats stats;
    rmgk_gekko::lag_stats(stats);
    if (!stats.valid || !stats.active || stats.peers.empty())
        return;

    // Peers start out unconnected in every session, including the one a late
    // join moves the match to.
    const int epoch = rmgk_gekko::session_epoch();
    if (epoch != m_matchWatchEpoch)
    {
        m_matchWatchEpoch = epoch;
        m_matchWatchSeenSlots.clear();
        m_matchWatchDroppedSlots.clear();
    }
    bool anyConnected = false;
    for (const auto& peer : stats.peers)
    {
        if (!peer.connected)
            continue;
        anyConnected = true;
        m_matchWatchSeenSlots.insert(peer.slot);
    }
    const bool everyoneGone = !anyConnected && !m_matchWatchSeenSlots.isEmpty();

    constexpr int kOfflineDroppedStallMs = 10000;
    const bool lobbyUp = m_client && m_client->state() == LobbyClient::ConnectionState::Connected;
    const bool iAmHost = m_client && m_currentRoomHostId == m_client->selfUserId();
    setMatchNotice(waitingNotice(stats, lobbyUp));

    // Nothing came from them for GekkoNet's whole timeout. The lobby doesn't
    // know about it, so there was no notice yet.
    for (const auto& peer : stats.peers)
    {
        const bool inRoster = std::any_of(m_matchRoster.cbegin(), m_matchRoster.cend(),
            [&peer](const MatchSeat& seat) { return seat.slot == peer.slot; });
        if (peer.connected || !inRoster || !m_matchWatchSeenSlots.contains(peer.slot) ||
            m_matchWatchDroppedSlots.contains(peer.slot))
            continue;
        m_matchWatchDroppedSlots.insert(peer.slot);
        const QString who = matchPlayerName(peer.slot, peer.userId);
        appendChatSystemLine(CHANNEL_ROOM,
            tr("%1 (P%2) dropped (%3) — controller %2 will go idle.").arg(who).arg(peer.slot).arg(tr("no connection")));
        emit overlayMessage(tr("%1 lost the connection to the match").arg(who));
        CoreMatchReportPlayerLost(rmgk_gekko::session_epoch(), peer.slot, who.toStdString());
    }

    if (lobbyUp && !(everyoneGone && !iAmHost))
        return;
    if (!lobbyUp && !everyoneGone && stats.stalledMs < kOfflineDroppedStallMs)
        return;

    {
        char buf[128];
        std::snprintf(buf, sizeof(buf), "Lobby→match watch: closing the game lobby=%d everyone_gone=%d stalled_ms=%d",
            int(lobbyUp), int(everyoneGone), stats.stalledMs);
        CoreAddCallbackMessage(CoreDebugMessageType::Info, buf);
    }
    stopMatchWatch();
    if (lobbyUp)
    {
        appendChatSystemLine(CHANNEL_ROOM,
            tr("Lost the connection to every other player, so your game was closed. The host can add you back."));
        if (m_currentMatchId != 0)
            m_client->reportMatchFinished(m_currentMatchId);
    }
    else
    {
        // Shown by the reconnect prompt once the game has closed.
        m_connectPromptMessage =
            tr("You were dropped from the match when the connection to the lobby was lost. "
               "Reconnect and the host can add you back.");
    }
    emit closeMatchRequested();
}

void RollbackLobbyDialog::stopMatchWatch()
{
    if (m_matchWatchTimer)
        m_matchWatchTimer->stop();
    setMatchNotice(QString());
}

void RollbackLobbyDialog::setMatchNotice(const QString& text)
{
    if (text.isEmpty() && m_matchNotice.isEmpty())
        return;
    if (text.isEmpty() != m_matchNotice.isEmpty())
        m_matchWatchTimer->setInterval(text.isEmpty() ? kMatchWatchMs : kMatchWatchNoticeMs);
    m_matchNotice = text;
    emit matchNoticeChanged(text);
}

QString RollbackLobbyDialog::waitingNotice(const RollbackLagStats& stats, bool lobbyUp) const
{
    if (stats.stalledMs < RollbackLagStats::NoticeStallMs)
        return QString();

    const auto peer = std::find_if(stats.peers.begin(), stats.peers.end(),
        [&stats](const RollbackLagPeer& p) { return p.slot == stats.stalledOnSlot; });
    const QString waiting = peer != stats.peers.end()
        ? tr("Waiting for %1…").arg(matchPlayerName(peer->slot, peer->userId))
        : tr("Waiting for the other players…");
    if (!lobbyUp)
        return waiting + '\n' + tr("Check your internet connection.");
    // A player who still answers is only behind, or waiting too.
    if (stats.stalledDropMs < 0)
        return waiting;
    return waiting + '\n' + tr("Dropping them from the match in %1s").arg((stats.stalledDropMs + 999) / 1000);
}

void RollbackLobbyDialog::onMatchPeerLeft(quint64 matchId, quint64 userId, int slot, const QString& reason)
{
    // A late notice from an earlier match must not drop whoever holds that
    // slot in this one. Members waiting to join hear about every drop in the
    // room; only the match we play in, or are being added to, matters. A
    // joiner has no current match until it launches.
    const quint64 ourMatchId = m_currentMatchId != 0 ? m_currentMatchId : m_lateJoin.matchId;
    if (matchId == 0 || matchId != ourMatchId)
        return;

    // A player leaving mid hand-off is left out of the new session.
    if (m_lateJoin.role != LateJoinRole::None)
    {
        m_lateJoin.left.insert(userId);
        m_lateJoin.awaitingCut.remove(userId);
    }

    // The lobby's seat may already have moved past this game's in a port
    // swap; where this game has them is what counts here.
    const auto rosterIt = m_matchRoster.constFind(userId);
    const quint64 departedPeer = rosterIt != m_matchRoster.constEnd() ? rosterIt->peerId : 0;
    if (rosterIt != m_matchRoster.constEnd() && rosterIt->slot >= 1)
        slot = rosterIt->slot;
    m_matchRoster.remove(userId);

    // Lobby matches leave player drops to this notice (GekkoNet's own silence
    // timeout is only a 30 s fallback): tell the rollback engine to substitute
    // idle input for them. Every seat gets the same notice, so all peers drop
    // the same player. The request is queued and applied on the emulation
    // thread at the next frame. By PC when it's known, which means the same
    // player in every session a late join or port swap moves the match to.
    if (departedPeer != 0 && departedPeer != (m_client ? m_client->selfUserId() : 0))
        rmgk_gekko::request_disconnect_peer(departedPeer);
    else if (slot > 0)
        rmgk_gekko::request_disconnect_player(slot);

    // The port is empty now. The replay's header has already been written, so
    // the replay and its live viewers learn it from a port change record.
    if (slot >= 1 && slot <= 4)
    {
        n02::recordingQueuePortChange(slot, recording_player_names[slot - 1], false);
        CoreMatchReportPlayerLeft(rmgk_gekko::session_epoch(), slot, recording_player_names[slot - 1]);
        recording_player_names[slot - 1][0] = '\0';
        emit portLabelsChanged();
    }

    // The lobby closing the room for sitting idle takes everyone out of the
    // match at once; the room's closing (ROOM_LEFT "idle") says why, so a
    // "dropped (idle)" line about the host would only confuse.
    if (reason == QLatin1String("idle"))
        return;
    // onMatchWatchTick has already said so.
    if (m_matchWatchDroppedSlots.contains(slot))
        return;

    QString who = QString::number(userId);
    if (m_client)
    {
        const auto& users = m_client->users();
        const auto it = users.find(userId);
        if (it != users.end() && !it->username.isEmpty())
            who = it->username;
    }
    const QString suffix = reason.isEmpty() ? QString(tr("left")) : reason;
    const QString line = slot > 0
        ? QString(tr("%1 (P%2) dropped (%3) — controller %2 will go idle."))
              .arg(who).arg(slot).arg(suffix)
        : QString(tr("%1 dropped (%2).")).arg(who, suffix);
    appendChatSystemLine(CHANNEL_ROOM, line);
}

void RollbackLobbyDialog::onStartGameClicked()
{
    // Codes ticked since the room was told: the players are asked first.
    if (m_currentRoomHostId == m_client->selfUserId() && m_roomGameOptionsOffered)
    {
        readHostCodes();
        syncHostCodes();
        const QList<LobbyClient::LobbyGameOption> entries = hostCodeEntries(m_roomGameOptions.size());
        if (!entries.isEmpty() && gameOptionIds(entries) != gameOptionIds(m_roomCustomCodes))
        {
            appendChatSystemLine(CHANNEL_ROOM, tr("The other players are being asked about your custom codes. "
                                                  "Start again in a moment."), QStringLiteral("time-line"));
            return;
        }
    }
    // TODO: server-side ROOM_START handler not yet implemented; this currently
    // sends the request but won't do anything until we wire MATCH_BEGIN.
    m_client->startRoom();
}

void RollbackLobbyDialog::onPingProbeTick()
{
    if (!m_client || m_client->state() != LobbyClient::ConnectionState::Connected)
        return;

    const quint64 selfId = m_client->selfUserId();

    // Seated peers refresh every tick — Start gating and the Auto frame delay
    // hang off these measurements.
    if (m_currentRoomId != 0)
    {
        for (const auto& s : m_seats)
        {
            if (s.userId == 0 || s.peerId == selfId)
                continue;
            m_client->requestPingProbe(s.peerId);
        }
    }

    // Everyone outside the room shows the region estimate until the moment
    // of agreement: a challenge, or a join to a room with a ping limit, lets
    // the two PCs measure each other (LobbyClient's ping checks). The old
    // slow round-robin had the whole lobby trading probe traffic continuously
    // to populate values nobody looked at.
}

// Back to what the seat is known to have: its ping, or its connection attempt.
void RollbackLobbyDialog::refreshSeatLink(quint64 userId)
{
    for (auto& s : m_seats)
    {
        if (s.peerId != userId || !s.row)
            continue;
        const bool isSelf = m_client && userId == m_client->selfUserId();
        const int pingMs = m_client ? m_client->measuredPingMs(userId) : -1;
        if (isSelf)
            s.row->setLinkLocal();
        else if (pingMs >= 0)
            s.row->setLinkPing(pingMs);
        else
            s.row->setLinkConnecting(s.iceAttempt, s.iceMaxAttempts);
    }
}

void RollbackLobbyDialog::setSeatLinkStatus(quint64 userId, const QString& text, Role role)
{
    for (auto& s : m_seats)
    {
        if (s.peerId == userId && s.row)
            s.row->setLinkStatus(text, role);
    }
}

void RollbackLobbyDialog::onIcePeerConnectionChanged(quint64 userId, bool connected, bool failed)
{
    if (!m_client || userId == m_client->selfUserId())
        return;

    // Keep connection progress visible until the first RTT replaces it, but
    // do not leave a peer looking busy after ICE has exhausted every pair.
    // Failure supersedes a cached RTT because that old measurement no longer
    // represents a usable direct connection.
    if (failed)
        setSeatLinkStatus(userId, QCoreApplication::translate("RollbackLobbyDialog", "connection failed"), Role::Bad);
    // Once ICE connects, probe immediately rather than waiting up to three
    // seconds for the periodic refresh timer.
    else if (m_client->measuredPingMs(userId) < 0)
        refreshSeatLink(userId);
    if (connected)
        m_client->requestPingProbe(userId);
}

void RollbackLobbyDialog::onIcePeerConnectionAttemptChanged(
    quint64 userId, int attempt, int maxAttempts)
{
    if (!m_client || userId == m_client->selfUserId())
        return;
    for (auto& seat : m_seats)
    {
        if (seat.peerId != userId)
            continue;
        seat.iceMaxAttempts = std::max(1, maxAttempts);
        seat.iceAttempt = std::clamp(attempt, 1, seat.iceMaxAttempts);
        // A fresh ICE generation invalidates the usefulness of any cached ping
        // until this new path connects and is measured.
        if (seat.row)
            seat.row->setLinkConnecting(seat.iceAttempt, seat.iceMaxAttempts);
    }
}

void RollbackLobbyDialog::onRoomPingMeasurementsChanged()
{
    // Only the host receives non-host path reports. They complete the matrix
    // required to enable Start, and what Auto would pick for each player, but
    // no longer affect anyone's local delay.
    refreshStartButton();
    refreshDelaySuggestions();
}

void RollbackLobbyDialog::onPingProbeRetrying(quint64 userId, int attempt, int maxAttempts)
{
    // Retry progress is first-contact feedback. Once a seat has a number the
    // number *is* the display — a routine re-check that needs a second burst
    // (typical right after a match, while the peer reclaims their socket)
    // shouldn't churn it through amber every time.
    if (m_client && m_client->measuredPingMs(userId) >= 0)
        return;
    setSeatLinkStatus(userId,
        QCoreApplication::translate("RollbackLobbyDialog", "retrying %2/%3…").arg(attempt).arg(maxAttempts),
        Role::Warn);
}

void RollbackLobbyDialog::onPingProbeSoftFailed(quint64 userId)
{
    // Clear any retry text; with no status the seat renders the cached
    // measurement. The client escalates to onPingProbeFailed if the next
    // series also dies, so a real outage still surfaces within two cycles.
    refreshSeatLink(userId);
}

void RollbackLobbyDialog::onPingProbeFailed(quint64 userId)
{
    setSeatLinkStatus(userId, QCoreApplication::translate("RollbackLobbyDialog", "unreachable"), Role::Bad);

    // Only announce for a seated player, and only once per room visit — the
    // seat itself carries the ongoing state, and Start stays disabled anyway.
    // Without this the host just sees a Start button that never lights up.
    bool seated = false;
    for (const auto& s : m_seats)
        seated = seated || (s.userId == userId);
    if (!seated || m_probeFailureAnnounced.contains(userId))
        return;
    m_probeFailureAnnounced.insert(userId);

    QString name = QString::number(userId);
    if (m_client)
    {
        const auto& users = m_client->users();
        const auto it = users.constFind(userId);
        if (it != users.constEnd())
            name = it->username;
    }
    appendChatSystemLine(CHANNEL_ROOM,
        QString(tr("Couldn't reach %1 to measure ping — their connection may not allow "
                "a direct link. Start stays disabled until it succeeds.")).arg(name),
        QStringLiteral("error-warning-line"), Role::Warn);
}

void RollbackLobbyDialog::onPingMeasured(quint64 userId, int rttMs)
{
    // A measurement clears any retry/unreachable text and re-arms the notice
    // so a later failure is announced again.
    m_probeFailureAnnounced.remove(userId);

    // Only redraw the seat that just got a measurement — avoids churning the
    // whole room view on every probe response.
    for (auto& s : m_seats)
    {
        if (s.peerId == userId && s.row)
            s.row->setLinkPing(rttMs);
    }

    // Auto delay follows this player's own direct peer RTTs. Every seated client
    // runs this path independently, so their resolved delays may differ.
    if (m_delayAuto)
        applyLocalFrameDelay(false);
    refreshSettingHints();

    // A peer's first ping may be what unblocks the host's Start button.
    refreshStartButton();

    refreshPingViews(userId);
}

void RollbackLobbyDialog::onPingMeasurementExpired(quint64 userId)
{
    // Back to the predicted ping wherever it showed.
    refreshPingViews(userId);
}

void RollbackLobbyDialog::onPingPredictionsChanged()
{
    // Everyone without a measurement shows the prediction, in the player list,
    // among the spectators and over a private chat, and so does every room's
    // ping to its host.
    const auto& users = m_client->users();
    for (auto it = m_userItems.constBegin(); it != m_userItems.constEnd(); ++it)
    {
        const auto user = users.constFind(it.key());
        if (user != users.constEnd())
            refreshPlayerRow(it.value(), user.value());
    }
    refreshPlayerGroups();
    for (int i = 0; i < m_spectatorList->topLevelItemCount(); ++i)
    {
        QTreeWidgetItem* row = m_spectatorList->topLevelItem(i);
        const auto user = users.constFind(row->data(0, Qt::UserRole).toULongLong());
        if (user != users.constEnd())
            fillPlayerItem(row, user.value());
    }
    for (const quint64 remoteId : m_privateChats->remoteIds())
        refreshPrivateMessageStatus(remoteId);
    if (!m_client->rooms().isEmpty())
        onRoomListChanged();
    scheduleChallengeTrayRefresh();
}

void RollbackLobbyDialog::refreshPingViews(quint64 userId)
{
    // A challenge's ping on its card in the tray.
    const bool outgoing = m_outgoingChallenge.id != 0 &&
        (m_outgoingChallenge.pingPeerUserId == userId || m_outgoingChallenge.toUserId == userId);
    const bool incoming = std::any_of(m_incomingChallenges.cbegin(), m_incomingChallenges.cend(),
        [userId](const LobbyClient::Challenge& challenge) {
            return challenge.pingPeerUserId == userId || challenge.fromUserId == userId;
        });
    if (outgoing || incoming)
        scheduleChallengeTrayRefresh();

    // Refresh the lobby rows so the hover tooltip shows the fresh measurement:
    // this user's, and any others seated on the same connection.
    const auto refreshRow = [this](quint64 id) {
        const auto rowIt = m_userItems.constFind(id);
        const auto userIt = m_client->users().constFind(id);
        if (rowIt != m_userItems.constEnd() && userIt != m_client->users().constEnd())
            refreshPlayerRow(rowIt.value(), userIt.value());
        refreshSpectatorRow(id);
        refreshPrivateMessageStatus(id);
    };
    refreshRow(userId);
    for (const auto& s : m_seats)
    {
        if (s.peerId == userId && s.userId != userId)
            refreshRow(s.userId);
    }
    // A ping filter may now show or hide them.
    if (m_playerMaxPing > 0)
        refreshPlayerGroups();

    // Rooms hosted by this user show your ping in the rooms column.
    for (const auto& room : m_client->rooms())
    {
        if (room.hostId == userId)
        {
            onRoomListChanged();
            break;
        }
    }
}

int RollbackLobbyDialog::worstLocalPeerPingMs() const
{
    if (!m_client) return -1;
    const quint64 selfId = m_client->selfUserId();
    int worst = -1;
    for (const auto& s : m_seats)
    {
        if (s.userId == 0 || s.peerId == selfId)
            continue;
        const int ping = m_client->measuredPingMs(s.peerId);
        if (ping >= 0)
            worst = std::max(worst, ping);
    }
    return worst;
}

// Auto's delay right now. Alone there is nobody's input to wait for; it settles
// on the real ping when someone is added.
int RollbackLobbyDialog::autoFrameDelay() const
{
    return m_playingAlone ? 0 : autoFrameDelayForPing(worstLocalPeerPingMs());
}

void RollbackLobbyDialog::refreshDelaySuggestions()
{
    if (!m_delayAutoCheck || !m_client)
        return;
    const quint64 selfId = m_client->selfUserId();
    int worst = -1;
    QString name;
    bool complete = true;
    for (const auto& seat : m_seats)
    {
        if (seat.userId == 0 || seat.peerId == selfId)
            continue;
        const int ping = m_client->measuredPingMs(seat.peerId);
        if (ping < 0)
            complete = false;
        else if (ping > worst)
        {
            worst = ping;
            name = seat.username;
        }
    }
    QString ownLine;
    if (worst >= 0)
    {
        ownLine = (complete ? tr("Auto suggests %1 f · %2 ms to %3")
                            : tr("Auto suggests %1 f so far · %2 ms to %3"))
                      .arg(autoFrameDelayForPing(worst)).arg(worst).arg(name);
    }
    else if (!complete)
        ownLine = tr("Auto suggests a delay once a ping is measured.");
    m_delayAutoCheck->setToolTip(ownLine.isEmpty() ? m_delayStepper->toolTip() : ownLine);
}

void RollbackLobbyDialog::setRoomDelayValue(int frames)
{
    if (m_delayStepper->value() != frames)
        m_delayStepper->setValue(frames);
}

void RollbackLobbyDialog::applyLocalFrameDelay(bool force)
{
    const bool liveMatch = inLiveMatch();
    if (m_currentRoomId == 0 || !m_delayStepper ||
        (m_currentRoomState != "waiting" && !liveMatch))
        return;
    // Auto settles the delay before the match. Mid-match it resolves only when
    // the player picks it, so a ping change never moves the delay under them.
    if (liveMatch && !force)
        return;

    const int delay = m_delayAuto
        ? autoFrameDelay()
        : m_delayStepper->value();
    setRoomDelayValue(delay);
    if (!force && delay == m_currentRoomDelay && m_localDelayPublished)
        return;

    if (liveMatch && delay != m_currentRoomDelay)
    {
        rmgk_gekko::set_live_local_delay(delay);
        CoreAddCallbackMessage(CoreDebugMessageType::Info,
            QString("Rollback lobby live delay=%1 auto=%2").arg(delay).arg(m_delayAuto ? 1 : 0)
                .toUtf8().constData());
    }
    m_currentRoomDelay = delay;
    if (m_client)
    {
        const quint64 selfId = m_client->selfUserId();
        for (auto& seat : m_seats)
        {
            if (seat.peerId != selfId)
                continue;
            seat.frameDelay = delay;
            if (seat.row)
                seat.row->setDelay(delay);
        }
    }

    // Persist the concrete local value (never the Auto sentinel) as the legacy
    // create-room seed. The optional remembered choice is stored separately.
    QSettings s("RMG-K", "n02");
    s.beginGroup("Lobby/CreateRoom");
    s.setValue("Delay", delay);
    s.endGroup();

    m_localDelayPublished = true;
    if (m_client)
        m_client->updateLocalFrameDelay(delay, m_delayAuto);
}

void RollbackLobbyDialog::applyRoomPrediction(bool force)
{
    // Mid-match the host's change only takes effect when the server relays it:
    // every player, the host included, applies it from the ROOM_STATE echo.
    const bool liveChange = inLiveMatch() && m_serverAcceptsInGameSettings;
    if (m_currentRoomId == 0 || (m_currentRoomState != "waiting" && !liveChange) ||
        !m_predictionStepper || !m_client ||
        m_currentRoomHostId != m_client->selfUserId())
        return;

    const int prediction = m_predictionAuto
        ? kDefaultPredictionWindow
        : m_predictionStepper->value();
    if (!force && prediction == m_currentRoomPrediction)
        return;

    m_currentRoomPrediction = prediction;

    QSettings s("RMG-K", "n02");
    s.beginGroup("Lobby/CreateRoom");
    s.setValue("Prediction", prediction);
    s.endGroup();

    m_client->updateRoomPrediction(prediction, m_predictionAuto);
}

// This client is playing (or starting) the room's current match.
bool RollbackLobbyDialog::inLiveMatch() const
{
    return m_currentRoomState == "in_game" && (m_emulationActive || m_awaitingEmulationStart);
}

void RollbackLobbyDialog::updateRollbackSettingControls()
{
    if (!m_delayStepper || !m_predictionStepper || !m_client)
        return;

    static const QString tipDisabledMidMatch = tr("Can't change settings during a match.");

    // The running session switches to a new delay or prediction without
    // desyncing, so both stay editable while this client plays the match.
    // Prediction reaches the other players through the server, so mid-match it
    // also needs a server that accepts it once the room is in game.
    const bool iAmHost = m_currentRoomHostId == m_client->selfUserId();
    const bool waiting = m_currentRoomState == "waiting";
    const bool liveMatch = inLiveMatch();
    const bool delayEditable = waiting || liveMatch;
    const bool predictionOpen = waiting || (liveMatch && m_serverAcceptsInGameSettings);
    m_delayControl->setEnabled(delayEditable);
    m_predictionStepper->setEnabled(predictionOpen && iAmHost);

    m_delayStepper->setProperty("baseTip", delayEditable
        ? m_delayStepper->property("originalTip").toString()
        : tipDisabledMidMatch);
    m_predictionStepper->setToolTip(!predictionOpen
        ? tipDisabledMidMatch
        : (iAmHost ? m_predictionStepper->property("originalTip").toString()
                   : QString()));
    refreshSettingHints();
}

// Says where the delay came from in its tooltip, and who sets the room settings
// at the top of their panel.
void RollbackLobbyDialog::refreshSettingHints()
{
    if (!m_delayStepper || !m_roomSettingsHint || !m_client)
        return;

    const quint64 selfId = m_client->selfUserId();
    const bool liveMatch = inLiveMatch();
    QString delayHint;
    if (!m_delayAuto)
    {
        if (liveMatch)
            delayHint = tr("You changed this mid-match. Auto re-reads your ping if you pick it.");
    }
    else if (m_playingAlone)
    {
        delayHint = m_client->matchSeats() > 0
            ? tr("Auto stays at 0 while you're alone, then reads real pings when someone's added.")
            : tr("Auto stays at 0: everyone in this match plays on this PC.");
    }
    else
    {
        const bool measured = std::any_of(std::begin(m_seats), std::end(m_seats), [&](const auto& s) {
            return s.userId != 0 && s.peerId != selfId && m_client->measuredPingMs(s.peerId) >= 0;
        });
        if (!measured)
            delayHint = tr("Auto reads your ping once someone joins.");
    }
    // Where the delay came from goes under the explanation, in its tooltip.
    QString delayTip = m_delayStepper->property("baseTip").toString();
    if (!delayHint.isEmpty())
        delayTip += QStringLiteral("\n\n") + delayHint;
    m_delayStepper->setToolTip(delayTip);
    // Its label too, on the port.
    m_delayControl->setToolTip(delayTip);
    refreshDelaySuggestions();

    const bool iAmHost = m_currentRoomId != 0 && m_currentRoomHostId == selfId;
    m_roomSettingsLock->setVisible(!iAmHost);
    m_roomSettingsHint->setVisible(!iAmHost);
    if (!iAmHost)
        m_roomSettingsHint->setText(m_currentRoomHostName.isEmpty()
            ? tr("Set by the host")
            : tr("Set by the host (%1)").arg(m_currentRoomHostName));
    updateJoinLimitControls();
    updateRoomSizeControls();
}

// The match is over for this client. Stop steering the engine so the next
// session, lobby or not, runs the values it is started with.
void RollbackLobbyDialog::endLiveRollbackSettings()
{
    m_playingAlone = false;
    rmgk_gekko::set_live_local_delay(-1);
    rmgk_gekko::set_live_prediction_window(-1);
    updateRollbackSettingControls();
}

void RollbackLobbyDialog::onRoomLeft(const QString& reason)
{
    // Offline play must not inherit this room's .rmgr choice.
    CoreSetReplayRecordingForSession(true);

    // Closed for sitting idle: what was closed, read before the room's state
    // goes. Its warning and this PC's reports end with the room.
    const IdleClosed idleClosed = reason == QLatin1String("idle") ? idleClosedKind() : IdleClosed::None;
    stopIdleReports();
    clearIdleWarning();
    if (reason != QLatin1String("left"))
        m_roomSwitch = {};
    if (m_lateJoin.role != LateJoinRole::None)
        abortLateJoin(QStringLiteral("left_room"), false);
    m_roomLateJoin = false;
    m_roomReseat = false;
    m_reseatRequested = false;
    m_matchPorts = 0;
    m_canStartAlone = false;
    m_roomHasLateJoinOption = false;
    m_roomLateJoinEnabled = false;
    if (m_lateJoinCheck) m_lateJoinCheck->setVisible(false);
    m_outOfMatchUsers.clear();
    m_matchPlayedUsers.clear();
    m_waitingNoticeMs.clear();
    m_lateJoinCapableUsers.clear();
    m_admitRequestedUserId = 0;
    m_lateJoinOtherBuild.clear();
    m_announcedWaitingSelf = false;
    m_roomHasSaveDataOption = false;
    m_roomSaveDataEnabled = false;
    m_roomSaveDataHash.clear();
    m_sentSaveDataLabel.clear();
    m_saveDataCapableUsers.clear();
    m_hostSaveChoice.reset();
    m_roomGameOptionsOffered = false;
    m_roomGameOptionsMax = CoreGameOptionsLegacyMaxOptions;
    m_roomGameOptionParams = false;
    m_roomGameOptions.clear();
    m_roomGameOptionsPreset = {};
    m_roomCustomCodes.clear();
    m_hostCodes.clear();
    m_hostCodesMd5.clear();
    m_sentCustomCodes.clear();
    m_gameOptionsUserMax.clear();
    m_gameOptionsResync->stop();
    m_sentGameOptions.clear();
    m_sentGameOptionsPreset = {};
    m_sentSavedListNames.clear();
    m_gameSettingsPick->stop();
    m_roomRenamable = false;
    m_roomNameResync->stop();
    m_sentRoomName.clear();
    // Nothing left to show or change.
    if (m_gameSettingsDialog)
        m_gameSettingsDialog->reject();
    if (!m_matchSaveActive)
    {
        m_matchSave.reset();
        m_matchSaveChanged = false;
        m_matchSaveFromPick = false;
        m_keepCopyOfMatch = false;
        m_keepCopyFile.clear();
        m_keepCopyEnabled = false;
        m_keepCopyFromPick = false;
        m_keepCopyHolds.reset();
    }
    if (m_saveDataCheck) m_saveDataCheck->setVisible(false);
    updateSaveDataControls();
    if (m_emulationActive || m_awaitingEmulationStart)
        emit closeMatchRequested();

    for (auto& s : m_seats)
    {
        s.userId = 0;
        s.peerId = 0;
    }

    m_currentRoomId = 0;
    m_createdRoomMd5.clear();
    m_currentRoomGame.clear();
    m_currentRoomName.clear();
    m_currentRoomRegion.clear();
    m_currentRoomState.clear();
    m_currentRoomDelay = 2;
    m_currentRoomPrediction = kDefaultPredictionWindow;
    m_currentRoomPacing = 0;
    m_currentRoomHostId = 0;
    m_currentRoomHostName.clear();
    m_currentMatchId = 0;
    emit liveReplayViewerCountCleared();
    m_iceWaitingMatchId = 0;
    m_iceMatchDeadlineMs = 0;
    m_gameClosingMatchId = 0;
    m_gameClosingDeadlineMs = 0;
    m_awaitingEmulationStart = false;
    m_emulationActive = false;
    endLiveRollbackSettings();
    m_knownSeatedUsers.clear();
    m_roomSeatsSeen = false;
    m_localDelayPublished = false;
    updateRecordingControls();

    if (m_chatViewRoom) m_chatViewRoom->clear();
    setRoomChatVisible(false);

    refreshLocalRoster();
    switchToRoomsView();
    // Not left up for the next room to open with.
    refreshMatchBanner();
    if (m_startBtn) m_startBtn->setEnabled(false);

    const bool connected = (m_client->state() == LobbyClient::ConnectionState::Connected);
    if (m_createRoomBtn) m_createRoomBtn->setEnabled(connected);
    if (m_quickMatchBtn) m_quickMatchBtn->setEnabled(connected);

    onRoomListChanged();

    // Tell the user why they left, if it wasn't their own doing.
    if (reason == QLatin1String("kicked"))
        QMessageBox::information(this, tr("Removed from match"),
            tr("You were removed from the lobby by the host."));
    else if (reason == QLatin1String("host_left"))
        QMessageBox::information(this, tr("Room closed"),
            tr("The host closed the room."));
    else if (reason == QLatin1String("admin_closed"))
        QMessageBox::information(this, tr("Room closed"),
            tr("The room was closed by a moderator."));
    else
    {
        // Not a box to click away: whoever left the PC finds it over the open
        // rooms when they come back, until they dismiss it.
        if (idleClosed != IdleClosed::None)
            showIdleClosed(idleClosed);
        finishRoomSwitch();
    }
}

// ──────────────────────────────────────────────────────────────────────
//  Chat
// ──────────────────────────────────────────────────────────────────────

void RollbackLobbyDialog::onChatSendClicked()
{
    if (!m_chatInput->isEnabled() || !m_chatInput->isVisible())
        return;
    const QString text = m_chatInput->text().trimmed();
    if (text.isEmpty()) return;
    const int tab = activeChatTab();
    const bool spectateOpen = watchingStream(m_chatStreamShown) ||
                              (m_playerChatLive && m_chatStreamShown == m_playerChatMatchId);
    // A line typed for spectators whose chat has closed goes nowhere else.
    if (tab == kChatTabSpectators && !spectateOpen)
        return;
    const QString channel = tab == kChatTabSpectators && spectateOpen ? CHANNEL_SPECTATE
        : tab == kChatTabRoom && m_currentRoomId != 0 ? CHANNEL_ROOM
                                                      : CHANNEL_LOBBY;
    // A slash command can select another conversation or open its window.
    m_chatInput->clear();
    if (handleSlashCommand(channel, text)) return;
    if (m_privateChats->conversationAt(tab))
    {
        sendCurrentPrivateMessage(text);
        return;
    }
    if (channel == QLatin1String(CHANNEL_SPECTATE))
        sendSpectatorChatTo(m_chatStreamShown, text);
    else if (channel == QLatin1String(CHANNEL_ROOM))
        sendRoomChat(text);
    else
        m_client->sendChat(CHANNEL_LOBBY, text);
}

void RollbackLobbyDialog::onChatMessageReceived(const LobbyClient::ChatMessage& msg)
{
    if (msg.channel == QLatin1String("pm"))
    {
        onPrivateMessage(msg);
        return;
    }

    // A moderator always gets through, so a warning can't be ignored away.
    if (!msg.fromAdmin && !m_client->isOnThisPc(msg.fromUserId) && ignoresMessages(msg.fromUsername))
        return;

    bool mentionsMe = false;
    const auto lineFor = [&](const QString& message, bool mine = false) {
        const auto ts = QDateTime::fromMSecsSinceEpoch(msg.serverTimeMs).toString("hh:mm");
        QString line = chatMessageHtml(ts, msg.fromUserId, msg.fromUsername, chatBodyHtml(message, &mentionsMe), msg.fromAdmin, mine, msg.fromPlayer);
        mentionsMe = mentionsMe && msg.fromUserId != 0 && !m_client->isOnThisPc(msg.fromUserId);
        return mentionsMe ? chatMentionLineHtml(line) : line;
    };

    if (msg.channel == CHANNEL_SPECTATE)
    {
        // A live replay's chat, shared by those watching it and the match's
        // players, shown in the Spectators tab. Lines that arrive after this client
        // left it are dropped.
        const QString line = lineFor(msg.message, m_client->isOnThisPc(msg.fromUserId));
        // Show chat off: the line is kept for when it's back on, and goes
        // nowhere else, over the game included.
        const bool hidden = m_spectatorChatHidden && !m_client->isOnThisPc(msg.fromUserId);
        if (msg.matchId != 0)
        {
            // The server names the stream: each keeps its own lines, and the
            // tab shows the one picked.
            const bool ownMatch = m_playerChatLive && msg.matchId == m_playerChatMatchId;
            if (!ownMatch && !watchingStream(msg.matchId))
                return;
            appendSpectateChatLine(msg.matchId, line);
            if (hidden)
                return;
            if (mentionsMe && msg.matchId == m_chatStreamShown)
                noteMention(CHANNEL_SPECTATE, msg);
            if (msg.matchId == m_spectatingMatchId)
                emit spectatorChatReceived(msg.fromUsername, msg.message);
            else if (m_viewerHost->has(msg.matchId))
                m_viewerHost->chat(msg.matchId, msg.fromUsername, msg.message);
            else
                showSpectatorCommentOverGame(msg);
            return;
        }
        // A server that doesn't name it has one stream per connection.
        const bool watching = m_spectatingMatchId != 0 || m_viewerHost->count() > 0;
        if (!watching && !m_playerChatLive)
            return;
        appendChatLine(CHANNEL_SPECTATE, line);
        if (hidden)
            return;
        if (mentionsMe)
            noteMention(CHANNEL_SPECTATE, msg);
        if (m_spectatingMatchId != 0)
            emit spectatorChatReceived(msg.fromUsername, msg.message);
        else if (m_playerChatLive)
            showSpectatorCommentOverGame(msg);
        return;
    }

    // Discord-style @notify ping: a moderator's live message containing
    // "@notify" is highlighted, plays the system alert sound, and flashes the
    // lobby window. Trust comes from the server's admin stamp on the message,
    // so a regular user typing "@notify" can't ping the lobby. History replays
    // arrive via chatHistoryReceived, not here, so reconnecting never re-pings.
    const bool notifyPing = msg.fromAdmin && msg.message.contains(QStringLiteral("@notify"));

    // The "@notify" token is a trigger, not content — hide it from the
    // rendered line. A bare "@notify" still needs something to show on the bar.
    QString displayMessage = msg.message;
    if (msg.channel == CHANNEL_ROOM && msg.message == QStringLiteral("I dropped from the game."))
        displayMessage = tr("I dropped from the game.");
    if (notifyPing)
    {
        displayMessage.remove(QStringLiteral("@notify"));
        displayMessage = displayMessage.simplified();
        if (displayMessage.isEmpty())
            displayMessage = tr("📣 Attention!");
    }

    QString line = lineFor(displayMessage);
    if (notifyPing)
    {
        // Full-width bar via a one-cell table (QTextEdit's rich-text subset
        // doesn't background-fill plain blocks). Fixed black-on-light-yellow
        // so the highlight reads the same in light and dark themes.
        line = QString("<table width=\"100%\" cellpadding=\"3\" style=\"background-color:#fff3b0;\">"
                       "<tr><td style=\"color:#000000;\">%1</td></tr></table>").arg(line);
    }
    appendChatLine(msg.channel, line);
    if (mentionsMe)
        noteMention(msg.channel, msg);

    if (notifyPing && !m_doNotDisturb && m_client && msg.fromUserId != m_client->selfUserId())
    {
        QApplication::beep();
        QApplication::alert(this);
    }

    // Mirror room chat into the in-game overlay. The server relays room chat to
    // every member (including the sender), so forwarding all room messages —
    // own and remote — makes both show on the OSD whether they were typed in
    // the dialog or via the in-game chat key.
    if (msg.channel == CHANNEL_ROOM)
    {
        // Someone who joined the room mid-match and hasn't been added to the
        // game yet isn't playing: their chat stays in the lobby window, off the
        // players' screens (and out of the saved replay). A player who dropped
        // still shows, and so does everything for a member who is waiting too.
        const bool senderWaiting = m_outOfMatchUsers.contains(msg.fromUserId) &&
            !m_matchPlayedUsers.contains(msg.fromUserId);
        const bool selfInMatch = m_client && !m_outOfMatchUsers.contains(m_client->selfUserId());
        if (!(senderWaiting && selfInMatch))
            emit roomChatReceived(msg.fromUsername, displayMessage);
    }
    else if (notifyPing)
    {
        // Admin @notify announcements are forced onto the in-game overlay even
        // from the lobby channel, so mid-match players see them. MainWindow
        // drops the line unless emulation is running.
        emit roomChatReceived(msg.fromUsername, displayMessage);
    }
}

void RollbackLobbyDialog::sendRoomChat(const QString& message)
{
    if (!m_client)
        return;

    const QString text = message.trimmed();
    if (text.isEmpty())
        return;

    m_client->sendChat(CHANNEL_ROOM, text);
}

void RollbackLobbyDialog::sendSpectatorChat(const QString& message)
{
    // From the main window's game: its own stream, or the match it plays.
    sendSpectatorChatTo(m_spectatingMatchId != 0 ? m_spectatingMatchId
                        : m_playerChatLive ? m_playerChatMatchId : 0,
                        message);
}

void RollbackLobbyDialog::sendSpectatorChatTo(quint64 matchId, const QString& message)
{
    if (!m_client || matchId == 0)
        return;
    const bool ownMatch = m_playerChatLive && matchId == m_playerChatMatchId;
    if (!ownMatch && !watchingStream(matchId))
        return;

    const QString text = message.trimmed();
    if (text.isEmpty())
        return;

    // Naming the stream lets a server keeping several per connection route
    // the line; one that doesn't know the field ignores it.
    m_client->sendChat(CHANNEL_SPECTATE, text, matchId);
}

QString RollbackLobbyDialog::matchPlayerName(int slot, quint64 peerId) const
{
    if (slot >= 1 && slot <= 4 && !m_seats[slot - 1].username.isEmpty())
        return m_seats[slot - 1].username;
    return lobbyUserName(peerId);
}

LagReport RollbackLobbyDialog::lagReport(bool wholeMatch) const
{
    const quint64 selfId = m_client ? m_client->selfUserId() : 0;
    const QList<LagPlayer> players = m_lagStats->players(selfId, [this](int slot, quint64 userId) {
        return matchPlayerName(slot, userId);
    });
    return LagStats::build(players, wholeMatch);
}

void RollbackLobbyDialog::appendLagReport(const LagReport& report, const QString& channel)
{
    if (report.severity == LagReport::Severity::None)
        return;
    // Shown to this player only, as a system line with the verdict's colour.
    const Tokens& t = LobbyTheme::tokens();
    const auto ts = QDateTime::currentDateTime().toString("hh:mm");
    appendChatLine(channel.isEmpty() ? QString(CHANNEL_ROOM) : channel,
                   QString("<span style='color:%1; font-size:9px;'>%2</span>&nbsp; %3&nbsp;%4")
                       .arg(t.muted.name(), ts,
                            chatIconHtml(QStringLiteral("pulse-line"), LagStats::severityColor(report.severity), 13),
                            LagStats::chatHtml(report)));
}

void RollbackLobbyDialog::showLagStats()
{
    if (m_lagStatsDialog == nullptr)
        m_lagStatsDialog = new LagStatsDialog([this](bool wholeMatch) { return lagReport(wholeMatch); }, this);
    m_lagStatsDialog->showAndRaise(roomDialogParent());
}

QString RollbackLobbyDialog::chatMessageHtml(const QString& time, quint64 userId, const QString& who,
                                             const QString& bodyHtml, bool fromAdmin, bool mine, bool fromPlayer) const
{
    const Tokens& t = LobbyTheme::tokens();
    const QString color = mine ? t.accentInk.name() : t.ink.name();
    QString name = QString("<b style='color:%1;'>%2</b>").arg(color, who.toHtmlEscaped());
    // Someone else's name opens their menu. Server notices have no user behind them.
    if (userId != 0 && !m_client->isOnThisPc(userId))
        name = QString("<a href='%1' style='color:%2; text-decoration:none;'>%3</a>")
            .arg(ChatView::userHref(userId, who), color, name);
    QString shield = fromAdmin
        ? chatIconHtml(QStringLiteral("shield-star-fill"), t.accentInk, 12) + QStringLiteral("&nbsp;")
        : QString();
    // In spectator chat, which of the people talking are in the match.
    if (fromPlayer)
        shield += chatIconHtml(QStringLiteral("gamepad-line"), t.ink2, 12) + QStringLiteral("&nbsp;");
    return QString("<span style='color:%1; font-size:9px;'>%2</span>&nbsp; %3%4 %5")
        .arg(t.muted.name(), time, shield, name, bodyHtml);
}

void RollbackLobbyDialog::appendChatLine(const QString& channel, const QString& text)
{
    ChatView* target = m_chatViewLobby;
    int tab = kChatTabLobby;
    if (channel == CHANNEL_ROOM && m_chatViewRoom)
    {
        target = m_chatViewRoom;
        tab = kChatTabRoom;
    }
    else if (channel == CHANNEL_SPECTATE && m_chatViewSpectate)
    {
        target = m_chatViewSpectate;
        tab = kChatTabSpectators;
        // Kept with the stream the tab shows, so switching streams and back
        // loses nothing.
        QStringList& lines = m_spectateChatLines[m_chatStreamShown];
        lines.append(text);
        if (lines.size() > kSpectateChatKeep)
            lines.removeFirst();
    }
    if (!target)
        return;
    target->addLine(text);

    // The lobby's tab counts only the lines that mention this PC (noteMention).
    // Spectator chat that's hidden counts nothing.
    if (m_chatTabs && tab != kChatTabLobby && !chatTabShown(tab) && m_chatTabAvailable[tab] &&
        !(tab == kChatTabSpectators && m_spectatorChatHidden))
        setChatUnread(tab, m_chatUnread[tab] + 1);
}

void RollbackLobbyDialog::appendChatSystemLine(const QString& channel, const QString& text,
                                               const QString& icon, Role role)
{
    appendChatLine(channel, chatSystemLineHtml(text, icon, role));
}

QString RollbackLobbyDialog::chatSystemLineHtml(const QString& text, const QString& icon, Role role) const
{
    const Tokens& t = LobbyTheme::tokens();
    const auto ts = QDateTime::currentDateTime().toString("hh:mm");
    QString mark;
    if (!icon.isEmpty())
    {
        const QColor color = role == Role::Muted ? t.muted : LobbyTheme::roleColor(role);
        mark = chatIconHtml(icon, color, 13) + QStringLiteral("&nbsp;");
    }
    return QString("<span style='color:%1; font-size:9px;'>%2</span>&nbsp; %3"
                   "<i style='color:%1;'>%4</i>")
        .arg(t.muted.name(), ts, mark, text);
}

bool RollbackLobbyDialog::handleSlashCommand(const QString& channel, const QString& text)
{
    if (!m_client || !text.startsWith('/'))
        return false;

    const QStringList parts = text.split(QRegularExpression("\\s+"), Qt::SkipEmptyParts);
    if (parts.isEmpty())
        return false;
    const QString cmd = parts[0].toLower();

    auto sysline = [&](const QString& s) { appendChatSystemLine(channel, s); };

    if ((cmd == "/w" || cmd == "/pm" || cmd == "/r") && m_client->socialSupported())
    {
        const bool reply = cmd == "/r";
        if (reply && m_lastPmRemote == 0)
        {
            sysline(tr("There's nobody to reply to yet."));
            return true;
        }
        if (!reply && parts.size() < 2)
        {
            sysline(tr("Usage: /w &lt;player&gt; [message]"));
            return true;
        }
        const quint64 target = reply ? m_lastPmRemote : userIdForName(parts[1]);
        const auto user = m_client->users().constFind(target);
        if (target == 0 || user == m_client->users().constEnd())
        {
            sysline(reply ? tr("They've left the lobby.")
                          : tr("Nobody called %1 is here.").arg(parts[1].toHtmlEscaped()));
            return true;
        }
        if (m_client->isOnThisPc(target))
        {
            sysline(tr("They're on this PC."));
            return true;
        }
        if (reply && !m_client->isOnThisPc(m_lastPmLocal))
        {
            sysline(tr("Whoever they wrote to has left this PC."));
            return true;
        }
        if (!canMessage(*user))
        {
            sysline(tr("%1 isn't taking private messages.").arg(user->username.toHtmlEscaped()));
            return true;
        }
        if (!reply || !m_privateChats->open(m_lastPmLocal, target))
            openPrivateMessage(target);
        const QStringList words = parts.mid(reply ? 1 : 2);
        if (!words.isEmpty())
            sendCurrentPrivateMessage(words.join(QLatin1Char(' ')));
        return true;
    }

    // /login is always intercepted (even with trailing text) so a password typed
    // inline is never sent to chat. The password is collected via a masked modal.
    if (cmd == "/login")
    {
        bool ok = false;
        const QString pw = QInputDialog::getText(this, tr("Moderator Login"),
            tr("Password:"), QLineEdit::Password, QString(), &ok);
        if (ok && !pw.isEmpty())
        {
            m_client->sendAdminAuth(pw);
            sysline(tr("Authenticating…"));
        }
        return true;
    }

    bool lagWholeMatch = false;
    if (LagStats::parseCommand(text, &lagWholeMatch))
    {
        const LagReport report = lagReport(lagWholeMatch);
        if (report.severity == LagReport::Severity::None)
            sysline(tr("Lag stats need a rollback match: try /lagstat while one is running, or right after it."));
        else
            appendLagReport(report, channel);
        return true;
    }

    if (cmd == "/modhelp")
    {
        sysline("Moderator commands: /login, /kick &lt;user&gt; [reason], "
                "/mute &lt;user&gt; [dur] [reason], /timeout &lt;user&gt; &lt;dur&gt; [reason], "
                "/ban &lt;user&gt; [reason], /unban &lt;ip&gt;, /unmute &lt;ip&gt;, /modlist. "
                "Durations: 10m, 1h, 2d (blank = permanent).");
        return true;
    }

    static const QStringList modCmds = {"/kick", "/mute", "/timeout", "/ban", "/unban", "/unmute", "/modlist"};
    if (!modCmds.contains(cmd))
        return false; // unknown slash command → fall through and send as normal chat

    if (!m_client->isModerator())
    {
        sysline(tr("You are not a moderator. Use /login first."));
        return true;
    }

    const QString action = cmd.mid(1); // drop leading '/'

    if (action == "modlist")
    {
        m_client->sendModAction("list", QString());
        return true;
    }

    if (action == "unban" || action == "unmute")
    {
        if (parts.size() < 2) { sysline(tr("Usage: /%1 &lt;ip&gt;").arg(action)); return true; }
        m_client->sendModAction(action, parts[1]);
        return true;
    }

    // kick / ban / mute / timeout target a username.
    if (parts.size() < 2)
    {
        sysline(tr("Usage: /%1 &lt;username&gt; …").arg(action));
        return true;
    }
    const QString target = parts[1];

    if (action == "kick" || action == "ban")
    {
        const QString reason = parts.size() > 2 ? parts.mid(2).join(' ') : QString();
        m_client->sendModAction(action, target, QString(), reason);
        return true;
    }

    if (action == "mute")
    {
        // Optional duration (blank = permanent), optional reason after it.
        QString duration, reason;
        if (parts.size() >= 3) duration = parts[2];
        if (parts.size() >= 4) reason = parts.mid(3).join(' ');
        m_client->sendModAction("mute", target, duration, reason);
        return true;
    }

    // timeout requires an explicit duration.
    if (parts.size() < 3)
    {
        sysline(tr("Usage: /timeout &lt;username&gt; &lt;duration&gt; [reason]"));
        return true;
    }
    const QString reason = parts.size() > 3 ? parts.mid(3).join(' ') : QString();
    m_client->sendModAction("timeout", target, parts[2], reason);
    return true;
}

void RollbackLobbyDialog::onAdminAuthResult(bool ok, const QString& nameOrReason)
{
    if (ok)
    {
        m_moderatorName = nameOrReason;
        updateUserChip();
        const QString line = tr("✓ Moderator access granted (%1). Right-click a player to moderate, or type /modhelp.")
            .arg(nameOrReason.toHtmlEscaped());
        appendChatSystemLine(CHANNEL_LOBBY, line);
        appendChatSystemLine(CHANNEL_ROOM, line);
    }
    else
    {
        appendChatSystemLine(CHANNEL_LOBBY, tr("Admin login failed: %1").arg(nameOrReason.toHtmlEscaped()));
    }
}

void RollbackLobbyDialog::onModNotice(const QString& severity, const QString& text)
{
    Q_UNUSED(severity);
    const QString line = text.toHtmlEscaped();
    appendChatSystemLine(CHANNEL_LOBBY, line);
    appendChatSystemLine(CHANNEL_ROOM, line);
}

void RollbackLobbyDialog::onModListReceived(const QJsonArray& bans, const QJsonArray& mutes)
{
    if (m_moderationDialog && m_moderationDialog->isVisible())
    {
        m_moderationDialog->setSanctions(bans, mutes);
        return;
    }

    auto fmt = [](const QJsonArray& arr, const QString& kind) -> QStringList {
        QStringList lines;
        for (const auto& v : arr)
        {
            const auto o = v.toObject();
            const QString ip = o.value("ip").toString();
            const QString by = o.value("by").toString().toHtmlEscaped();
            const QString reason = o.value("reason").toString().toHtmlEscaped();
            const qint64 until = static_cast<qint64>(o.value("until").toDouble());
            const QString when = (until == 0)
                ? QStringLiteral("permanent")
                : QDateTime::fromMSecsSinceEpoch(until).toString("yyyy-MM-dd hh:mm");
            QString line = QString("&nbsp;&nbsp;%1 %2 (by %3, %4)").arg(kind, ip, by, when);
            if (!reason.isEmpty()) line += " — " + reason;
            lines << line;
        }
        return lines;
    };

    appendChatSystemLine(CHANNEL_LOBBY, tr("Active sanctions:"));
    const QStringList all = fmt(bans, "BAN") + fmt(mutes, "MUTE");
    if (all.isEmpty())
        appendChatLine(CHANNEL_LOBBY, tr("&nbsp;&nbsp;(none)"));
    for (const auto& l : all)
        appendChatLine(CHANNEL_LOBBY, l);
}

void RollbackLobbyDialog::notifyPlayerJoined()
{
    if (!m_doNotDisturb)
    {
        QApplication::alert(this);
        QApplication::beep();
    }
}

// ──────────────────────────────────────────────────────────────────────
//  Match handoff / quick match
// ──────────────────────────────────────────────────────────────────────

void RollbackLobbyDialog::onQuickMatchClicked()
{
    if (m_client->state() != LobbyClient::ConnectionState::Connected)
        return;

    if (m_quickMatchActive)
    {
        m_client->quickMatchCancel();
    }
    else
    {
        if (m_currentRoomId != 0)
        {
            QMessageBox::information(this, tr("Already in a room"),
                tr("Leave your current room before searching for a match."));
            return;
        }
        if (m_client->seatsOnThisPc() > 1)
        {
            onQuickMatchRefused(QStringLiteral("local_players"));
            return;
        }
        cancelPendingPingCheck();

        const QVariantMap romData = selectedBrowseRom();
        const QString romName = romData.value("name").toString();
        const QString romMd5  = romData.value("md5").toString();
        if (romMd5.isEmpty())
        {
            QMessageBox::information(this, tr("Select a game"),
                tr("Pick a game from the dropdown before searching — Quick Match "
                "only pairs you with players searching for that same ROM."));
            return;
        }
        qInfo() << "lobby: quick match search" << "game" << romName << "md5" << romMd5;
        m_client->quickMatchJoin(romName, romMd5);
    }
}

void RollbackLobbyDialog::onQuickMatchStatusChanged(bool searching, int queueSize)
{
    if (searching && !m_quickMatchActive)
    {
        m_searchStartedMs = QDateTime::currentMSecsSinceEpoch();
        m_searchingGame = selectedBrowseRom().value("name").toString();
    }
    m_quickMatchActive = searching;
    m_searchQueueSize = queueSize;
    if (m_createRoomBtn)
        m_createRoomBtn->setEnabled(!searching &&
                                    m_client->state() == LobbyClient::ConnectionState::Connected &&
                                    m_currentRoomId == 0);
    refreshPlayBar();
    refreshLocalRoster();
}

void RollbackLobbyDialog::onQuickMatchRefused(const QString& reason)
{
    QMessageBox::information(this, tr("Quick Match"),
        reason == QStringLiteral("local_players")
            ? tr("Quick Match pairs two players, one on each PC. "
                 "Remove the other players on this PC, or create a room to play together.")
            : reason);
}

// ── Other players on this PC ──────────────────────────────────────────
//
// They sit under this client's own row. Everything that happens to one of them
// happens to all: they take seats together when this client creates or joins a
// room, and leave, get kicked, drop and join a running match together. So the
// roster only changes out here in the lobby.

namespace
{
    constexpr int kMaxPlayersOnPc = 4; // the lobby's limit too
    constexpr const char* kLocalNamesSetting = "Lobby/LocalPlayers/Names";

    class LocalControllerCombo final : public LobbyComboBox
    {
    public:
        using LobbyComboBox::LobbyComboBox;

        QSize sizeHint() const override
        {
            // Give the number room before the name takes the rest of the row.
            // Qt's default hint can round down at fractional display scales.
            QSize size = LobbyComboBox::sizeHint();
            QStyleOptionComboBox option;
            QComboBox::initStyleOption(&option);
            option.rect.setSize(size);
            const int field = style()->subControlRect(QStyle::CC_ComboBox, &option,
                                                       QStyle::SC_ComboBoxEditField, this).width();
            int text = count() ? 0 : option.fontMetrics.horizontalAdvance(placeholderText());
            for (int i = 0; i < count(); ++i)
                text = std::max(text, option.fontMetrics.horizontalAdvance(itemText(i)));
            // Allow for LobbyComboBox's inset and a little space beside the arrow.
            size.rwidth() += std::max(0, text + 6 - field);
            return size;
        }
    };

    using ControllerSource = UserInterface::Dialog::UnifiedInputDialog::ControllerSource;

    // What each controller reads, as Input settings have it for the input
    // type in use. Looking lists USB devices, so it's done every two seconds
    // at most, and never on its own while a game runs, unless asked to look
    // again (opening the editor, after Input settings, at a match's start), or
    // a raphnet port's controller starts or stops answering.
    QElapsedTimer s_controllerSourcesAge;
    const std::array<ControllerSource, 4>& localControllerSources()
    {
        static std::array<ControllerSource, 4> sources;
        static unsigned raphnetPorts = 0;
        const unsigned raphnetPortsNow = CoreRaphnetRespondingPorts();
        if (!s_controllerSourcesAge.isValid() ||
            ((s_controllerSourcesAge.elapsed() > 2000 || raphnetPortsNow != raphnetPorts) && !CoreIsEmulationRunning()))
        {
            raphnetPorts = raphnetPortsNow;
            sources = UserInterface::Dialog::UnifiedInputDialog::DescribeControllers();
            s_controllerSourcesAge.start();
        }
        return sources;
    }

    void lookAtLocalControllersAgain()
    {
        s_controllerSourcesAge.invalidate();
    }

    bool localControllerNeedsGameCubeAdapter(const ControllerSource& source)
    {
        return source.key.startsWith(QStringLiteral("gamecube:"));
    }

    bool localControllerReady(int controller)
    {
        const ControllerSource& source = localControllerSources()[static_cast<size_t>(controller)];
        return source.on && source.connected && source.answering && source.bound;
    }

    // "Controller 2", with what keeps it from playing.
    QString localControllerLabel(int controller)
    {
        const ControllerSource& source = localControllerSources()[static_cast<size_t>(controller)];
        if (!source.on)
            return RollbackLobbyDialog::tr("Controller %1 (off)").arg(controller + 1);
        if (!source.connected || !source.answering)
            return RollbackLobbyDialog::tr("Controller %1 (unplugged)").arg(controller + 1);
        if (!source.bound)
            return source.keyboard ? RollbackLobbyDialog::tr("Controller %1 (no keys set)").arg(controller + 1) :
                RollbackLobbyDialog::tr("Controller %1 (no buttons set)").arg(controller + 1);
        return RollbackLobbyDialog::tr("Controller %1").arg(controller + 1);
    }

    // What it reads, in a sentence, and what to do when it can't play. Among
    // the controllers in use, those reading the same are named. Empty with an
    // input plugin of another kind, which decides for itself.
    QString localControllerDetail(int controller, const QSet<int>& inUse)
    {
        const auto& sources = localControllerSources();
        const ControllerSource& source = sources[static_cast<size_t>(controller)];
        if (source.name.isEmpty())
            return QString();
        if (!source.on)
            return RollbackLobbyDialog::tr("Controller %1 is off. Turn it on in Input settings: Enable Port, "
                                           "on Player %1's tab.").arg(controller + 1);
        // Only a GameCube adapter can be seen, not the controllers in it.
        if (!source.connected && localControllerNeedsGameCubeAdapter(source))
            return RollbackLobbyDialog::tr("Controller %1 reads %2, but no GameCube adapter was found. Plug one in "
                                           "(Wii U/Switch mode), or pick another in Input settings.")
                .arg(controller + 1).arg(source.name);
        if (!source.connected)
            return RollbackLobbyDialog::tr("Controller %1 reads %2, which isn't plugged in. Plug it in, "
                                           "or pick another in Input settings.").arg(controller + 1).arg(source.name);
        if (!source.answering)
            return RollbackLobbyDialog::tr("Controller %1 reads %2, but no controller answers there. Plug one in, "
                                           "or pick another port in Input settings.").arg(controller + 1).arg(source.name);
        if (!source.bound && source.keyboard)
            return RollbackLobbyDialog::tr("Controller %1 reads %2, but no keys are set. Set them in Input settings, "
                                           "on Player %1's tab.").arg(controller + 1).arg(source.name);
        if (!source.bound)
            return RollbackLobbyDialog::tr("Controller %1 reads %2, but no buttons are set. Set them in Input settings, "
                                           "on Player %1's tab.").arg(controller + 1).arg(source.name);
        QStringList same;
        for (int other = 0; other < static_cast<int>(sources.size()); ++other)
        {
            if (other != controller && inUse.contains(other) && !source.key.isEmpty() &&
                sources[static_cast<size_t>(other)].on && sources[static_cast<size_t>(other)].key == source.key)
                same.append(QString::number(other + 1));
        }
        if (same.isEmpty())
            return RollbackLobbyDialog::tr("Controller %1 reads %2.").arg(controller + 1).arg(source.name);
        return RollbackLobbyDialog::tr("Controller %1 reads %2, the same as controller %3.")
            .arg(controller + 1).arg(source.name, same.join(QStringLiteral(", ")));
    }
}

// The controllers this PC's players play on: the first is the owner's.
QSet<int> RollbackLobbyDialog::localControllersInUse(quint64 exceptUserId) const
{
    QSet<int> inUse{ 0 };
    for (const auto& player : m_client->localPlayers())
    {
        if (player.userId != exceptUserId)
            inUse.insert(player.controller);
    }
    return inUse;
}

void RollbackLobbyDialog::showRosterControllerNote()
{
    if (!m_rosterControllerNote)
        return;
    const int controller = m_rosterController->currentData().toInt();
    const QString detail = m_rosterController->count() > 0 ? localControllerDetail(controller, localControllersInUse(0)) : QString();
    m_rosterControllerNote->setText(detail);
    m_rosterControllerNote->setProperty("role", localControllerReady(controller) ? "muted" : "warn");
    m_rosterControllerNote->style()->unpolish(m_rosterControllerNote);
    m_rosterControllerNote->style()->polish(m_rosterControllerNote);
    m_rosterControllerNote->setVisible(!detail.isEmpty());
    placeRosterPopover();
}

void RollbackLobbyDialog::buildLocalRoster()
{
    m_rosterBox = new QWidget(m_playersTree->parentWidget());
    m_rosterBox->setObjectName("LocalRoster");
    auto* lay = new QVBoxLayout(m_rosterBox);
    lay->setContentsMargins(4, 3, 4, 5);
    lay->setSpacing(3);

    m_rosterRows = new QVBoxLayout;
    m_rosterRows->setContentsMargins(0, 0, 0, 0);
    m_rosterRows->setSpacing(2);
    lay->addLayout(m_rosterRows);

    // Adding one drops down under the top bar (placeRosterPopover), not here.
    auto* popover = new HeaderPopover(this);
    popover->setAnchor(m_rosterAdd);
    m_rosterEditor = popover;
    m_rosterEditor->setObjectName("LocalPlayerPopover");
    m_rosterEditor->setFont(LobbyTheme::uiFont(12));
    auto* editorLay = new QVBoxLayout(m_rosterEditor);
    editorLay->setContentsMargins(14, 12, 14, 12);
    editorLay->setSpacing(8);
    auto* title = new QLabel(tr("Add local player"), m_rosterEditor);
    title->setFont(LobbyTheme::uiFont(13, QFont::DemiBold));
    editorLay->addWidget(title);
    auto* about = new QLabel(tr("They join every room with you, on their own controller."), m_rosterEditor);
    about->setFont(LobbyTheme::uiFont(11));
    about->setProperty("role", "muted");
    about->setWordWrap(true);
    editorLay->addWidget(about);
    auto* fields = new QHBoxLayout;
    fields->setSpacing(6);
    m_rosterName = new QLineEdit(m_rosterEditor);
    m_rosterName->setObjectName("LocalPlayerName");
    m_rosterName->setFont(LobbyTheme::uiFont(12));
    m_rosterName->setPlaceholderText(tr("Name"));
    m_rosterName->setAccessibleName(tr("Name"));
    m_rosterName->setMaxLength(20);
    m_rosterName->setValidator(new QRegularExpressionValidator(LobbyConnectDialog::usernameCharacters(), m_rosterName));
    m_rosterController = new LocalControllerCombo(m_rosterEditor);
    m_rosterController->setObjectName("LocalPlayerController");
    m_rosterController->setFont(LobbyTheme::uiFont(11));
    m_rosterController->setMinimumHeight(m_rosterName->sizeHint().height());
    m_rosterController->setAccessibleName(tr("Controller"));
    m_rosterControllerSettings = new IconButton(QStringLiteral("settings-3-line"), 26, m_rosterEditor);
    m_rosterControllerSettings->setObjectName("LocalPlayerControllerSettings");
    m_rosterControllerSettings->setAccessibleName(tr("Controller settings"));
    fields->addWidget(m_rosterName, 1);
    fields->addWidget(m_rosterController);
    fields->addWidget(m_rosterControllerSettings);
    editorLay->addLayout(fields);

    m_rosterControllerNote = new QLabel(m_rosterEditor);
    m_rosterControllerNote->setObjectName("LocalPlayerControllerNote");
    m_rosterControllerNote->setFont(LobbyTheme::uiFont(11));
    m_rosterControllerNote->setProperty("role", "muted");
    m_rosterControllerNote->setWordWrap(true);
    m_rosterControllerNote->setVisible(false);
    editorLay->addWidget(m_rosterControllerNote);
    connect(m_rosterController, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            &RollbackLobbyDialog::showRosterControllerNote);

    m_rosterError = new QLabel(m_rosterEditor);
    m_rosterError->setFont(LobbyTheme::uiFont(11));
    m_rosterError->setProperty("role", "bad");
    m_rosterError->setWordWrap(true);
    m_rosterError->setVisible(false);
    editorLay->addWidget(m_rosterError);

    auto* buttons = new QHBoxLayout;
    buttons->setSpacing(6);
    buttons->addStretch(1);
    auto* cancel = new LobbyButton(tr("Cancel"), LobbyButton::Kind::Ghost, m_rosterEditor);
    cancel->setObjectName("LocalPlayerCancel");
    cancel->setButtonSize(LobbyButton::Size::Small);
    auto* confirm = new LobbyButton(tr("Add"), LobbyButton::Kind::Primary, m_rosterEditor);
    confirm->setObjectName("LocalPlayerConfirm");
    confirm->setButtonSize(LobbyButton::Size::Small);
    buttons->addWidget(cancel);
    buttons->addWidget(confirm);
    editorLay->addLayout(buttons);
    m_rosterEditor->setFixedWidth(332);
    m_rosterEditor->hide();

    m_rosterName->installEventFilter(this);
    connect(confirm, &QPushButton::clicked, this, &RollbackLobbyDialog::submitRosterEditor);
    connect(cancel, &QPushButton::clicked, this, &RollbackLobbyDialog::closeRosterEditor);
    // The idle Raphnet monitor may still be scanning when Input Settings closes.
    auto* scan = new QTimer(m_rosterEditor);
    connect(scan, &QTimer::timeout, this, [this]() {
        if (m_rosterEditor->isVisible() &&
            m_rosterController->property("responding").toUInt() != CoreRaphnetRespondingPorts())
            refreshRosterController(m_rosterController->currentData().toInt());
    });
    scan->start(500);
    // Queued: they open once the click is over.
    connect(m_rosterControllerSettings, &QToolButton::clicked, this,
            &RollbackLobbyDialog::openRosterControllerSettings, Qt::QueuedConnection);

    refreshLocalRoster();
}

// Controllers 2-4 that no other local player has. The first is the owner's.
void RollbackLobbyDialog::fillControllerCombo(QComboBox* combo, int current, quint64 exceptUserId) const
{
    QSet<int> taken;
    for (const auto& player : m_client->localPlayers())
    {
        if (player.userId != exceptUserId)
            taken.insert(player.controller);
    }
    const QSignalBlocker blocker(combo);
    combo->clear();
    const QSet<int> inUse = localControllersInUse(exceptUserId);
    for (int controller = 1; controller < kMaxPlayersOnPc; ++controller)
    {
        if (taken.contains(controller))
            continue;
        combo->addItem(localControllerLabel(controller), controller);
        // What it reads, on the list too.
        combo->setItemData(combo->count() - 1, localControllerDetail(controller, inUse), Qt::ToolTipRole);
    }
    combo->setCurrentIndex(std::max(0, combo->findData(current)));
}

void RollbackLobbyDialog::refreshRosterController(int current)
{
    m_rosterController->setProperty("responding", CoreRaphnetRespondingPorts());
    fillControllerCombo(m_rosterController, current > 0 ? current : nextFreeController(), 0);
    showRosterControllerNote();
}

// The next controller ready to play on (on, plugged in, and with something
// bound), or else the next one turned on, or else the next one free.
int RollbackLobbyDialog::nextFreeController() const
{
    QSet<int> taken;
    for (const auto& player : m_client->localPlayers())
        taken.insert(player.controller);
    int firstOn = -1;
    int firstFree = -1;
    for (int controller = 1; controller < kMaxPlayersOnPc; ++controller)
    {
        if (taken.contains(controller))
            continue;
        if (localControllerReady(controller))
            return controller;
        if (firstOn < 0 && localControllerSources()[static_cast<size_t>(controller)].on)
            firstOn = controller;
        if (firstFree < 0)
            firstFree = controller;
    }
    return firstOn >= 0 ? firstOn : firstFree;
}

QString RollbackLobbyDialog::nextRememberedLocalName() const
{
    QSettings s("RMG-K", "n02");
    for (const QString& name : s.value(kLocalNamesSetting).toStringList())
    {
        if (!m_client->users().isEmpty() && std::none_of(m_client->users().cbegin(), m_client->users().cend(),
                [&name](const LobbyClient::LobbyUser& u) { return u.username.compare(name, Qt::CaseInsensitive) == 0; }))
            return name;
    }
    return QString();
}

void RollbackLobbyDialog::openRosterEditor()
{
    m_rosterError->setVisible(false);
    m_rosterName->setText(nextRememberedLocalName());
    lookAtLocalControllersAgain();
    refreshRosterController(-1);
    // It drops down in the log's place. A click on the button has closed the
    // log already; a key press on it hasn't.
    if (m_challengeTray && m_challengeTray->isLogOpen())
        closeChallengeLog();
    showRosterEditor();
    m_rosterName->selectAll();
}

void RollbackLobbyDialog::showRosterEditor()
{
    const bool canOpen = m_inputSettingsAction && m_inputSettingsAction->isEnabled();
    m_rosterControllerSettings->setEnabled(canOpen);
    m_rosterControllerSettings->setToolTip(canOpen ? tr("Controller settings") : tr("Settings can't be opened right now."));
    placeRosterPopover(true);
    m_rosterEditor->show();
    m_rosterEditor->activateWindow();
    m_rosterName->setFocus(Qt::PopupFocusReason);
}

void RollbackLobbyDialog::openRosterControllerSettings()
{
    int controller = m_rosterController->currentData().toInt();
    if (controller < 1)
    {
        controller = 1;
        const auto& players = m_client->localPlayers();
        while (controller < kMaxPlayersOnPc - 1 && std::any_of(players.cbegin(), players.cend(),
               [controller](const auto& p) { return p.controller == controller; }))
            ++controller;
    }
    // A popup would stay over them and take their clicks.
    m_rosterEditor->hide();
    emit inputSettingsRequested(controller);

    // Controllers may be on or off now. The editor comes back as it was,
    // unless nobody can be added any more or its player has arrived.
    lookAtLocalControllersAgain();
    refreshLocalRoster();
    const auto& players = m_client->localPlayers();
    const QString name = m_rosterName->text().trimmed();
    if (!isVisible() || m_rosterAdd->isHidden() || !m_rosterAdd->isEnabled() ||
        std::any_of(players.cbegin(), players.cend(), [&name](const LobbyClient::LocalPlayer& player) { return player.name == name; }))
        return;
    activateWindow();
    refreshRosterController(controller);
    showRosterEditor();
}

void RollbackLobbyDialog::closeRosterEditor()
{
    m_rosterSubmittedName.clear();
    m_rosterEditor->hide();
    m_rosterError->setVisible(false);
}

// Where the challenge log drops down, its top right corner on the log's.
void RollbackLobbyDialog::placeRosterPopover(bool opening)
{
    if (!m_rosterEditor || !m_marquee || (!opening && !m_rosterEditor->isVisible()))
        return;
    m_rosterEditor->adjustSize();
    const QPoint corner = headerDropCorner();
    m_rosterEditor->move(mapToGlobal(QPoint(std::max(MARGIN_STAGE, corner.x() - m_rosterEditor->width()), corner.y())));
}

void RollbackLobbyDialog::submitRosterEditor()
{
    const int controller = m_rosterController->currentData().toInt();
    if (controller < 1)
        return;
    const QString name = m_rosterName->text().trimmed();
    if (name.size() < 2 || !LobbyConnectDialog::usernameFits(name))
    {
        onLocalPlayerFailed(name, QStringLiteral("invalid_name"));
        return;
    }
    m_rosterSubmittedName = name;
    m_client->addLocalPlayer(name, controller, m_currentRoomId);
}

void RollbackLobbyDialog::onLocalPlayerFailed(const QString& name, const QString& reason)
{
    Q_UNUSED(name);
    m_rosterSubmittedName.clear();
    QString why;
    if (reason == QStringLiteral("invalid_name"))
        why = tr("Names are 2 to 20 letters, numbers, or _ - . in one alphabet, at most 10 Japanese, "
                 "Chinese or Korean characters, and can't be offensive.");
    else if (reason == QStringLiteral("name_taken"))
        why = tr("Someone in the lobby already has that name.");
    else if (reason == QStringLiteral("too_many"))
        why = tr("One PC can have up to %1 players.").arg(kMaxPlayersOnPc);
    else if (reason == QStringLiteral("in_room"))
        why = tr("This server only supports adding local players outside a room.");
    else if (reason == QStringLiteral("full"))
        why = tr("This room is full.");
    else if (reason == QStringLiteral("already_started"))
        why = tr("You can only add a local player while the room is waiting.");
    else if (reason == QStringLiteral("peer_needs_update"))
        why = tr("Another player needs to update to support local players.");
    else if (reason == QStringLiteral("kicked_from_room"))
        why = tr("This player was kicked from the room.");
    else if (reason == QStringLiteral("searching"))
        why = tr("Stop searching to change who's playing on this PC.");
    else if (reason == QStringLiteral("too_fast"))
        why = tr("That's a lot of changes at once. Try again in a moment.");
    else
        why = tr("The lobby refused that (%1).").arg(reason);
    m_rosterError->setText(why);
    m_rosterError->setVisible(true);
    refreshLocalRoster();
    // Taller now, with the reason in it.
    placeRosterPopover();
}

void RollbackLobbyDialog::refreshRosterAdd()
{
    QString why;
    if (m_quickMatchActive)
        why = tr("Stop searching to change who's playing on this PC.");
    else if (m_currentRoomId != 0)
    {
        if (m_currentRoomState != "waiting" || matchTransportInProgress())
            why = tr("You can only add a local player while the room is waiting.");
        else if (m_roomSeatedCount >= m_roomMaxPlayers)
            why = tr("This room is full.");
    }
    m_rosterAdd->setEnabled(why.isEmpty());
    m_rosterAdd->setToolTip(why.isEmpty() ? tr("Add local player") : tr("Add local player") + QLatin1Char('\n') + why);
    if (m_rosterAdd->isHidden() || !why.isEmpty())
        m_rosterEditor->hide();
}

void RollbackLobbyDialog::refreshLocalRoster()
{
    if (!m_rosterBox || !m_client)
        return;

    const bool available = m_client->state() == LobbyClient::ConnectionState::Connected &&
        m_client->localPlayersSupported();
    const bool locked = m_currentRoomId != 0 || m_quickMatchActive;
    const QString lockedWhy = m_currentRoomId != 0
        ? tr("Leave the room to change who's playing on this PC.")
        : tr("Stop searching to change who's playing on this PC.");
    const auto& players = m_client->localPlayers();

    // The player the editor asked for has arrived: remember their name for next
    // time. The roster itself lasts only as long as the connection.
    if (!m_rosterSubmittedName.isEmpty() &&
        std::any_of(players.cbegin(), players.cend(), [this](const LobbyClient::LocalPlayer& player) {
            return player.name == m_rosterSubmittedName;
        }))
    {
        QSettings s("RMG-K", "n02");
        QStringList names = s.value(kLocalNamesSetting).toStringList();
        names.removeAll(m_rosterSubmittedName);
        names.prepend(m_rosterSubmittedName);
        s.setValue(kLocalNamesSetting, names.mid(0, 8));
        m_rosterSubmittedName.clear();
        m_rosterEditor->setVisible(false);
        m_rosterError->setVisible(false);
    }

    while (QLayoutItem* item = m_rosterRows->takeAt(0))
    {
        if (QWidget* widget = item->widget())
        {
            widget->hide();
            widget->deleteLater();
        }
        delete item;
    }
    for (const auto& player : players)
    {
        auto* row = new QWidget(m_rosterBox);
        auto* rowLay = new QHBoxLayout(row);
        rowLay->setContentsMargins(3, 0, 0, 0);
        rowLay->setSpacing(4);

        auto* name = new ElidedLabel(LobbyTheme::Role::Ink, row);
        name->setFont(LobbyTheme::uiFont(12));
        name->setText(player.name);
        rowLay->addWidget(name, 1);

        auto* combo = new LocalControllerCombo(row);
        combo->setFont(LobbyTheme::uiFont(11));
        fillControllerCombo(combo, player.controller, player.userId);
        combo->setEnabled(!locked);
        combo->setToolTip(locked ? lockedWhy : localControllerDetail(player.controller, localControllersInUse(player.userId)));
        const quint64 userId = player.userId;
        connect(combo, QOverload<int>::of(&QComboBox::activated), this, [this, combo, userId](int) {
            m_client->setLocalPlayerController(userId, combo->currentData().toInt());
        });
        rowLay->addWidget(combo);

        auto* remove = new IconButton(QStringLiteral("close-line"), 22, row);
        remove->setEnabled(!locked);
        remove->setToolTip(locked ? lockedWhy : tr("Remove %1 from this PC").arg(player.name));
        remove->setAccessibleName(tr("Remove %1 from this PC").arg(player.name));
        connect(remove, &QToolButton::clicked, this, [this, userId]() {
            m_client->removeLocalPlayer(userId);
        });
        rowLay->addWidget(remove);

        m_rosterRows->addWidget(row);
    }

    m_rosterAdd->setVisible(available && m_client->seatsOnThisPc() < kMaxPlayersOnPc);
    refreshRosterAdd();

    // Only the players added: adding one happens under the top bar's button.
    m_rosterBox->setVisible(available && !players.isEmpty());

    // Whether a room fits depends on how many are on this PC.
    if (m_rosterSeatsShown != m_client->seatsOnThisPc())
    {
        m_rosterSeatsShown = m_client->seatsOnThisPc();
        onRoomListChanged();
    }
}

void RollbackLobbyDialog::warnAboutLocalControllers()
{
    lookAtLocalControllersAgain();
    for (const auto& player : m_client->localPlayers())
    {
        const ControllerSource& source = localControllerSources()[static_cast<size_t>(player.controller)];
        if (!source.on)
            appendChatSystemLine(CHANNEL_ROOM,
                tr("%1 can't play yet: controller %2 is off. Turn it on in Input settings.")
                    .arg(player.name).arg(player.controller + 1),
                QStringLiteral("gamepad-line"), Role::Warn);
        else if (!source.connected && localControllerNeedsGameCubeAdapter(source))
            appendChatSystemLine(CHANNEL_ROOM,
                tr("%1 can't play yet: controller %2 reads %3, but no GameCube adapter was found.")
                    .arg(player.name).arg(player.controller + 1).arg(source.name),
                QStringLiteral("gamepad-line"), Role::Warn);
        else if (!source.connected)
            appendChatSystemLine(CHANNEL_ROOM,
                tr("%1 can't play yet: controller %2 reads %3, which isn't plugged in.")
                    .arg(player.name).arg(player.controller + 1).arg(source.name),
                QStringLiteral("gamepad-line"), Role::Warn);
        else if (!source.answering)
            appendChatSystemLine(CHANNEL_ROOM,
                tr("%1 can't play yet: controller %2 reads %3, but no controller answers there.")
                    .arg(player.name).arg(player.controller + 1).arg(source.name),
                QStringLiteral("gamepad-line"), Role::Warn);
        else if (!source.bound)
            appendChatSystemLine(CHANNEL_ROOM,
                source.keyboard ?
                    tr("%1 can't play yet: controller %2 has no keys set. Set them in Input settings.")
                        .arg(player.name).arg(player.controller + 1) :
                    tr("%1 can't play yet: controller %2 has no buttons set. Set them in Input settings.")
                        .arg(player.name).arg(player.controller + 1),
                QStringLiteral("gamepad-line"), Role::Warn);
    }
}

// ── Broadcaster ───────────────────────────────────────────────────────

void RollbackLobbyDialog::startBroadcast(quint64 matchId)
{
    if (m_broadcasting) return;
    if (!m_client->sendBroadcastBegin(matchId))
    {
        appendChatSystemLine(CHANNEL_ROOM,
            tr("Live Replay unavailable: the match settings are missing or too large to sync."));
        return;
    }
    m_broadcasting = true;
    m_broadcastMatchId = matchId;
    m_lastKeyframeRequestMs = 0; // request the first keyframe on the next drain tick
    // What sendBroadcastBegin just told the lobby, kept for this broadcast.
    // On demand, the first keyframe waits for the lobby to ask.
    m_keyframeOnDemand = m_client->broadcastKeyframeOnDemand();
    m_keyframeWanted = false;
    {
        QMutexLocker lock(&m_broadcastMutex);
        m_broadcastBuf.clear();
    }
    // The sink runs on the emulation thread; it only stages bytes (no Qt calls).
    n02::setRecordingStreamSink([this](const void* data, int len) {
        this->feedBroadcastBytes(data, len);
    });
    m_broadcastDrainTimer->start();
    emit liveReplayViewerCountChanged(0);
}

void RollbackLobbyDialog::stopBroadcast()
{
    if (!m_broadcasting) return;
    m_broadcasting = false;
    m_keyframeWanted = false; // nobody can join a stream that's ending
    // Stop new bytes, flush the tail, then tell the server.
    n02::setRecordingStreamSink(nullptr);
    if (m_broadcastDrainTimer)
        m_broadcastDrainTimer->stop();
    onBroadcastDrainTick(); // final flush of whatever the close-out wrote
    if (m_broadcastMatchId != 0)
        m_client->sendBroadcastEnd(m_broadcastMatchId);
    m_broadcastMatchId = 0;
    emit liveReplayViewerCountCleared();
    QMutexLocker lock(&m_broadcastMutex);
    m_broadcastBuf.clear();
}

void RollbackLobbyDialog::feedBroadcastBytes(const void* data, int len)
{
    // Emulation thread: stage bytes only, no Qt/network calls here.
    if (data == nullptr || len <= 0) return;
    QMutexLocker lock(&m_broadcastMutex);
    m_broadcastBuf.append(reinterpret_cast<const char*>(data), len);
}

void RollbackLobbyDialog::onBroadcastDrainTick()
{
    QByteArray chunk;
    {
        QMutexLocker lock(&m_broadcastMutex);
        chunk = m_broadcastBuf;   // COW share
        m_broadcastBuf.clear();   // detaches m_broadcastBuf, leaving chunk intact
    }
    if (m_broadcastMatchId == 0)
        return;

    if (!chunk.isEmpty())
    {
        // Stamp the broadcaster's live krec frame so spectators know the live
        // edge and can fast-forward to it. The drained chunk carries records up
        // to ~this frame, so it's the right "after this chunk" live position.
        m_client->sendBroadcastData(m_broadcastMatchId, chunk, n02::recordingFrameCount());
    }

    // Keep a recent, rollback-confirmed keyframe on the server so late viewers
    // start from a short tail instead of replaying from frame zero. The lobby
    // picks the interval (30 s by default), trading recurring upload cost against
    // a late viewer's headless fast-forward. Runs even when no krec chunk drained
    // this tick.
    const qint64 keyframeIntervalMs = m_client->broadcastKeyframeIntervalMs();
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    const bool keyframeUploadBusy = m_client->broadcastKeyframeUploadBusy();
    if (m_keyframeOnDemand)
    {
        // The lobby asks only when a viewer joins and its cached keyframe has
        // aged past the interval, so nothing is uploaded while nobody joins.
        // An ask that arrives mid-upload waits for it to finish, as the timer
        // does: a capture taken now would only wait in rmgk_gekko until then
        // and reach the lobby older.
        if (m_keyframeWanted && !keyframeUploadBusy)
        {
            rmgk_gekko::request_keyframe();
            m_keyframeWanted = false;
        }
    }
    else if (!keyframeUploadBusy &&
        (m_lastKeyframeRequestMs == 0 || nowMs - m_lastKeyframeRequestMs >= keyframeIntervalMs))
    {
        rmgk_gekko::request_keyframe();
        m_lastKeyframeRequestMs = nowMs;
    }
    std::vector<unsigned char> kf;
    int kfFrame = -1;
    if (!keyframeUploadBusy && rmgk_gekko::take_keyframe(kf, kfFrame) &&
        !kf.empty() && kfFrame >= 0)
    {
        m_client->sendBroadcastKeyframe(m_broadcastMatchId,
            QByteArray(reinterpret_cast<const char*>(kf.data()), static_cast<int>(kf.size())),
            kfFrame);
    }
    // The QByteArray above holds its own copy, so the engine can reuse this memory.
    rmgk_gekko::return_keyframe_buffer(kf);
}

// ── Spectator ─────────────────────────────────────────────────────────

void RollbackLobbyDialog::beginSpectate(quint64 matchId, const QString& gameName, const QString& romMd5)
{
    if (matchId == m_spectatingMatchId || matchId == m_pendingSpectate.matchId)
        return; // already watching it, or about to

    // Watch with the exact ROM the players use, matched by MD5 like joining a
    // room. Another build of the game (e.g. a different Smash Remix version) would
    // reject the match's keyframe and play its inputs on different game data,
    // which shows up as the wrong stage.
    QString romPath;
    if (!romMd5.isEmpty())
    {
        romPath = localRomPathForMd5(romMd5);
        if (romPath.isEmpty())
        {
            QMessageBox::warning(this, tr("ROM not found"),
                QString(tr("You don't have the ROM this match is using (%1).\n\n"
                        "Add it to your ROM directory and refresh the list, then try again."))
                    .arg(gameName));
            return;
        }
    }

    // Watching something else: that live replay closes first. Its shutdown
    // clears the settings the next stream brings, so the next one starts
    // only once it's gone.
    if (m_spectatingMatchId != 0 || m_pendingSpectate.matchId != 0)
    {
        m_pendingSpectate = PendingSpectate{matchId, gameName, romPath};
        if (m_spectatingMatchId != 0)
        {
            stopSpectating();
            emit spectateStreamClosed(QStringLiteral("switch"));
        }
        if (!m_localGameOpen)
            QTimer::singleShot(0, this, &RollbackLobbyDialog::startPendingSpectate);
        return;
    }

    launchSpectate(matchId, gameName, romPath);
}

void RollbackLobbyDialog::launchSpectate(quint64 matchId, const QString& gameName, const QString& romPath)
{
    m_spectatingMatchId = matchId;
    m_spectateStreamArmed = false; // wait for this subscribe's SPECTATE_BEGIN before accepting data
    m_mainStreamState = StreamViewer::State::Connecting;
    m_client->startSpectate(matchId);
    m_streamTitles.insert(matchId, streamTitle(matchId));
    // The main window's watch is the Spectators chat's until another is picked.
    m_chatStreamPick = 0;
    m_spectateChatLines.remove(matchId);
    setSpectatorChatVisible(true);
    refreshSpectateChatView(true);
    emit spectateLaunch(matchId, gameName, romPath);
    appendSpectateSystemLine(matchId, tr("Connecting to live replay…"), QStringLiteral("eye-line"));
    refreshWatchTracker();
    onRoomListChanged();
}

void RollbackLobbyDialog::startPendingSpectate()
{
    if (m_pendingSpectate.matchId == 0 || m_localGameOpen || m_spectatingMatchId != 0)
        return;
    const PendingSpectate next = m_pendingSpectate;
    m_pendingSpectate = PendingSpectate{};
    if (m_client->state() != LobbyClient::ConnectionState::Connected)
        return;
    launchSpectate(next.matchId, next.gameName, next.romPath);
}

void RollbackLobbyDialog::stopSpectating()
{
    if (m_spectatingMatchId == 0) return;
    const quint64 matchId = m_spectatingMatchId;
    m_client->stopSpectate(m_spectatingMatchId);
    m_spectatingMatchId = 0;
    m_spectateStreamArmed = false;
    m_spectateChatLines.remove(matchId);
    m_streamTitles.remove(matchId);
    refreshSpectatorChatAvailability();
    emit liveReplayViewerCountCleared();
    refreshWatchTracker();
    onRoomListChanged();
}

void RollbackLobbyDialog::setSpectatorChatVisible(bool visible)
{
    // Prefer Global when closing the spectator chat.
    if (!visible && m_chatTabs->currentTab() == kChatTabSpectators && !m_chatPanels.contains(kChatTabLobby))
        m_chatTabs->setCurrentTab(kChatTabLobby);
    setChatTabAvailable(kChatTabSpectators, visible);
    setChatUnread(kChatTabSpectators, 0);
    m_pendingMentions[kChatTabSpectators].clear();
    if (visible && !m_chatPanels.contains(kChatTabSpectators))
        m_chatTabs->setCurrentTab(kChatTabSpectators);
    refreshSpectateChatView();
    refreshSpectatorTab();
    refreshChatInput();
}

void RollbackLobbyDialog::refreshSpectatorChatAvailability()
{
    const bool needed = m_spectatingMatchId != 0 || m_playerChatMatchId != 0 ||
                        (m_viewerHost && m_viewerHost->count() > 0);
    if (needed != m_chatTabAvailable[kChatTabSpectators])
        setSpectatorChatVisible(needed);
    else
        refreshSpectateChatView();
}

LobbyClient::ManifestCheck RollbackLobbyDialog::checkSpectateManifest(quint64 matchId, const QByteArray& manifest) const
{
    const LobbyClient::LobbyRoomSummary room = m_watchRequests.value(matchId);
    return LobbyClient::checkManifest(manifest, romPathForMatch(room), m_acceptedContent.value(room.id));
}

void RollbackLobbyDialog::onSpectateBegan(quint64 matchId, const QByteArray& manifest)
{
    if (watchingStream(matchId) && checkSpectateManifest(matchId, manifest) == LobbyClient::ManifestCheck::NotAccepted)
    {
        // Asked about now, and watched with a yes.
        const LobbyClient::LobbyRoomSummary room = m_watchRequests.value(matchId);
        const bool newWindow = m_viewerHost->has(matchId);
        noteSentContent(room.id, room.romMd5, romPathForMatch(room), manifest);
        m_client->stopSpectate(matchId);
        onSpectateFailed(matchId, QStringLiteral("content_not_accepted"));
        askAboutContent(newWindow ? ContentUse::WatchInWindow : ContentUse::Watch, room.id);
        return;
    }
    if (m_viewerHost->has(matchId))
    {
        // Its window applies the manifest: cheats, saves and game options are
        // per process, and this one may be watching or playing something else.
        m_viewerHost->began(matchId, manifest);
        appendSpectateSystemLine(matchId, tr("Watching — buffering the match…"));
        if (m_client->spectatorChatSupported())
            appendSpectateSystemLine(matchId, tr("The players can read this chat too."), QStringLiteral("eye-line"));
        return;
    }
    if (matchId != m_spectatingMatchId) return;
    if (m_spectateStreamArmed) return;
    // Use the same parser and session-only cheat set as players, before any
    // replay input or keyframe can start emulation. An empty cheat set is valid;
    // a missing manifest is not safe to replay with local or leftover cheats.
    if (!m_client->applySpectateManifest(manifest))
    {
        m_client->stopSpectate(matchId);
        onSpectateFailed(matchId, QStringLiteral("invalid_manifest"));
        return;
    }
    // The session boundary: everything on the wire before this is leftover from a
    // prior watch of this same match. Arm the stream now; keyframe + tail follow.
    m_spectateStreamArmed = true;
    appendSpectateSystemLine(matchId, tr("Watching — buffering the match…"));
    if (m_client->spectatorChatSupported())
        appendSpectateSystemLine(matchId, tr("The players can read this chat too."), QStringLiteral("eye-line"));
}

void RollbackLobbyDialog::onSpectateData(quint64 matchId, const QByteArray& bytes, int liveFrame, qint64 offset)
{
    if (m_viewerHost->has(matchId))
    {
        m_viewerHost->data(matchId, bytes, liveFrame, offset);
        return;
    }
    if (matchId != m_spectatingMatchId) return;
    if (!m_spectateStreamArmed) return; // stale chunk from a previous watch — drop it
    emit spectateStreamData(bytes, liveFrame, offset);
}

void RollbackLobbyDialog::onSpectateKeyframe(quint64 matchId, int frame, const QByteArray& savestate)
{
    if (m_viewerHost->has(matchId))
    {
        m_viewerHost->keyframe(matchId, frame, savestate);
        return;
    }
    if (matchId != m_spectatingMatchId) return;
    if (!m_spectateStreamArmed) return; // stale keyframe from a previous watch — drop it
    emit spectateStreamKeyframe(frame, savestate);
}

void RollbackLobbyDialog::onSpectateEnded(quint64 matchId, const QString& reason)
{
    if (m_viewerHost->has(matchId))
    {
        // Its window says so for a moment, then closes (onViewerWindowClosed).
        m_viewerHost->ended(matchId, reason);
        appendSpectateSystemLine(matchId, tr("The live replay ended."));
        return;
    }
    if (matchId != m_spectatingMatchId) return;
    m_spectatingMatchId = 0; // server already ended it; don't echo SPECTATE_STOP
    m_spectateChatLines.remove(matchId);
    m_streamTitles.remove(matchId);
    refreshSpectatorChatAvailability();
    emit liveReplayViewerCountCleared();
    emit spectateStreamClosed(reason);
    refreshWatchTracker();
    onRoomListChanged();
}

QString RollbackLobbyDialog::spectateReasonText(const QString& reason, bool* known) const
{
    QString text;
    if (reason == QLatin1String("not_broadcasting"))
        text = tr("That live replay isn't available anymore.");
    else if (reason == QLatin1String("ended"))
        text = tr("That live replay just ended.");
    else if (reason == QLatin1String("invalid_manifest"))
        text = tr("The live replay's cheat settings are missing or invalid. The host and lobby server need to support spectator cheat sync.");
    else if (reason == QLatin1String("content_not_accepted"))
        text = tr("The match uses custom codes or patches you haven't accepted.");
    if (known != nullptr)
        *known = !text.isEmpty();
    return text.isEmpty() ? reason : text;
}

void RollbackLobbyDialog::onSpectateFailed(quint64 matchId, const QString& reason)
{
    if (m_viewerHost->has(matchId))
    {
        // Shown once here, not in a box per window. Nothing retries it: the
        // lobby counts every refused start against this PC.
        appendChatSystemLine(m_currentRoomId != 0 ? CHANNEL_ROOM : CHANNEL_LOBBY,
                             tr("Couldn't watch %1: %2").arg(m_streamTitles.value(matchId), spectateReasonText(reason)),
                             QStringLiteral("error-warning-line"), Role::Warn);
        m_viewerHost->close(matchId);
        return;
    }
    if (matchId != m_spectatingMatchId) return;
    m_spectatingMatchId = 0;
    m_spectateChatLines.remove(matchId);
    m_streamTitles.remove(matchId);
    refreshSpectatorChatAvailability();
    emit liveReplayViewerCountCleared();
    bool known = false;
    QString human = spectateReasonText(reason, &known);
    if (!known)
        human = tr("Couldn't watch: %1").arg(reason);
    // The question about it comes next (onSpectateBegan).
    if (reason != QLatin1String("content_not_accepted"))
        QMessageBox::information(this, tr("Live Replay"), human);
    emit spectateStreamClosed(reason);
    refreshWatchTracker();
    onRoomListChanged();
}

void RollbackLobbyDialog::onBroadcastViewerCount(quint64 matchId, int viewerCount)
{
    // Cards update in place, so audience changes keep the scroll position.
    onRoomListChanged();
    // A viewer window shows its own stream's audience.
    if (m_viewerHost->has(matchId))
        m_viewerHost->viewers(matchId, viewerCount);
    // Everyone in the broadcast match sees the count, and so does this window's viewer.
    if ((m_broadcasting && matchId == m_broadcastMatchId) || matchId == m_spectatingMatchId || matchId == m_currentMatchId)
        emit liveReplayViewerCountChanged(viewerCount);
}

// ── Viewer windows and the Watching strip ─────────────────────────────
//
// Watch (kWatchOpensViewerWindow; otherwise "Watch in New Window") plays a
// live replay in another copy of RMG-K (one game per process), fed by this
// window's lobby connection through StreamViewerHost. The strip under the top
// bar lists everything watched, the main window's watch included.

namespace
{
    // A game of this PC's own closes the viewer windows: an emulator running
    // behind a rollback match costs it frames. The one switch for that.
    constexpr bool kCloseViewerWindowsForOwnGame = true;
} // namespace

bool RollbackLobbyDialog::watchingStream(quint64 matchId) const
{
    return matchId != 0 && (matchId == m_spectatingMatchId || (m_viewerHost && m_viewerHost->has(matchId)));
}

bool RollbackLobbyDialog::isOwnMatch(const LobbyClient::LobbyRoomSummary& room) const
{
    // A late joiner's PC has seats but isn't playing until admission starts.
    if (m_currentRoomId != 0 && room.id == m_currentRoomId)
        return !(m_roomLateJoin && m_currentRoomState == "in_game" && m_outOfMatchUsers.contains(m_client->selfUserId()) &&
                 !matchTransportInProgress() && m_lateJoin.role == LateJoinRole::None);
    return room.matchId != 0 && (room.matchId == m_currentMatchId || room.matchId == m_lateJoin.matchId);
}

void RollbackLobbyDialog::refreshRoomWatchButton()
{
    if (!m_roomWatchBtn || !m_client)
        return;
    const auto room = m_client->rooms().constFind(m_currentRoomId);
    const bool show = room != m_client->rooms().constEnd() && room->broadcasting &&
                      room->matchId != 0 && !isOwnMatch(*room);
    m_roomWatchBtn->setVisible(show);
    if (show)
        m_roomWatchBtn->setText(watchingStream(room->matchId) ? tr("Bring to Front") : tr("Spectate"));
}

QString RollbackLobbyDialog::streamTitle(quint64 matchId) const
{
    for (const auto& room : m_client->rooms())
    {
        if (room.matchId == matchId)
            return room.playerNames.isEmpty() ? room.name : room.playerNames.join(tr(" vs "));
    }
    return m_streamTitles.value(matchId);
}

QString RollbackLobbyDialog::romPathForMatch(const LobbyClient::LobbyRoomSummary& room) const
{
    if (!room.romMd5.isEmpty())
        return localRomPathForMd5(room.romMd5);
    // A room without an MD5 goes by the game's name, as the main window would.
    for (auto it = m_roms.constBegin(); it != m_roms.constEnd(); ++it)
    {
        if (QString::fromStdString(it.value().GoodName).compare(room.romName, Qt::CaseInsensitive) == 0)
            return it.key();
    }
    return QString();
}

void RollbackLobbyDialog::openViewerWindow(const LobbyClient::LobbyRoomSummary& roomRef)
{
    // A copy: the message boxes below run an event loop.
    const LobbyClient::LobbyRoomSummary room = roomRef;
    if (m_viewerHost->count() >= StreamViewer::kMaxViewerWindows)
    {
        // Said, with the way out: never played in the main window unasked.
        QMessageBox::information(this, tr("Too many windows"), kWatchOpensViewerWindow
            ? tr("You can watch up to %1 live replays in windows of their own at once. Close one to open another, "
                 "or right-click the match to watch it in the main window.").arg(StreamViewer::kMaxViewerWindows)
            : tr("You can watch up to %1 live replays in windows of their own at once. Close one to open another.")
                .arg(StreamViewer::kMaxViewerWindows));
        return;
    }
    const QString romPath = romPathForMatch(room);
    if (romPath.isEmpty())
    {
        QMessageBox::warning(this, tr("ROM not found"),
            QString(tr("You don't have the ROM this match is using (%1).\n\n"
                    "Add it to your ROM directory and refresh the list, then try again."))
                .arg(room.romName));
        return;
    }
    // It would start this match in the main window once the game there closes.
    if (m_pendingSpectate.matchId == room.matchId)
        m_pendingSpectate = PendingSpectate{};

    const QString title = streamTitle(room.matchId);
    // Several games playing sound at once is noise: a new window starts
    // muted while anything else is audible.
    const bool mainAudible = CoreIsEmulationRunning() && !CoreIsVolumeMuted();
    const bool startMuted = mainAudible || m_viewerHost->anyAudible();
    QString error;
    if (!m_viewerHost->open(room.matchId, title, room.romName, romPath, startMuted, &error))
    {
        // Watch's window couldn't start at all (no pipe, no process): when the
        // main window is free, the match plays there instead, and the chat
        // says why.
        const bool mainFree = m_currentRoomId == 0 && m_spectatingMatchId == 0 && m_pendingSpectate.matchId == 0 &&
                              !m_localGameOpen && !CoreIsEmulationRunning();
        if (kWatchOpensViewerWindow && mainFree)
        {
            appendChatSystemLine(CHANNEL_LOBBY, tr("Watching %1 in the main window: %2")
                                                    .arg(title.toHtmlEscaped(), error.toHtmlEscaped()),
                                 QStringLiteral("error-warning-line"), Role::Warn);
            beginSpectate(room.matchId, room.romName, room.romMd5);
            return;
        }
        QMessageBox::warning(this, tr("Live Replay"), error);
        return;
    }
    m_client->startSpectate(room.matchId);
    m_streamTitles.insert(room.matchId, title);
    m_lastViewerStream = room.matchId;
    m_spectateChatLines.remove(room.matchId);
    const bool tabShown = m_chatTabAvailable[kChatTabSpectators];
    appendSpectateSystemLine(room.matchId, tr("Opening %1 in a window of its own…").arg(title),
                             QStringLiteral("external-link-line"));
    // The tab comes up (and is picked) when it's the first stream; otherwise
    // it stays on what it shows.
    if (!tabShown)
        setSpectatorChatVisible(true);
    else
        refreshSpectateChatView();
    refreshWatchTracker();
    onRoomListChanged();
}

void RollbackLobbyDialog::onViewerWindowClosed(quint64 matchId, const QString& failure)
{
    // Its window is gone, so the stream is too; the lobby may have ended it
    // already.
    if (m_client->isSpectating(matchId))
        m_client->stopSpectate(matchId);
    if (!failure.isEmpty())
    {
        appendChatSystemLine(m_currentRoomId != 0 ? CHANNEL_ROOM : CHANNEL_LOBBY,
                             tr("Couldn't watch %1: %2").arg(m_streamTitles.value(matchId), failure),
                             QStringLiteral("error-warning-line"), Role::Warn);
    }
    m_spectateChatLines.remove(matchId);
    if (matchId != m_spectatingMatchId)
        m_streamTitles.remove(matchId);
    if (m_chatStreamPick == matchId)
        m_chatStreamPick = 0;
    if (m_lastViewerStream == matchId)
        m_lastViewerStream = 0;
    refreshSpectatorChatAvailability();
    refreshWatchTracker();
    onRoomListChanged();
    if (const auto again = m_watchOnceClosed.constFind(matchId); again != m_watchOnceClosed.constEnd())
    {
        const auto [roomId, newWindow] = again.value();
        m_watchOnceClosed.erase(again);
        continueAfterContent(newWindow ? ContentUse::WatchInWindow : ContentUse::Watch, roomId, std::nullopt);
    }
}

void RollbackLobbyDialog::stopWatchingMatch(quint64 matchId)
{
    m_watchOnceClosed.remove(matchId);
    if (m_viewerHost->has(matchId))
    {
        // Off the stream at once; the window follows (onViewerWindowClosed).
        if (m_client->isSpectating(matchId))
            m_client->stopSpectate(matchId);
        m_viewerHost->close(matchId);
        return;
    }
    if (matchId != 0 && matchId == m_spectatingMatchId)
    {
        m_pendingSpectate = PendingSpectate{};
        emit spectateStreamClosed(QStringLiteral("stopped"));
    }
}

void RollbackLobbyDialog::focusStream(quint64 matchId)
{
    if (matchId != 0 && matchId == m_spectatingMatchId)
        emit mainStreamWindowRequested();
    else
        m_viewerHost->raise(matchId);
}

void RollbackLobbyDialog::ownGameStarting()
{
    if (!kCloseViewerWindowsForOwnGame || m_viewerHost->count() == 0)
        return;
    for (const auto& stream : m_viewerHost->streams())
        stopWatchingMatch(stream.matchId);
    appendChatSystemLine(m_currentRoomId != 0 ? CHANNEL_ROOM : CHANNEL_LOBBY,
                         tr("Your game is starting, so the live replay windows were closed: "
                            "games running in the background cost a rollback match frames."),
                         QStringLiteral("external-link-line"));
}

void RollbackLobbyDialog::setMainStreamState(StreamViewer::State state)
{
    if (m_mainStreamState == state)
        return;
    m_mainStreamState = state;
    refreshWatchTracker();
}

void RollbackLobbyDialog::setMainStreamMuted(bool muted)
{
    if (m_mainStreamMuted == muted)
        return;
    m_mainStreamMuted = muted;
    refreshWatchTracker();
}

void RollbackLobbyDialog::refreshWatchTracker()
{
    if (m_watchTracker == nullptr)
        return;
    QList<WatchEntryView> entries;
    const quint64 shown = chatStream();
    if (m_spectatingMatchId != 0)
    {
        WatchEntryView view;
        view.matchId = m_spectatingMatchId;
        view.title = m_streamTitles.value(m_spectatingMatchId, streamTitle(m_spectatingMatchId));
        const auto room = std::find_if(m_client->rooms().cbegin(), m_client->rooms().cend(),
            [this](const LobbyClient::LobbyRoomSummary& r) { return r.matchId == m_spectatingMatchId; });
        if (room != m_client->rooms().cend())
            view.game = room->romName;
        view.state = m_mainStreamState;
        view.muted = m_mainStreamMuted;
        view.mainWindow = true;
        view.selected = shown == m_spectatingMatchId;
        entries.append(view);
    }
    for (const auto& stream : m_viewerHost->streams())
    {
        WatchEntryView view;
        view.matchId = stream.matchId;
        view.title = stream.title;
        view.game = stream.game;
        view.state = stream.state;
        view.muted = stream.muted;
        view.selected = shown == stream.matchId;
        entries.append(view);
    }
    // Marking the chat's stream only means something with several to pick from.
    if (entries.size() < 2)
    {
        for (WatchEntryView& view : entries)
            view.selected = false;
    }
    m_watchTracker->setEntries(entries);
}

quint64 RollbackLobbyDialog::chatStream() const
{
    if (watchingStream(m_chatStreamPick))
        return m_chatStreamPick;
    // A player's own viewers come first: that chat is theirs to answer.
    if (m_playerChatLive && m_playerChatMatchId != 0)
        return m_playerChatMatchId;
    if (m_spectatingMatchId != 0)
        return m_spectatingMatchId;
    if (watchingStream(m_lastViewerStream))
        return m_lastViewerStream;
    const auto streams = m_viewerHost ? m_viewerHost->streams() : QList<StreamViewerHost::StreamInfo>();
    if (!streams.isEmpty())
        return streams.last().matchId;
    // A finished match's chat stays readable until the next.
    return m_playerChatMatchId;
}

void RollbackLobbyDialog::refreshSpectateChatView(bool reload)
{
    if (m_chatViewSpectate == nullptr)
        return;
    const quint64 stream = chatStream();
    if (stream != m_chatStreamShown || reload)
    {
        m_chatStreamShown = stream;
        m_chatViewSpectate->clear();
        // Clearing dropped the document's images; the lines need them back.
        for (auto it = m_chatIcons.constBegin(); it != m_chatIcons.constEnd(); ++it)
            m_chatViewSpectate->document()->addResource(QTextDocument::ImageResource, QUrl(it.key()), it.value());
        for (const QString& line : m_spectateChatLines.value(stream))
            m_chatViewSpectate->addLine(line);
        m_pendingMentions[kChatTabSpectators].clear();
        refreshMentionJump();
    }
    refreshSpectatorStrip();
    refreshSpectatorTab();
    refreshChatInput();
    refreshWatchTracker();
}

void RollbackLobbyDialog::appendSpectateChatLine(quint64 matchId, const QString& html)
{
    if (matchId == m_chatStreamShown)
    {
        appendChatLine(CHANNEL_SPECTATE, html);
        return;
    }
    // Another stream's: kept for when it's picked.
    QStringList& lines = m_spectateChatLines[matchId];
    lines.append(html);
    if (lines.size() > kSpectateChatKeep)
        lines.removeFirst();
}

void RollbackLobbyDialog::appendSpectateSystemLine(quint64 matchId, const QString& text, const QString& icon)
{
    appendSpectateChatLine(matchId, chatSystemLineHtml(text, icon, Role::Muted));
}

void RollbackLobbyDialog::abortMatchStart(const QString& reason)
{
    m_iceWaitingMatchId = 0;
    m_iceMatchDeadlineMs = 0;
    m_gameClosingMatchId = 0;
    m_gameClosingDeadlineMs = 0;
    if (!reason.isEmpty())
    {
        appendChatSystemLine(CHANNEL_ROOM, reason.toHtmlEscaped());
        CoreAddCallbackMessage(CoreDebugMessageType::Error, reason.toUtf8().constData());
    }

    const quint64 matchId = m_currentMatchId;
    m_awaitingEmulationStart = false;
    m_currentMatchId = 0;
    endLiveRollbackSettings();
    // a Kaillera or direct game would start with them
    CoreSetNetplayCheats({});
    if (m_client)
        m_client->setMatchTransportActive(false);
    emit liveReplayViewerCountCleared();

    // Cancel any launch the MainWindow may already be spinning up, and tell the
    // server the match is over so the room flips back to "waiting" for everyone
    // (a follow-up ROOM_STATE re-enables Start and clears the badge).
    emit closeMatchRequested();
    if (matchId != 0 && m_client)
        m_client->reportMatchFinished(matchId);
    updateRecordingControls();

    refreshStartButton();
    refreshRosterAdd();
}

void RollbackLobbyDialog::onMatchBegin(quint64 matchId, const QList<LobbyClient::LobbyMatchPeer>& peers)
{
    // The match takes over the window. Whatever is open there (a live replay
    // watched from inside the room, an offline game) closes first, and the
    // match waits until it's gone: a game closing after this point would
    // clear the pre-match settings and report this match as finished, leaving
    // us playing while the lobby shows us waiting to join.
    m_pendingSpectate = PendingSpectate{};
    ownGameStarting();
    const bool wasWatching = m_spectatingMatchId != 0;
    if (wasWatching)
    {
        stopSpectating();
        emit spectateStreamClosed(QStringLiteral("match_begin"));
    }
    if (m_localGameOpen)
    {
        const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
        if (m_gameClosingMatchId != matchId)
        {
            m_gameClosingMatchId = matchId;
            m_gameClosingDeadlineMs = nowMs + 10'000;
            if (!wasWatching)
                emit closeMatchRequested();
        }
        else if (nowMs >= m_gameClosingDeadlineMs)
        {
            m_currentMatchId = matchId;
            m_awaitingEmulationStart = true;
            abortMatchStart(tr("Match start failed: the game that was open didn't close."));
            return;
        }
        QTimer::singleShot(50, this, [this, matchId, peers]() {
            if (m_gameClosingMatchId == matchId)
                onMatchBegin(matchId, peers);
        });
        return;
    }
    m_gameClosingMatchId = 0;
    m_gameClosingDeadlineMs = 0;

    QString iceError;
    if (!m_client->allIcePeersConnected(peers, &iceError))
    {
        const bool unsupported = std::any_of(peers.cbegin(), peers.cend(), [this](const auto& peer) {
            return peer.peerId != m_client->selfUserId() && !peer.iceSupported;
        });
        const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
        if (m_iceWaitingMatchId != matchId)
        {
            m_iceWaitingMatchId = matchId;
            m_iceMatchDeadlineMs = nowMs + 15'000;
            appendChatSystemLine(CHANNEL_ROOM, tr("Negotiating direct ICE connections..."));
        }
        if (unsupported || nowMs >= m_iceMatchDeadlineMs)
        {
            m_currentMatchId = matchId;
            m_awaitingEmulationStart = true;
            m_iceWaitingMatchId = 0;
            m_iceMatchDeadlineMs = 0;
            abortMatchStart(unsupported
                ? tr("Match start failed: %1").arg(iceError)
                : tr("Match start failed: direct ICE negotiation timed out. No TURN relay is configured."));
            return;
        }
        QTimer::singleShot(100, this, [this, matchId, peers]() {
            if (m_iceWaitingMatchId == matchId)
                onMatchBegin(matchId, peers);
        });
        return;
    }
    m_iceWaitingMatchId = 0;
    m_iceMatchDeadlineMs = 0;
    m_gameClosingMatchId = 0;
    m_gameClosingDeadlineMs = 0;

    // The room's own chat only: starting a match isn't news for the lobby.
    const QString line = QString(tr("Match #%1 starting with %2 player(s)")).arg(matchId).arg(peers.size());
    appendChatSystemLine(CHANNEL_ROOM,  line);

    m_playingAlone = std::all_of(peers.cbegin(), peers.cend(), [this](const auto& peer) {
        return peer.peerId == m_client->selfUserId();
    });
    if (m_playingAlone && m_delayAuto && m_currentRoomDelay != 0)
    {
        m_currentRoomDelay = 0;
        setRoomDelayValue(0);
        m_client->updateLocalFrameDelay(0, true);
    }

    if (m_playingAlone && m_client->matchSeats() > 0)
        appendChatSystemLine(CHANNEL_ROOM, peers.size() > 1
            ? tr("Only this PC is playing for now. When someone joins the room, click Add to Game on their seat.")
            : tr("You're playing alone for now. When someone joins the room, click Add to Game on their seat."));
    warnAboutLocalControllers();

    m_currentMatchId = matchId;
    m_awaitingEmulationStart = true;
    m_lagStats->reset();
    m_lagStatsRoomId = m_currentRoomId;
    updateRecordingControls();

    // The engine follows these live values for the whole match. Seeding them
    // with the start values replaces anything left from an earlier match, and
    // a change made while the session is still starting applies once it runs.
    m_livePrediction = m_currentRoomPrediction;
    rmgk_gekko::set_live_local_delay(m_currentRoomDelay);
    rmgk_gekko::set_live_prediction_window(m_currentRoomPrediction);
    updateRollbackSettingControls();

    // MATCH_BEGIN follows ROOM_STATE. The local player can now drop the game.
    refreshStartButton();

    CoreAddCallbackMessage(CoreDebugMessageType::Info,
        QString("Rollback lobby MATCH_BEGIN: match=%1 peers=%2 self=%3 roomGame='%4' delay=%5 prediction=%6 transport=ice")
            .arg(matchId)
            .arg(peers.size())
            .arg(m_client->selfUserId())
            .arg(m_currentRoomGame)
            .arg(m_currentRoomDelay)
            .arg(m_currentRoomPrediction)
            .toUtf8().constData());

    const quint64 selfId = m_client->selfUserId();
    LobbyClient::LobbyMatchPeer local{};
    bool foundLocal = false;
    QStringList remotePeers;
    for (const auto& p : peers)
    {
        const QString peerLine = QString("Rollback lobby MATCH_BEGIN peer: user=%1 name='%2' slot=%3 public=%4:%5 local=%6 self=%7")
            .arg(p.userId)
            .arg(p.username)
            .arg(p.slot)
            .arg(p.publicIp)
            .arg(p.publicPort)
            .arg(p.localIp)
            .arg(p.userId == selfId ? 1 : 0);
        CoreAddCallbackMessage(CoreDebugMessageType::Info, peerLine.toUtf8().constData());

        if (p.userId == selfId)
        {
            local = p;
            foundLocal = true;
        }
    }
    if (!foundLocal)
    {
        abortMatchStart(tr("Match start failed: missing local peer."));
        return;
    }

    // Make this room's "Record locally" checkbox authoritative for the match, in
    // case another netplay dialog touched the shared flag since the box was built.
    if (m_recordCheck)
    {
        n02_kaillera_recording_enabled = m_recordCheck->isChecked();
    }
    if (m_rmgrRecordCheck)
    {
        CoreSetReplayRecordingForSession(m_rmgrRecordCheck->isChecked());
    }
    // (A late joiner never gets here; launchAsLateJoiner does the same.)

    // Who plays where. The match emulates every seat it was sized for, or up
    // to its highest occupied one (MainWindow sizes the session the same way).
    setMatchRoster(peers);
    m_matchPorts = m_client->matchSeats();
    for (const auto& p : peers)
        m_matchPorts = std::max(m_matchPorts, p.slot);

    // Capture seated player names (slot-indexed) for the .krec header, the same
    // way the p2p / kaillera paths fill recording_player_names before a recording
    // starts. MainWindow begins replay capture when it launches the match,
    // saving locally and/or streaming according to the two independent choices.
    {
        std::memset(recording_player_names, 0, sizeof(recording_player_names));
        for (const auto& p : peers)
        {
            if (p.slot >= 1 && p.slot <= 4)
            {
                n02::recordingSetPlayerName(p.slot - 1, p.username.toUtf8().constData());
            }
        }
    }

    const quint16 localPort = 0;

    QStringList localSeats;
    for (const auto& p : peers)
    {
        if (p.peerId == selfId)
        {
            if (p.userId != selfId)
                localSeats << QString("local=%1:%2").arg(p.slot).arg(m_client->localPlayerController(p.userId));
            continue;
        }

        const QString selectedLine = QString("Rollback lobby selected ICE peer: peerUser=%1 slot=%2")
            .arg(p.peerId).arg(p.slot);
        CoreAddCallbackMessage(CoreDebugMessageType::Info, selectedLine.toUtf8().constData());
        remotePeers << QString("%1,ice,%2").arg(p.slot).arg(p.peerId);
    }

    // Nobody on another PC is fine with other players on this one, or in a
    // match someone can join later.
    if (remotePeers.isEmpty() && localSeats.isEmpty() && m_client->matchSeats() == 0)
    {
        abortMatchStart(tr("Match start failed: missing remote peer."));
        return;
    }
    // A match open to late joiners emulates every seat the room has, so a
    // newcomer takes over an idle controller instead of changing the machine.
    remotePeers << QString("match=%1").arg(matchId);
    if (m_client->matchSeats() > 0)
        remotePeers << QString("seats=%1").arg(m_client->matchSeats());
    remotePeers << localSeats;

    const QString localRomFile = localRomPathForMd5(m_currentRoomMd5);
    if (localRomFile.isEmpty())
    {
        abortMatchStart(QString(tr("Match start failed: you don't have the ROM for %1.")).arg(m_currentRoomGame));
        return;
    }

    appendChatSystemLine(CHANNEL_ROOM, tr("Synchronizing pre-match settings..."));
    if (m_client->selfUserId() == m_currentRoomHostId)
    {
        // What this match is played with is decided here, from the room and
        // who's in the match: the room's game settings and what its preset
        // adds for this many players (every seat counts, the ones on the same
        // PC too), and the host's pick of save, or a blank save when those
        // settings need one. Late joiners get this match's manifest, so
        // neither changes until the next match.
        int players = 0;
        for (const auto& p : peers)
            players += p.slot >= 1 && p.slot <= 4 ? 1 : 0;
        const GameSettingsCatalog catalog = GameSettingsCatalog::forRom(m_currentRoomMd5);
        const QStringList roomIds = gameOptionIds(m_roomGameOptions);
        const QStringList matchIds = matchGameOptionIds(players);
        QStringList added;
        for (const QString& id : matchIds)
        {
            if (!roomIds.contains(id))
                added << id;
        }
        if (!added.isEmpty())
            CoreAddCallbackMessage(CoreDebugMessageType::Info,
                QString("Game settings: %1 with %2 players also turns on %3")
                    .arg(m_roomGameOptionsPreset.id).arg(players).arg(added.join(QStringLiteral(", ")))
                    .toUtf8().constData());
        const QStringList blankFor = catalog.blankSaveOptions(matchIds);
        std::optional<CoreNetplaySaveData> startingSave;
        if (m_roomSaveDataEnabled && m_hostSaveChoice)
            startingSave = blankFor.isEmpty() ? m_hostSaveChoice->Data : CoreNetplaySaveData();
        if (!blankFor.isEmpty())
            CoreAddCallbackMessage(CoreDebugMessageType::Info,
                QString("Save data: the match starts from a blank save (%1 need one)")
                    .arg(blankFor.join(QStringLiteral(", "))).toUtf8().constData());
        m_client->setPrematchSaveData(startingSave);

        // Checked against the ROM file about to boot, so an option that no
        // longer fits it stops the match here rather than on every player.
        std::vector<std::string> ids;
        for (const QString& id : matchIds)
            ids.push_back(id.toStdString());
        // A stage list is checked here, from the code the room shows, so what
        // every player sees is what the match plays. The manifest and the
        // replay carry the ids with that code; every client makes the patches
        // from its own pack.
        std::map<std::string, std::string> lists;
        const QMap<QString, QString> roomLists = roomGameOptionLists();
        for (auto it = roomLists.cbegin(); it != roomLists.cend(); ++it)
            lists[it.key().toStdString()] = it.value().toStdString();
        CoreNetplayGameOptions gameOptions;
        if (!CoreResolveGameOptions(localRomFile.toStdU32String(), m_currentRoomMd5.toStdString(), ids, lists, gameOptions))
        {
            abortMatchStart(tr("Match start failed: %1").arg(QString::fromStdString(CoreGetError())));
            return;
        }
        m_client->setPrematchGameOptions(std::move(gameOptions));

        // The game fixes this game may have, unless this PC turned them off.
        // Every player, late joiner and live viewer plays with the match's
        // choice from its manifest, whatever their own setting.
        const uint32_t gameFixes = CoreGetHostGameFixes(localRomFile.toStdU32String());
        if (gameFixes != 0)
            CoreAddCallbackMessage(CoreDebugMessageType::Info,
                QString("Game fixes: 0x%1 for this match").arg(gameFixes, 0, 16).toUtf8().constData());
        m_client->setPrematchGameFixes(gameFixes);

        // Custom codes the room doesn't show stay out: in Quick Match and on
        // older servers the other players can't be asked about them.
        readHostCodes();
        const QList<LobbyClient::LobbyGameOption> entries = hostCodeEntries(m_roomGameOptions.size());
        const bool leaveOutCodes = !m_hostCodes.isEmpty() &&
            (entries.isEmpty() || gameOptionIds(entries) != gameOptionIds(m_roomCustomCodes));
        if (leaveOutCodes)
            appendChatSystemLine(CHANNEL_ROOM, tr("Your custom GameShark codes are off for this match, because the "
                                                  "other players can't be asked about them."),
                                 QStringLiteral("error-warning-line"), Role::Warn);
        m_client->setPrematchLeaveOutCustomCodes(leaveOutCodes);
    }
    m_client->setAcceptedContent(m_acceptedContent.value(m_currentRoomId));
    QString prematchError;
    if (!m_client->syncPrematchManifest(peers, local.slot, m_currentRoomHostId,
                                        localRomFile, m_currentRoomMd5, prematchError))
    {
        abortMatchStart(prematchError.isEmpty() ? tr("Pre-match sync failed.") : prematchError);
        if (!m_client->refusedManifest().isEmpty())
        {
            noteSentContent(m_currentRoomId, m_currentRoomMd5, localRomFile, m_client->refusedManifest());
            askAboutRoomContent();
        }
        return;
    }
    // The match has none of what's still being asked about.
    if (const auto sent = m_sentContent.find(m_currentRoomId); sent != m_sentContent.end())
    {
        const QSet<QString> accepted = m_acceptedContent.value(m_currentRoomId);
        sent->items.removeIf([&accepted](const CustomContent::Item& item) { return !accepted.contains(item.Key); });
        refreshContentRequest();
    }
    appendChatSystemLine(CHANNEL_ROOM, tr("Pre-match sync complete."));
    // What each port has plugged in for this match (every PC emulates the
    // same), when a port has a pak.
    {
        CoreNetplayControllers controllers;
        if (CoreGetNetplayControllers(controllers))
        {
            QStringList paks;
            for (int port = 0; port < controllers.Ports && port < 4; ++port)
            {
                const CoreNetplayPak pak = controllers.Paks[static_cast<size_t>(port)];
                if (pak != CoreNetplayPak::None)
                    paks << tr("P%1 %2").arg(port + 1)
                                .arg(pak == CoreNetplayPak::Memory ? tr("Memory Pak (blank, not saved)") : tr("Rumble Pak"));
            }
            if (!paks.isEmpty())
                appendChatSystemLine(CHANNEL_ROOM, tr("Controller paks this match: %1.")
                                                       .arg(paks.join(QStringLiteral(", "))));
        }
        // A seat of this PC's whose pak the host didn't hear of in time
        // plays without one (and without rumble).
        for (const auto& [slot, pak] : m_client->prematchLatePaks())
            appendChatSystemLine(CHANNEL_ROOM, tr("P%1 has no %2 this match: the host didn't get it in time.")
                                                   .arg(slot)
                                                   .arg(pak == CoreNetplayPak::Memory ? tr("Memory Pak") : tr("Rumble Pak")));
    }
    beginMatchSave();

    // Share the exact settings just synced to the players. Arm the stream sink
    // before matchReady begins capture, leaving local recording independent.
    const bool iAmHostForBroadcast =
        (m_client && m_currentRoomHostId == m_client->selfUserId());
    if (iAmHostForBroadcast && m_broadcastCheck && m_broadcastCheck->isChecked())
    {
        startBroadcast(matchId);
    }

    rmgk_gekko::clear_external_socket();

    {
        char buf[640];
        std::snprintf(buf, sizeof(buf),
            "Lobby→matchReady: game='%s' peers=%d (%s) transport=ice slot=%d delay=%d pred=%d",
            m_currentRoomGame.toUtf8().constData(),
            int(remotePeers.size()),
            remotePeers.join("; ").toUtf8().constData(),
            local.slot,
            m_currentRoomDelay,
            m_currentRoomPrediction);
        CoreAddCallbackMessage(CoreDebugMessageType::Info, buf);
    }

    // Pacing isn't threaded through matchReady — the engine reads it from the
    // Rollback_PacingMode setting at session start. Set it from the room's value
    // here so the match definitively runs the host-selected model.
    CoreSettingsSetValue(SettingsID::Rollback_PacingMode, m_currentRoomPacing);

    // From this point until notifyEmulationFinished, the GekkoNet adapter owns
    // these established agents. Lobby disconnect/room cleanup is deferred so
    // signaling loss cannot tear down the peer-to-peer data plane.
    m_client->setMatchTransportActive(true);
    emit matchReady(m_currentRoomGame, localRomFile, remotePeers, int(localPort),
                    local.slot, m_currentRoomDelay, m_currentRoomPrediction);
}

#endif // NETPLAY

// ── Late join ─────────────────────────────────────────────────────────
//
// A room member outside the running match (they joined mid-match, or dropped
// out) can be added by the host. The hand-off moves every player to a new
// rollback session that includes them, without restarting anyone's game:
//
//   host    Add to Game → MATCH_ADMIT; the server starts the hand-off
//   host    sends the joiner the match's pre-match settings
//   joiner  boots the ROM, holds before its first real frame, connects to
//           every player, then reports ready
//   host    picks a cut frame ~1 s ahead and tells the players; everyone
//           stops there, where every earlier frame is final
//   host    sends the joiner its state at the cut, then go
//   all     continue from the cut in a session with the joiner
//
// Nobody's emulator restarts: the players freeze for as long as the state
// takes to reach the joiner, with a banner saying who is joining.

namespace
{
    // How far ahead of the host the cut lands. It must reach every player
    // through the lobby before they get there; a player already past it
    // aborts the join.
    constexpr int kLateJoinCutLeadFrames = 60;
    constexpr qint64 kLateJoinReadyTimeoutMs = 60'000;
    constexpr qint64 kLateJoinCutTimeoutMs = 15'000;
    constexpr qint64 kLateJoinStateTimeoutMs = 45'000;
    constexpr qint64 kLateJoinResumeTimeoutMs = 45'000;
}

QString RollbackLobbyDialog::lobbyUserName(quint64 userId) const
{
    if (m_client)
    {
        const auto it = m_client->users().constFind(userId);
        if (it != m_client->users().constEnd() && !it->username.isEmpty())
            return it->username;
    }
    for (const auto& peer : m_lateJoin.peers)
    {
        if (peer.userId == userId && !peer.username.isEmpty())
            return peer.username;
    }
    return QString::number(userId);
}

QString RollbackLobbyDialog::lobbyClientVersion(quint64 userId) const
{
    if (!m_client || userId == 0)
        return QString();
    const auto it = m_client->users().constFind(userId);
    if (it != m_client->users().constEnd() && !it->clientVersion.isEmpty())
        return it->clientVersion;
    // The lobby keeps the first 32 bytes of what HELLO said.
    if (userId == m_client->selfUserId())
        return QString::fromUtf8(QByteArray::fromStdString(CoreGetVersion()).left(32));
    return QString();
}

bool RollbackLobbyDialog::lateJoinOtherBuild(quint64 userId, quint64 peerId) const
{
    if (m_lateJoinOtherBuild.contains(peerId != 0 ? peerId : userId))
        return true;
    // The lobby compares the joining PC's build with the host's, as given at
    // HELLO. Unknown (a server that doesn't send versions) leaves it to the lobby.
    const QString theirs = lobbyClientVersion(peerId != 0 ? peerId : userId);
    const QString host = lobbyClientVersion(m_currentRoomHostId);
    return !theirs.isEmpty() && !host.isEmpty() && theirs != host;
}

bool RollbackLobbyDialog::selfOtherBuildThanHost() const
{
    return m_client && m_currentRoomHostId != 0 && m_currentRoomHostId != m_client->selfUserId() &&
           lateJoinOtherBuild(m_client->selfUserId(), m_client->selfUserId());
}

QString RollbackLobbyDialog::lateJoinNames() const
{
    QStringList names;
    for (const auto& joiner : m_lateJoin.joiners)
        names << joiner.username;
    if (names.size() < 2)
        return m_lateJoin.joiner.username;
    const QString last = names.takeLast();
    return tr("%1 and %2").arg(names.join(QStringLiteral(", ")), last);
}

QString RollbackLobbyDialog::lateJoinBanner() const
{
    if (m_lateJoin.reseat)
        return tr("Swapping P%1 and P%2").arg(m_lateJoin.slotA).arg(m_lateJoin.slotB);
    return m_lateJoin.joiners.size() > 1
        ? tr("%1 are joining the game").arg(lateJoinNames())
        : tr("%1 is joining the game").arg(lateJoinNames());
}

void RollbackLobbyDialog::setMatchRoster(const QList<LobbyClient::LobbyMatchPeer>& peers, const QSet<quint64>& left)
{
    m_matchRoster.clear();
    for (const auto& peer : peers)
    {
        if (peer.slot >= 1 && peer.slot <= 4 && !left.contains(peer.userId))
            m_matchRoster.insert(peer.userId, MatchSeat{ peer.peerId, peer.slot });
    }
}

// ── Port swap ──
// The host drags a player of the running match onto another seat. The server
// starts a hand-off without a joiner (MATCH_RESEAT_BEGIN): the host picks a
// cut, everyone stops there, and on go each PC moves to a new session in which
// the players sit on their new ports. The game itself carries on unchanged, so
// whoever moves takes over what the port's controller was doing.

void RollbackLobbyDialog::requestReseat(int fromSlot, int toSlot)
{
    if (!m_client || m_currentMatchId == 0)
        return;
    const auto refuse = [this](const QString& why) {
        appendChatSystemLine(CHANNEL_ROOM, tr("Can't swap ports: %1.").arg(why));
    };
    if (!m_emulationActive)
    {
        refuse(tr("your game isn't running yet"));
        return;
    }
    if (m_lateJoin.role != LateJoinRole::None || m_admitRequestedUserId != 0 || m_reseatRequested)
    {
        refuse(tr("players are already being added or moved"));
        return;
    }
    if (m_matchPorts > 0 && (fromSlot > m_matchPorts || toSlot > m_matchPorts))
    {
        refuse(tr("this match only has %n port(s)", nullptr, m_matchPorts));
        return;
    }
    const bool anyPlaying = (fromSlot >= 1 && fromSlot <= 4 && m_seats[fromSlot - 1].inMatch) ||
        (toSlot >= 1 && toSlot <= 4 && m_seats[toSlot - 1].inMatch);
    if (!anyPlaying)
    {
        refuse(tr("nobody playing would move"));
        return;
    }
    m_reseatRequested = true;
    m_client->sendMatchReseat(m_currentMatchId, fromSlot, toSlot);
    appendChatSystemLine(CHANNEL_ROOM, tr("Swapping P%1 and P%2…").arg(fromSlot).arg(toSlot));
    refreshAdmitButtons();
}

void RollbackLobbyDialog::onMatchReseatFailed(quint64 matchId, const QString& reason)
{
    Q_UNUSED(matchId);
    m_reseatRequested = false;
    QString why;
    if (reason == QStringLiteral("admit_busy"))
        why = tr("players are already being added or moved");
    else if (reason == QStringLiteral("reseat_unsupported"))
        why = tr("someone in the match has an RMG-K that can't swap ports mid-game");
    else if (reason == QStringLiteral("invalid_slots"))
        why = tr("those ports can't be swapped in this match");
    else if (reason == QStringLiteral("not_authorized"))
        why = tr("only the host can swap ports");
    else
        why = reason;
    appendChatSystemLine(CHANNEL_ROOM, tr("Couldn't swap ports: %1.").arg(why));
    refreshAdmitButtons();
}

void RollbackLobbyDialog::onMatchReseatBegin(quint64 matchId, quint64 admitId, int epoch, int seats,
                                             quint64 hostId, int slotA, int slotB,
                                             const QList<LobbyClient::LobbyMatchPeer>& peers)
{
    m_reseatRequested = false;
    const quint64 selfId = m_client ? m_client->selfUserId() : 0;
    if (selfId == 0 || m_lateJoin.role != LateJoinRole::None)
        return;
    if (matchId != m_currentMatchId || !m_emulationActive || rmgk_gekko::current_frame() < 0)
    {
        // The lobby counts us in the match, but our game can't stop at a cut.
        if (m_client)
            m_client->sendAdmitStep(matchId, admitId, QStringLiteral("abort"), 0, false,
                                    QStringLiteral("not_running"));
        return;
    }

    m_lateJoin = LateJoin{};
    m_lateJoin.role = hostId == selfId ? LateJoinRole::Host : LateJoinRole::Player;
    m_lateJoin.reseat = true;
    m_lateJoin.slotA = slotA;
    m_lateJoin.slotB = slotB;
    m_lateJoin.matchId = matchId;
    m_lateJoin.admitId = admitId;
    m_lateJoin.epoch = epoch;
    m_lateJoin.seats = seats;
    m_lateJoin.hostId = hostId;
    m_lateJoin.peers = peers;
    m_lateJoin.startedMs = QDateTime::currentMSecsSinceEpoch();
    if (seats > 0)
        m_matchPorts = seats;

    if (!m_lateJoinTimer)
    {
        m_lateJoinTimer = new QTimer(this);
        m_lateJoinTimer->setInterval(16);
        connect(m_lateJoinTimer, &QTimer::timeout, this, &RollbackLobbyDialog::onLateJoinTick);
    }
    m_lateJoinTimer->start();
    CoreAddCallbackMessage(CoreDebugMessageType::Info,
        QString("Rollback port swap begin: match=%1 admit=%2 epoch=%3 seats=%4 a=%5 b=%6 role=%7")
            .arg(matchId).arg(admitId).arg(epoch).arg(seats).arg(slotA).arg(slotB)
            .arg(static_cast<int>(m_lateJoin.role)).toUtf8().constData());

    if (m_lateJoin.role == LateJoinRole::Host)
        armLateJoinCut();
    if (m_lateJoin.role != LateJoinRole::None)
        refreshAdmitButtons();
}

LobbySeatLayout RollbackLobbyDialog::reseatLayout() const
{
    LobbySeatLayout layout;
    layout.swapA = m_lateJoin.slotA;
    layout.swapB = m_lateJoin.slotB;
    const quint64 selfId = m_client ? m_client->selfUserId() : 0;
    for (const auto& peer : m_lateJoin.peers)
    {
        if (m_lateJoin.left.contains(peer.userId))
            continue;
        if (peer.userId == selfId)
            layout.localPlayer = peer.slot;
        else if (peer.peerId == selfId)
            layout.extraLocals.push_back({ peer.slot, m_client->localPlayerController(peer.userId) });
    }
    return layout;
}

void RollbackLobbyDialog::applyReseatRoster()
{
    // The replay header was written when the match began, so the replay and
    // its live viewers learn the new names from port change records. A port
    // left empty is cleared rather than dropped: a drop of the recording's
    // own port would end its playback.
    for (const int slot : { m_lateJoin.slotA, m_lateJoin.slotB })
    {
        if (slot < 1 || slot > 4)
            continue;
        QString name;
        for (const auto& peer : m_lateJoin.peers)
        {
            if (peer.slot == slot && !m_lateJoin.left.contains(peer.userId))
                name = peer.username;
        }
        CoreMatchReportSetPlayer(m_lateJoin.epoch, slot, name.toStdString());
        n02::recordingSetPlayerName(slot - 1, name.toUtf8().constData());
        n02::recordingQueuePortChange(slot, recording_player_names[slot - 1], true);
    }
    setMatchRoster(m_lateJoin.peers, m_lateJoin.left);
    emit portLabelsChanged();
}

void RollbackLobbyDialog::onAdmitClicked(quint64 userId)
{
    if (!m_client || m_currentMatchId == 0 || !m_emulationActive ||
        m_lateJoin.role != LateJoinRole::None)
        return;
    for (const auto& seat : m_seats)
    {
        if (seat.userId == userId && lateJoinOtherBuild(seat.userId, seat.peerId))
            return;
    }
    m_admitRequestedUserId = userId;
    m_client->sendMatchAdmit(m_currentMatchId, userId);
    appendChatSystemLine(CHANNEL_ROOM, tr("Adding %1 to the game…").arg(lobbyUserName(userId)));
    refreshAdmitButtons();
}

void RollbackLobbyDialog::onMatchAdmitFailed(quint64 matchId, quint64 userId, const QString& reason)
{
    Q_UNUSED(matchId);
    m_admitRequestedUserId = 0;
    const QString name = lobbyUserName(userId);
    QString why;
    if (reason == QStringLiteral("version_mismatch"))
    {
        why = tr("they're on a different RMG-K version");
        // That won't change while they're here, so their Add to Game stays off.
        quint64 pc = userId;
        for (const auto& seat : m_seats)
        {
            if (seat.userId == userId && seat.peerId != 0)
                pc = seat.peerId;
        }
        m_lateJoinOtherBuild.insert(pc);
    }
    else if (reason == QStringLiteral("admit_busy"))
        why = tr("another player is joining right now");
    else if (reason == QStringLiteral("late_join_unsupported"))
        why = tr("this match or their RMG-K can't add players mid-game");
    else if (reason == QStringLiteral("not_waiting"))
        why = tr("they're not waiting to join any more");
    else
        why = tr("something went wrong (%1)").arg(reason);
    appendChatSystemLine(CHANNEL_ROOM, tr("Couldn't add %1: %2.").arg(name, why));
    refreshAdmitButtons();
}

void RollbackLobbyDialog::onMatchAdmitBegin(quint64 matchId, quint64 admitId, int epoch, int seats,
                                            quint64 hostId, const LobbyClient::LobbyMatchPeer& joiner,
                                            const QList<LobbyClient::LobbyMatchPeer>& joiners,
                                            const QList<LobbyClient::LobbyMatchPeer>& peers)
{
    const quint64 selfId = m_client ? m_client->selfUserId() : 0;
    if (selfId == 0 || m_lateJoin.role != LateJoinRole::None)
        return;

    m_lateJoin = LateJoin{};
    m_lateJoin.matchId = matchId;
    m_lateJoin.admitId = admitId;
    m_lateJoin.epoch = epoch;
    m_lateJoin.seats = seats;
    m_lateJoin.hostId = hostId;
    m_lateJoin.joiner = joiner;
    m_lateJoin.joiners = joiners;
    m_lateJoin.peers = peers;
    m_lateJoin.startedMs = QDateTime::currentMSecsSinceEpoch();
    m_admitRequestedUserId = 0;

    if (joiner.userId == selfId)
    {
        m_lateJoin.role = LateJoinRole::Joiner;
        ownGameStarting();
        // The game is about to take over the window. Whatever is open there
        // (say, a live replay of this match) closes first: its shutdown
        // clears the match settings the host sends, so they wait until it's gone.
        if (m_spectatingMatchId != 0)
        {
            stopSpectating();
            emit spectateStreamClosed(QStringLiteral("late_join"));
        }
        else if (m_localGameOpen)
        {
            emit closeMatchRequested();
        }
        for (const auto& peer : peers)
            m_client->ensureIcePeer(peer.peerId);
        appendChatSystemLine(CHANNEL_ROOM, tr("The host is adding you to the game…"));
    }
    else if (matchId == m_currentMatchId && m_emulationActive)
    {
        m_lateJoin.role = hostId == selfId ? LateJoinRole::Host : LateJoinRole::Player;
        m_client->ensureIcePeer(joiner.userId);
        if (m_lateJoin.role == LateJoinRole::Host)
        {
            // The joiner applies the same pre-match settings every player
            // started with before booting.
            if (m_client->prematchManifest().isEmpty())
            {
                abortLateJoin(QStringLiteral("manifest_missing"), true);
                return;
            }
            m_client->sendAdmitBlob(matchId, admitId, QStringLiteral("manifest"),
                                    m_client->prematchManifest());
        }
        else
        {
            appendChatSystemLine(CHANNEL_ROOM, tr("The host is adding %1 to the game…").arg(lateJoinNames()));
        }
        // The overlay font has no "…" glyph.
        emit overlayMessage(lateJoinBanner() + QStringLiteral("..."));
    }
    else
    {
        return;
    }

    if (!m_lateJoinTimer)
    {
        m_lateJoinTimer = new QTimer(this);
        m_lateJoinTimer->setInterval(16);
        connect(m_lateJoinTimer, &QTimer::timeout, this, &RollbackLobbyDialog::onLateJoinTick);
    }
    m_lateJoinTimer->start();
    refreshAdmitButtons();
    CoreAddCallbackMessage(CoreDebugMessageType::Info,
        QString("Rollback late join begin: match=%1 admit=%2 epoch=%3 seats=%4 joiner=%5 slot=%6 role=%7")
            .arg(matchId).arg(admitId).arg(epoch).arg(seats).arg(joiner.userId).arg(joiner.slot)
            .arg(static_cast<int>(m_lateJoin.role)).toUtf8().constData());
}

void RollbackLobbyDialog::onMatchAdmitStep(quint64 matchId, quint64 admitId, quint64 fromUserId,
                                           const QString& step, int frame, bool ok, const QString& reason)
{
    if (m_lateJoin.role == LateJoinRole::None || matchId != m_lateJoin.matchId ||
        admitId != m_lateJoin.admitId)
        return;

    CoreAddCallbackMessage(CoreDebugMessageType::Info,
        QString("Rollback late join step: %1 from=%2 frame=%3 ok=%4 reason=%5")
            .arg(step).arg(fromUserId).arg(frame).arg(ok ? 1 : 0).arg(reason).toUtf8().constData());

    if (step == QStringLiteral("abort"))
    {
        abortLateJoin(reason, false);
        return;
    }

    switch (m_lateJoin.role)
    {
    case LateJoinRole::Host:
        if (step == QStringLiteral("ready") && fromUserId == m_lateJoin.joiner.userId)
        {
            m_lateJoin.readyMs = QDateTime::currentMSecsSinceEpoch();
        }
        else if (step == QStringLiteral("cut_ready"))
        {
            if (!ok)
            {
                abortLateJoin(QStringLiteral("cut_passed"), true);
                return;
            }
            m_lateJoin.awaitingCut.remove(fromUserId);
        }
        break;

    case LateJoinRole::Player:
        if (step == QStringLiteral("cut") && frame > 0 && m_lateJoin.cutFrame < 0)
        {
            // A new player changes who the worst connection is; a swap doesn't.
            if (m_delayAuto && !m_lateJoin.reseat)
                applyLocalFrameDelay(true);
            m_lateJoin.cutFrame = frame;
            m_lateJoin.cutSentMs = QDateTime::currentMSecsSinceEpoch();
            rmgk_gekko::arm_admit_cut(frame, false);
            emit overlayCenterMessage(lateJoinBanner());
        }
        else if (step == QStringLiteral("go") && m_lateJoin.cutFrame > 0 && !m_lateJoin.released)
        {
            if (m_lateJoin.reseat)
            {
                const LobbySeatLayout layout = reseatLayout();
                if (layout.localPlayer == 0)
                {
                    abortLateJoin(QStringLiteral("bad_layout"), true);
                    return;
                }
                rmgk_gekko::release_admit_cut(lateJoinRemotes(), m_lateJoin.epoch, &layout);
            }
            else
            {
                rmgk_gekko::release_admit_cut(lateJoinRemotes(), m_lateJoin.epoch);
            }
            m_lateJoin.released = true;
            m_lateJoin.releasedMs = QDateTime::currentMSecsSinceEpoch();
            if (m_lateJoin.reseat)
                applyReseatRoster();
            else
                applyLateJoinRoster();
        }
        break;

    case LateJoinRole::Joiner:
        if (step == QStringLiteral("go"))
        {
            m_lateJoin.released = true;
            m_lateJoin.releasedMs = QDateTime::currentMSecsSinceEpoch();
        }
        break;

    default:
        break;
    }
}

void RollbackLobbyDialog::onMatchAdmitBlob(quint64 matchId, quint64 admitId, const QString& step,
                                           const QByteArray& raw, const QByteArray& zlib)
{
    if (m_lateJoin.role != LateJoinRole::Joiner || matchId != m_lateJoin.matchId ||
        admitId != m_lateJoin.admitId)
        return;

    if (step == QStringLiteral("manifest") && !m_lateJoin.launched)
    {
        if (raw.isEmpty())
        {
            abortLateJoin(QStringLiteral("manifest_failed"), true);
            return;
        }
        // The tick launches once the game that was open has closed.
        m_lateJoin.manifest = raw;
        if (!m_localGameOpen)
            launchAsLateJoiner();
    }
    else if (step == QStringLiteral("state") && m_lateJoin.launched)
    {
        if (raw.isEmpty())
        {
            abortLateJoin(QStringLiteral("state_failed"), true);
            return;
        }
        m_lateJoin.stateReceived = true;
        // This player's replay starts from this state, kept as it came:
        // compressed. Before the game has it, so the replay is ready when
        // the game loads it.
        const QByteArray stream = !zlib.isEmpty() ? zlib : qCompress(raw, 6).mid(int(sizeof(quint32)));
        n02::recordingSetJoinState(stream.constData(), size_t(stream.size()), uint32_t(raw.size()));
        rmgk_gekko::provide_join_state(std::vector<unsigned char>(raw.cbegin(), raw.cend()));
    }
}

void RollbackLobbyDialog::launchAsLateJoiner()
{
    if (LobbyClient::checkManifest(m_lateJoin.manifest, localRomPathForMd5(m_currentRoomMd5),
                                   m_acceptedContent.value(m_currentRoomId)) == LobbyClient::ManifestCheck::NotAccepted)
    {
        noteSentContent(m_currentRoomId, m_currentRoomMd5, localRomPathForMd5(m_currentRoomMd5), m_lateJoin.manifest);
        abortLateJoin(QStringLiteral("content_not_accepted"), true);
        askAboutRoomContent();
        return;
    }
    m_lateJoin.staged = true;
    if (!m_client->applySpectateManifest(m_lateJoin.manifest))
    {
        abortLateJoin(QStringLiteral("manifest_failed"), true);
        return;
    }
    // The match's game options come as ids: this client's pack makes their
    // patches now, so a joiner without one says which instead of failing
    // as the game boots.
    CoreNetplayGameOptions gameOptions = CoreGetNetplayGameOptions();
    if (!CoreResolveNetplayGameOptions(m_currentRoomMd5.toStdString(), gameOptions, false))
    {
        appendChatSystemLine(CHANNEL_ROOM, QString::fromStdString(CoreGetError()));
        abortLateJoin(QStringLiteral("game_options"), true);
        return;
    }
    CoreSetNetplayGameOptions(gameOptions);
    beginMatchSave();

    const quint64 selfId = m_client->selfUserId();
    const QString romFile = localRomPathForMd5(m_currentRoomMd5);
    if (romFile.isEmpty())
    {
        appendChatSystemLine(CHANNEL_ROOM, tr("You don't have the ROM for %1.").arg(m_currentRoomGame));
        abortLateJoin(QStringLiteral("rom_missing"), true);
        return;
    }
    // as syncPrematchManifest: a host too old to send this ROM's settings
    CoreNetplayRomSettings hostSettings;
    if (!CoreGetNetplayRomSettings(hostSettings) && CoreRomNeedsHostSettings(romFile.toStdU32String()))
    {
        appendChatSystemLine(CHANNEL_ROOM, tr("The host's RMG-K is too old for this game. Ask them to update."));
        abortLateJoin(QStringLiteral("manifest_failed"), true);
        return;
    }

    // This room's "Record session" switch decides whether the joiner's replay is
    // saved, as onMatchBegin does for those who start the match. It starts
    // from the state the joiner joins with (see onMatchAdmitBlob).
    if (m_recordCheck)
        n02_kaillera_recording_enabled = m_recordCheck->isChecked();
    // The match they join isn't in a .rmgr, but later ones in the session are.
    if (m_rmgrRecordCheck)
        CoreSetReplayRecordingForSession(m_rmgrRecordCheck->isChecked());

    // The same session description a MATCH_BEGIN produces, plus the seat
    // count and the session this join opens.
    QStringList remotePeers;
    std::memset(recording_player_names, 0, sizeof(recording_player_names));
    for (const auto& peer : m_lateJoin.peers)
    {
        if (peer.slot >= 1 && peer.slot <= 4 && !m_lateJoin.left.contains(peer.userId))
        {
            n02::recordingSetPlayerName(peer.slot - 1, peer.username.toUtf8().constData());
        }
        if (peer.peerId != selfId)
            remotePeers << QString("%1,ice,%2").arg(peer.slot).arg(peer.peerId);
        else if (peer.userId != selfId)
            remotePeers << QString("local=%1:%2").arg(peer.slot).arg(m_client->localPlayerController(peer.userId));
    }
    remotePeers << QString("match=%1").arg(m_lateJoin.matchId)
                << QString("seats=%1").arg(m_lateJoin.seats)
                << QString("join=%1").arg(m_lateJoin.epoch);
    warnAboutLocalControllers();

    m_currentMatchId = m_lateJoin.matchId;
    m_awaitingEmulationStart = true;
    m_lateJoin.launched = true;
    setMatchRoster(m_lateJoin.peers, m_lateJoin.left);
    m_matchPorts = m_lateJoin.seats;
    // Auto doesn't settle while waiting beside a running match; it does now.
    if (m_delayAuto)
        applyLocalFrameDelay(true);
    m_livePrediction = m_currentRoomPrediction;
    rmgk_gekko::set_live_local_delay(m_currentRoomDelay);
    rmgk_gekko::set_live_prediction_window(m_currentRoomPrediction);
    updateRollbackSettingControls();
    CoreSettingsSetValue(SettingsID::Rollback_PacingMode, m_currentRoomPacing);
    rmgk_gekko::clear_external_socket();
    refreshStartButton();
    // Record session locks now, as it does when a match starts.
    updateRecordingControls();

    emit overlayCenterMessage(tr("Joining the game..."));
    emit matchReady(m_currentRoomGame, romFile, remotePeers, 0,
                    m_lateJoin.joiner.slot, m_currentRoomDelay, m_currentRoomPrediction);
}

std::vector<LobbyRemotePeer> RollbackLobbyDialog::lateJoinRemotes() const
{
    std::vector<LobbyRemotePeer> remotes;
    const quint64 selfId = m_client ? m_client->selfUserId() : 0;
    for (const auto& peer : m_lateJoin.peers)
    {
        if (peer.peerId == selfId || m_lateJoin.left.contains(peer.userId))
            continue;
        LobbyRemotePeer remote;
        remote.slot = peer.slot;
        remote.userId = peer.peerId;
        remotes.push_back(remote);
    }
    return remotes;
}

void RollbackLobbyDialog::armLateJoinCut()
{
    const int current = rmgk_gekko::current_frame();
    if (current < 0)
    {
        abortLateJoin(QStringLiteral("host_not_running"), true);
        return;
    }
    // A new player changes who the worst connection is, so Auto settles
    // again. The joiner is connected by now, so their ping is known. A port
    // swap keeps the same players.
    if (!m_lateJoin.reseat)
    {
        m_playingAlone = false;
        if (m_delayAuto)
            applyLocalFrameDelay(true);
    }
    // Everyone still playing stops at the cut; the joiner was never
    // in this session.
    m_lateJoin.cutFrame = current + kLateJoinCutLeadFrames;
    m_lateJoin.cutSentMs = QDateTime::currentMSecsSinceEpoch();
    m_lateJoin.awaitingCut.clear();
    for (const auto& peer : m_lateJoin.peers)
    {
        if (peer.peerId != m_client->selfUserId() && peer.peerId != m_lateJoin.joiner.userId &&
            !m_lateJoin.left.contains(peer.userId))
            m_lateJoin.awaitingCut.insert(peer.peerId);
    }
    // A port swap sends no game state: everyone has it already.
    rmgk_gekko::arm_admit_cut(m_lateJoin.cutFrame, !m_lateJoin.reseat);
    m_client->sendAdmitStep(m_lateJoin.matchId, m_lateJoin.admitId, QStringLiteral("cut"), m_lateJoin.cutFrame);
    emit overlayCenterMessage(lateJoinBanner());
}

// The joiner checks its side before saying it's ready, but a new session that
// starts with either side unconnected holds everyone until someone gives up.
bool RollbackLobbyDialog::connectedToLateJoiner() const
{
    return m_client && m_client->allIcePeersConnected({ m_lateJoin.joiner });
}

void RollbackLobbyDialog::applyLateJoinRoster()
{
    // Label the joiners' ports in the overlay. The replay header was written
    // when the match began, so the replay and its live viewers learn the
    // names from port change records.
    for (const auto& joiner : m_lateJoin.joiners)
    {
        const int slot = joiner.slot;
        if (slot >= 1 && slot <= 4)
        {
            CoreMatchReportSetPlayer(m_lateJoin.epoch, slot, joiner.username.toStdString());
            n02::recordingSetPlayerName(slot - 1, joiner.username.toUtf8().constData());
            n02::recordingQueuePortChange(slot, recording_player_names[slot - 1], true);
        }
        if (!m_lateJoin.left.contains(joiner.userId))
            m_matchRoster.insert(joiner.userId, MatchSeat{ joiner.peerId, joiner.slot });
    }
    emit portLabelsChanged();
}

void RollbackLobbyDialog::onLateJoinTick()
{
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    LateJoin& lj = m_lateJoin;
    switch (lj.role)
    {
    case LateJoinRole::Host:
    {
        if (lj.cutFrame < 0)
        {
            if (lj.readyMs != 0)
            {
                if (connectedToLateJoiner())
                    armLateJoinCut();
                else if (nowMs - lj.readyMs > kLateJoinCutTimeoutMs)
                    abortLateJoin(QStringLiteral("ice_timeout"), true);
            }
            // Later than the joiner's own timeout, which knows why it isn't ready.
            else if (nowMs - lj.startedMs > kLateJoinReadyTimeoutMs + 5'000)
            {
                abortLateJoin(QStringLiteral("joiner_timeout"), true);
            }
            return;
        }
        if (lj.released)
        {
            // The new session runs once the joiner has loaded the state and
            // connected; until then everyone holds on the banner.
            if (rmgk_gekko::session_epoch() == lj.epoch && rmgk_gekko::current_frame() >= 1)
                finishLateJoin(true);
            else if (nowMs - lj.releasedMs > kLateJoinResumeTimeoutMs)
                finishLateJoin(false);
            return;
        }
        const AdmitCutStatus status = rmgk_gekko::admit_cut_status();
        if (status == AdmitCutStatus::Passed)
        {
            abortLateJoin(QStringLiteral("cut_passed"), true);
            return;
        }
        if (status == AdmitCutStatus::Reached && !lj.reseat && !lj.stateSent)
        {
            std::vector<unsigned char> state;
            if (!rmgk_gekko::take_admit_state(state))
            {
                abortLateJoin(QStringLiteral("state_capture_failed"), true);
                return;
            }
            m_client->sendAdmitBlob(lj.matchId, lj.admitId, QStringLiteral("state"),
                QByteArray(reinterpret_cast<const char*>(state.data()), qsizetype(state.size())));
            lj.stateSent = true;
        }
        if (status == AdmitCutStatus::Reached && (lj.reseat || lj.stateSent) && lj.awaitingCut.isEmpty())
        {
            if (lj.reseat)
            {
                const LobbySeatLayout layout = reseatLayout();
                if (layout.localPlayer == 0)
                {
                    abortLateJoin(QStringLiteral("bad_layout"), true);
                    return;
                }
                m_client->sendAdmitStep(lj.matchId, lj.admitId, QStringLiteral("go"));
                rmgk_gekko::release_admit_cut(lateJoinRemotes(), lj.epoch, &layout);
            }
            else
            {
                m_client->sendAdmitStep(lj.matchId, lj.admitId, QStringLiteral("go"));
                rmgk_gekko::release_admit_cut(lateJoinRemotes(), lj.epoch);
            }
            lj.released = true;
            lj.releasedMs = nowMs;
            if (lj.reseat)
                applyReseatRoster();
            else
                applyLateJoinRoster();
            return;
        }
        if (nowMs - lj.cutSentMs > kLateJoinCutTimeoutMs)
            abortLateJoin(QStringLiteral("cut_timeout"), true);
        return;
    }

    case LateJoinRole::Player:
    {
        if (lj.released)
        {
            if (rmgk_gekko::session_epoch() == lj.epoch && rmgk_gekko::current_frame() >= 1)
                finishLateJoin(true);
            else if (nowMs - lj.releasedMs > kLateJoinResumeTimeoutMs)
                finishLateJoin(false);
            return;
        }
        if (lj.cutFrame < 0)
        {
            if (nowMs - lj.startedMs > kLateJoinReadyTimeoutMs + kLateJoinCutTimeoutMs)
                abortLateJoin(QStringLiteral("cut_timeout"), true);
            return;
        }
        if (!lj.cutReported)
        {
            const AdmitCutStatus status = rmgk_gekko::admit_cut_status();
            // Not connected yet: hold at the cut. The host gives up on its timeout.
            // A port swap has nobody new to connect to.
            if ((status == AdmitCutStatus::Reached && (lj.reseat || connectedToLateJoiner())) ||
                status == AdmitCutStatus::Passed)
            {
                lj.cutReported = true;
                m_client->sendAdmitStep(lj.matchId, lj.admitId, QStringLiteral("cut_ready"),
                                        lj.cutFrame, status == AdmitCutStatus::Reached);
            }
        }
        // The host gives up after its own timeout and aborts; this one only
        // covers losing the host's messages.
        if (nowMs - lj.cutSentMs > kLateJoinCutTimeoutMs + kLateJoinStateTimeoutMs)
            abortLateJoin(QStringLiteral("go_timeout"), true);
        return;
    }

    case LateJoinRole::Joiner:
    {
        if (!lj.launched)
        {
            if (!lj.manifest.isEmpty() && !m_localGameOpen)
                launchAsLateJoiner();
            else if (nowMs - lj.startedMs > kLateJoinReadyTimeoutMs)
                abortLateJoin(QStringLiteral("manifest_timeout"), true);
            return;
        }
        if (!lj.readySent)
        {
            QList<LobbyClient::LobbyMatchPeer> others;
            for (const auto& peer : lj.peers)
            {
                if (peer.peerId != m_client->selfUserId() && !lj.left.contains(peer.userId))
                    others.append(peer);
            }
            const bool connected = m_client->allIcePeersConnected(others);
            if (rmgk_gekko::join_holding() && connected)
            {
                lj.readySent = true;
                lj.readyMs = nowMs;
                // Until now a connection that failed could still restart.
                m_client->setMatchTransportActive(true);
                m_client->sendAdmitStep(lj.matchId, lj.admitId, QStringLiteral("ready"));
            }
            else if (nowMs - lj.startedMs > kLateJoinReadyTimeoutMs)
            {
                abortLateJoin(connected ? QStringLiteral("joiner_timeout") : QStringLiteral("ice_timeout"), true);
            }
            return;
        }
        if (rmgk_gekko::session_epoch() == lj.epoch && rmgk_gekko::current_frame() >= 1)
        {
            finishLateJoin(true);
            return;
        }
        if (!lj.stateReceived && nowMs - lj.readyMs > kLateJoinCutTimeoutMs + kLateJoinStateTimeoutMs)
            abortLateJoin(QStringLiteral("state_timeout"), true);
        else if (lj.stateReceived && nowMs - lj.readyMs > kLateJoinCutTimeoutMs + kLateJoinStateTimeoutMs +
                 kLateJoinResumeTimeoutMs)
            abortLateJoin(QStringLiteral("resume_timeout"), true);
        return;
    }

    default:
        if (m_lateJoinTimer)
            m_lateJoinTimer->stop();
        return;
    }
}

void RollbackLobbyDialog::finishLateJoin(bool resumed)
{
    if (m_lateJoin.reseat)
    {
        const LateJoin lj = m_lateJoin;
        m_lateJoin = LateJoin{};
        if (m_lateJoinTimer)
            m_lateJoinTimer->stop();
        emit overlayCenterMessage(QString());
        QStringList moves;
        for (const auto& peer : lj.peers)
        {
            if ((peer.slot == lj.slotA || peer.slot == lj.slotB) && !lj.left.contains(peer.userId))
                moves << tr("%1 is P%2").arg(peer.username).arg(peer.slot);
        }
        const QString what = moves.join(QStringLiteral(", "));
        if (resumed)
        {
            appendChatSystemLine(CHANNEL_ROOM, tr("Ports swapped: %1.").arg(what));
            emit overlayMessage(tr("Ports swapped: %1").arg(what));
        }
        else
        {
            appendChatSystemLine(CHANNEL_ROOM, tr("Ports swapped (%1); still waiting for every player to reconnect…").arg(what));
        }
        refreshAdmitButtons();
        return;
    }

    const LateJoinRole role = m_lateJoin.role;
    const QString names = lateJoinNames();
    const quint64 selfId = m_client ? m_client->selfUserId() : 0;
    const QList<LobbyClient::LobbyMatchPeer> joiners = m_lateJoin.joiners;
    m_lateJoin = LateJoin{};
    if (m_lateJoinTimer)
        m_lateJoinTimer->stop();
    emit overlayCenterMessage(QString());

    if (role == LateJoinRole::Joiner || resumed)
    {
        for (const auto& joiner : joiners)
        {
            if (joiner.userId == selfId)
            {
                appendChatSystemLine(CHANNEL_ROOM, tr("You joined the game as P%1.").arg(joiner.slot));
                emit overlayMessage(tr("You joined the game as P%1").arg(joiner.slot));
                // In the game now: this PC's controllers count from here.
                if (role == LateJoinRole::Joiner)
                    startIdleReports(m_currentMatchId);
            }
            else
            {
                appendChatSystemLine(CHANNEL_ROOM, tr("%1 joined the game as P%2.").arg(joiner.username).arg(joiner.slot));
                emit overlayMessage(tr("%1 joined the game as P%2").arg(joiner.username).arg(joiner.slot));
            }
        }
    }
    else
    {
        // The new session is still waiting for the joiner; if they never
        // connect, the lobby drops them and play continues without them.
        appendChatSystemLine(CHANNEL_ROOM, tr("Still waiting for %1 to connect…").arg(names));
    }
    refreshAdmitButtons();
}

// Nothing after a match may boot with its save, controllers, game options,
// game fixes or cheats, or on its host's ROM settings.
void RollbackLobbyDialog::clearMatchSettings()
{
    finishMatchSave();
    CoreClearNetplayControllers();
    CoreClearNetplayGameOptions();
    CoreClearNetplayRomSettings();
    CoreClearNetplayGameFixes();
    CoreSetNetplayCheats({});
}

void RollbackLobbyDialog::abortLateJoin(const QString& reason, bool tellOthers)
{
    const LateJoin lj = m_lateJoin;
    if (lj.role == LateJoinRole::None)
        return;
    const QString names = lateJoinNames();
    m_lateJoin = LateJoin{};
    if (m_lateJoinTimer)
        m_lateJoinTimer->stop();

    CoreAddCallbackMessage(CoreDebugMessageType::Info,
        QString("Rollback late join abort: reason=%1 role=%2 tell=%3")
            .arg(reason).arg(static_cast<int>(lj.role)).arg(tellOthers ? 1 : 0).toUtf8().constData());
    if (tellOthers && m_client)
        m_client->sendAdmitStep(lj.matchId, lj.admitId, QStringLiteral("abort"), 0, false, reason);
    emit overlayCenterMessage(QString());

    if (lj.reseat)
    {
        if (!lj.released)
            rmgk_gekko::cancel_admit_cut();
        QString why;
        if (reason == QStringLiteral("cut_passed"))
            why = tr("a player was too far ahead to stop in time — try again");
        else if (reason == QStringLiteral("not_running"))
            why = tr("a player's game wasn't running");
        else if (reason == QStringLiteral("match_over"))
            why = tr("the match ended");
        else if (reason == QStringLiteral("game_closed") || reason == QStringLiteral("left_room") ||
                 reason == QStringLiteral("host_not_running"))
            why = tr("the game was closed");
        else if (reason.endsWith(QStringLiteral("_timeout")) || reason == QStringLiteral("timeout"))
            why = tr("a player stopped responding");
        else
            why = tr("something went wrong (%1)").arg(reason);
        appendChatSystemLine(CHANNEL_ROOM, tr("Couldn't swap P%1 and P%2: %3.").arg(lj.slotA).arg(lj.slotB).arg(why));
        emit overlayMessage(tr("Couldn't swap ports"));
        refreshAdmitButtons();
        return;
    }

    // The joiner reads these about themselves; everyone else about the joiner.
    const bool self = lj.role == LateJoinRole::Joiner;
    QString why;
    if (reason == QStringLiteral("joiner_left"))
        why = tr("they left the room");
    else if (reason == QStringLiteral("joiner_timeout") || reason == QStringLiteral("manifest_timeout"))
        why = self ? tr("your game didn't get ready in time") : tr("their game didn't get ready in time");
    else if (reason == QStringLiteral("ice_timeout"))
        why = self ? tr("you couldn't connect to every player") : tr("they couldn't connect to every player");
    else if (reason == QStringLiteral("cut_passed"))
        why = self ? tr("a player was too far ahead to stop in time")
                   : tr("a player was too far ahead to stop in time — try again");
    else if (reason == QStringLiteral("rom_missing"))
        why = self ? tr("you don't have the ROM") : tr("they don't have the ROM");
    else if (reason == QStringLiteral("game_options"))
        why = self ? tr("your RMG-K can't play this match's game options")
                   : tr("their RMG-K can't play this match's game options");
    else if (reason == QStringLiteral("content_not_accepted"))
        why = self ? tr("you haven't accepted the match's custom codes or patches")
                   : tr("they haven't accepted the match's custom codes or patches");
    else if (reason == QStringLiteral("match_over"))
        why = tr("the match ended");
    else if (reason.endsWith(QStringLiteral("_timeout")) || reason == QStringLiteral("timeout"))
        why = tr("a player stopped responding");
    else if (reason.startsWith(QStringLiteral("manifest")) || reason.startsWith(QStringLiteral("state")))
        why = self ? tr("the game couldn't be sent to you") : tr("the game couldn't be sent to them");
    else if (reason == QStringLiteral("game_closed") || reason == QStringLiteral("left_room") ||
             reason == QStringLiteral("host_not_running"))
        why = tr("the game was closed");
    else
        why = tr("something went wrong (%1)").arg(reason);

    if (lj.role == LateJoinRole::Joiner)
    {
        // Our held game never joined; close it and go back to waiting.
        if (lj.launched)
        {
            emit closeMatchRequested();
            m_currentMatchId = 0;
            m_awaitingEmulationStart = false;
        }
        // The game may still be reading them: a launched one clears them as it
        // closes (notifyEmulationFinished).
        if (lj.launched)
            m_clearSettingsOnClose = true;
        else if (lj.staged)
            clearMatchSettings();
        appendChatSystemLine(CHANNEL_ROOM, tr("Couldn't join the game: %1.").arg(why));
    }
    else
    {
        // A cut that was never released is dropped and play goes on.
        if (!lj.released)
            rmgk_gekko::cancel_admit_cut();
        appendChatSystemLine(CHANNEL_ROOM, tr("Couldn't add %1: %2.").arg(names, why));
        emit overlayMessage(tr("%1 couldn't join").arg(names));
    }
    refreshAdmitButtons();
}

void RollbackLobbyDialog::refreshAdmitButtons()
{
    refreshRoomWatchButton();
    const bool iAmHost = m_client && m_currentRoomHostId == m_client->selfUserId();
    const bool canAdmit = iAmHost && m_roomLateJoin && m_currentRoomState == "in_game" &&
        m_emulationActive && m_currentMatchId != 0;
    const bool busy = m_lateJoin.role != LateJoinRole::None || m_admitRequestedUserId != 0 ||
        m_reseatRequested;
    // Adding one player on a PC adds them all.
    quint64 admitRequestedPeer = 0;
    for (const auto& seat : m_seats)
    {
        if (m_admitRequestedUserId != 0 && seat.userId == m_admitRequestedUserId)
            admitRequestedPeer = seat.peerId;
    }
    for (auto& seat : m_seats)
    {
        if (!seat.row)
            continue;
        const bool waiting = seat.userId != 0 && m_outOfMatchUsers.contains(seat.userId) &&
            m_lateJoinCapableUsers.contains(seat.userId);
        const bool joiningThis = (admitRequestedPeer != 0 && admitRequestedPeer == seat.peerId) ||
            (m_lateJoin.role != LateJoinRole::None && m_lateJoin.joiner.userId == seat.peerId);
        // The lobby would refuse them every time, so say why instead of offering it.
        const bool otherBuild = waiting && !joiningThis && lateJoinOtherBuild(seat.userId, seat.peerId);
        LobbyButton* admit = seat.row->admitButton();
        seat.row->setAdmitVisible(canAdmit && waiting);
        admit->setEnabled(!busy && !otherBuild);
        admit->setDashed(otherBuild);
        admit->setIconName(otherBuild ? QString() : QStringLiteral("add-line"));
        admit->setText(joiningThis ? tr("Adding…") : otherBuild ? tr("Different version") : tr("Add to Game"));
        if (otherBuild)
        {
            const QString theirs = lobbyClientVersion(seat.peerId != 0 ? seat.peerId : seat.userId);
            const QString mine = lobbyClientVersion(m_currentRoomHostId);
            const QString who = seat.username.isEmpty() ? lobbyUserName(seat.userId) : seat.username;
            admit->setToolTip(!theirs.isEmpty() && !mine.isEmpty()
                ? tr("%1 is on a different RMG-K version (%2; you have %3), so they can't join a game that's "
                     "running. They can play in the next match.").arg(who, theirs, mine)
                : tr("%1 is on a different RMG-K version, so they can't join a game that's running. "
                     "They can play in the next match.").arg(who));
        }
        else
        {
            admit->setToolTip(busy && !joiningThis
                ? tr("Another player is joining right now.")
                : tr("Everyone pauses for a moment while they load in."));
        }
    }
    refreshStartButton();
}

