/*
 * The lobby closing matches nobody plays and rooms nobody uses: what this PC
 * tells it, and its warnings. The lobby can't see a peer-to-peer match, so a
 * PC playing one says when its controllers were played (MATCH_ACTIVITY), never
 * what was pressed. rmgk_gekko counts the frames in which they changed
 * (LobbyInputActivity); this side only reads that count, on the UI thread.
 *
 * The lobby picks every time limit and says how long is left in each warning,
 * so nothing here names one.
 */
#ifdef NETPLAY

#include "RollbackLobbyDialog.hpp"

#include "LobbyTheme.hpp"
#include "LobbyWidgets.hpp"

#include <RMG-Core/Callback.hpp>
#include <RMG-Core/rmgk_gekko.hpp>

#include <QApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <chrono>

using namespace UserInterface::Dialog;
using LobbyTheme::Tokens;

namespace
{
    // How often a PC whose controllers are played says so, at most.
    constexpr qint64 kIdleReportIntervalMs = 60'000;
    // How soon the first input after a warning reaches the lobby and takes
    // the warning off the screen.
    constexpr int kIdleTickMs = 250;
    // An answer to a warning (input, or "I'm still here") the lobby hasn't
    // cleared the warning for can be sent again after this.
    constexpr qint64 kIdleRetryMs = 5'000;

    qint64 idleNowMs()
    {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
    }

    QString idleClock(int seconds)
    {
        return QStringLiteral("%1:%2").arg(seconds / 60).arg(seconds % 60, 2, 10, QLatin1Char('0'));
    }
}

RollbackLobbyDialog::IdleNotice RollbackLobbyDialog::makeIdleNotice(QWidget* parent)
{
    IdleNotice notice;
    notice.card = new LobbyCard(parent);
    notice.card->setObjectName("IdleNotice");
    auto* lay = new QHBoxLayout(notice.card);
    lay->setContentsMargins(12, 8, 10, 8);
    lay->setSpacing(10);
    notice.badge = new IconBadge(28, 8, 16, notice.card);
    lay->addWidget(notice.badge, 0, Qt::AlignVCenter);

    auto* words = new QVBoxLayout;
    words->setContentsMargins(0, 0, 0, 0);
    words->setSpacing(2);
    notice.title = new QLabel(notice.card);
    notice.title->setObjectName("IdleNoticeTitle");
    notice.title->setFont(LobbyTheme::uiFont(13, QFont::Bold));
    notice.title->setTextFormat(Qt::PlainText);
    words->addWidget(notice.title);
    notice.text = new QLabel(notice.card);
    notice.text->setObjectName("IdleNoticeText");
    notice.text->setFont(LobbyTheme::uiFont(12));
    notice.text->setProperty("role", "ink2");
    notice.text->setTextFormat(Qt::PlainText);
    notice.text->setWordWrap(true);
    notice.text->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    words->addWidget(notice.text);
    lay->addLayout(words, 1);

    notice.stillHere = new LobbyButton(tr("I'm still here"), LobbyButton::Kind::Primary, notice.card);
    notice.stillHere->setObjectName("IdleStillHereBtn");
    notice.stillHere->setButtonSize(LobbyButton::Size::Small);
    notice.stillHere->setIconName(QStringLiteral("check-line"));
    notice.stillHere->hide();
    lay->addWidget(notice.stillHere, 0, Qt::AlignVCenter);
    connect(notice.stillHere, &QPushButton::clicked, this, [this]() {
        if (m_idleWarning.scope != QLatin1String("room") || !m_client)
            return;
        m_client->sendRoomStillHere(m_idleWarning.roomId);
        m_idleWarning.stillHereMs = idleNowMs();
        refreshIdleNotices();
    });

    notice.dismiss = new IconButton(QStringLiteral("close-line"), 24, notice.card);
    notice.dismiss->setObjectName("IdleDismissBtn");
    notice.dismiss->setToolTip(tr("Dismiss"));
    notice.dismiss->setAccessibleName(tr("Dismiss"));
    notice.dismiss->hide();
    lay->addWidget(notice.dismiss, 0, Qt::AlignTop);
    connect(notice.dismiss, &QToolButton::clicked, this, [this]() {
        m_idleClosed = IdleClosed::None;
        refreshIdleNotices();
    });

    notice.card->hide();
    return notice;
}

void RollbackLobbyDialog::startIdleReports(quint64 matchId)
{
    if (matchId == 0 || !m_client)
        return;
    m_idleMatchId = matchId;
    m_idleInputReported = rmgk_gekko::local_input_changes();
    m_idleReportedMs = idleNowMs();
    // The match has begun on this PC.
    m_client->sendMatchActivity(matchId);
    if (!m_idleTimer)
    {
        m_idleTimer = new QTimer(this);
        m_idleTimer->setInterval(kIdleTickMs);
        connect(m_idleTimer, &QTimer::timeout, this, &RollbackLobbyDialog::onIdleTick);
    }
    m_idleTimer->start();
}

void RollbackLobbyDialog::stopIdleReports()
{
    m_idleMatchId = 0;
    // A warning about the match stays up for the room: the match plays on
    // without this PC, and closing it still closes the room.
    refreshIdleNotices();
}

void RollbackLobbyDialog::onIdleTick()
{
    idleTick(rmgk_gekko::local_input_changes());
}

void RollbackLobbyDialog::idleTick(std::uint64_t inputChanges)
{
    const qint64 now = idleNowMs();
    // Off a lobby that doesn't hear about input, or while disconnected, the
    // input waits: the next lobby to hear about it gets it.
    if (m_idleMatchId != 0 && inputChanges != m_idleInputReported && m_client && m_client->idleCloseSupported() &&
        m_client->state() == LobbyClient::ConnectionState::Connected)
    {
        // A warning input answers, not yet answered (or answered a while ago
        // with the lobby still holding it).
        const bool warned = m_idleWarning.scope == QLatin1String("match") && m_idleWarning.answerable() &&
            m_idleWarning.matchId == m_idleMatchId &&
            (m_idleWarning.answeredMs == 0 || now - m_idleWarning.answeredMs >= kIdleRetryMs);
        if (warned || now - m_idleReportedMs >= kIdleReportIntervalMs)
        {
            m_client->sendMatchActivity(m_idleMatchId);
            m_idleInputReported = inputChanges;
            m_idleReportedMs = now;
            // Off the screen at once; the lobby's clearing it follows.
            if (warned)
                m_idleWarning.answeredMs = now;
        }
    }
    refreshIdleNotices();
    if (m_idleMatchId == 0 && m_idleWarning.scope.isEmpty() && m_idleTimer)
        m_idleTimer->stop();
}

void RollbackLobbyDialog::onIdleWarning(const QString& scope, const QString& rule, quint64 roomId, quint64 matchId,
                                        int secondsLeft)
{
    // Only about the room this PC is in.
    if (roomId == 0 || roomId != m_currentRoomId)
        return;
    const bool again = m_idleWarning.scope == scope && m_idleWarning.rule == rule && m_idleWarning.roomId == roomId &&
        m_idleWarning.matchId == matchId;
    m_idleWarning.scope = scope;
    m_idleWarning.rule = rule;
    m_idleWarning.roomId = roomId;
    m_idleWarning.matchId = matchId;
    m_idleWarning.deadlineMs = idleNowMs() + qint64(secondsLeft) * 1000;
    m_idleWarning.answeredMs = 0;
    m_idleWarning.stillHereMs = 0;
    CoreAddCallbackMessage(CoreDebugMessageType::Info,
        QStringLiteral("Lobby→idle warning scope=%1 rule=%2 room=%3 match=%4 seconds_left=%5")
            .arg(scope, rule).arg(roomId).arg(matchId).arg(secondsLeft).toUtf8().constData());

    // Input this PC hasn't reported yet answers it straight away.
    if (scope == QLatin1String("match") && m_idleMatchId != 0 && m_idleMatchId == matchId)
        idleTick(rmgk_gekko::local_input_changes());

    if (!m_idleTimer)
    {
        m_idleTimer = new QTimer(this);
        m_idleTimer->setInterval(kIdleTickMs);
        connect(m_idleTimer, &QTimer::timeout, this, &RollbackLobbyDialog::onIdleTick);
    }
    m_idleTimer->start();
    refreshIdleNotices();

    // A waiting room's warning needs someone at the lobby: its window asks for
    // attention, as for a challenge (and with a sound unless sounds are off).
    if (scope == QLatin1String("room") && !again)
    {
        QApplication::alert(roomDialogParent());
        if (!m_doNotDisturb)
            QApplication::beep();
    }
}

void RollbackLobbyDialog::onIdleWarningCleared(const QString& scope, quint64 roomId, quint64 matchId)
{
    // Only the warning this PC has: a joiner can hear of one it never got.
    if (m_idleWarning.scope.isEmpty() || roomId != m_idleWarning.roomId)
        return;
    // A lobby that doesn't say which clears whatever it warned of.
    if (!scope.isEmpty() && scope != m_idleWarning.scope)
        return;
    if (matchId != 0 && m_idleWarning.matchId != 0 && matchId != m_idleWarning.matchId)
        return;
    clearIdleWarning();
}

void RollbackLobbyDialog::clearIdleWarning()
{
    m_idleWarning = IdleWarning{};
    refreshIdleNotices();
}

RollbackLobbyDialog::IdleClosed RollbackLobbyDialog::idleClosedKind() const
{
    // The lobby warns before it closes anything, and says what of.
    if (m_idleWarning.roomId == m_currentRoomId && m_idleWarning.scope == QLatin1String("room"))
        return IdleClosed::Room;
    if (m_idleWarning.roomId == m_currentRoomId && m_idleWarning.scope == QLatin1String("match"))
        return m_idleWarning.answerable() ? IdleClosed::Match : IdleClosed::MatchTime;
    // A warning this PC missed (it reconnected, or joined after it: the lobby
    // sends each one once): what was going on, but not why a match closed.
    const bool match = m_currentRoomState == QLatin1String("in_game") || m_emulationActive || m_awaitingEmulationStart;
    return match ? IdleClosed::MatchUnknown : IdleClosed::Room;
}

void RollbackLobbyDialog::showIdleClosed(IdleClosed kind)
{
    m_idleClosed = kind;
    refreshIdleNotices();
    // Whoever comes back to the PC finds the lobby flashing, and the notice in it.
    QApplication::alert(this);
}

void RollbackLobbyDialog::refreshIdleNotices()
{
    const Tokens& t = LobbyTheme::tokens();
    const qint64 now = idleNowMs();
    const bool match = m_idleWarning.scope == QLatin1String("match");
    const bool timeLimit = match && !m_idleWarning.answerable();
    const bool warning = !m_idleWarning.scope.isEmpty() && m_idleWarning.answeredMs == 0 && m_currentRoomId != 0 &&
        m_idleWarning.roomId == m_currentRoomId;
    const int secondsLeft = warning
        ? int(std::max<qint64>(0, (m_idleWarning.deadlineMs - now + 999) / 1000))
        : 0;
    const QString clock = idleClock(secondsLeft);
    const bool playingIt = match && m_idleMatchId != 0 && m_idleMatchId == m_idleWarning.matchId;

    QString title, text, overlay;
    if (warning && timeLimit)
    {
        title = tr("Match time limit");
        text = tr("This match has reached the lobby's time limit. It closes in %1.").arg(clock);
        overlay = tr("This match has reached the lobby's time limit.\nIt closes in %1.").arg(clock);
    }
    else if (warning && match)
    {
        title = tr("No input for a while");
        text = playingIt ? tr("Press any button in the game to keep playing, or the match closes in %1.").arg(clock)
                         : tr("Nobody has pressed anything in the game for a while. The match closes in %1 "
                              "unless someone does.").arg(clock);
        overlay = tr("No input for a while.\nPress any button to keep playing, or the match closes in %1.").arg(clock);
    }
    else if (warning)
    {
        title = tr("Still here?");
        text = tr("Nothing has happened in this room for a while. It closes in %1 unless someone does "
                  "something in it.").arg(clock);
    }
    const bool stillHereWaiting = m_idleWarning.stillHereMs != 0 && now - m_idleWarning.stillHereMs < kIdleRetryMs;

    const auto show = [&](IdleNotice& notice, QWidget* box, bool shown, const QString& icon, const QColor& ink,
                          const QColor& fill, const QString& noticeTitle, const QString& noticeText, bool stillHere,
                          bool dismiss) {
        if (!notice.card)
            return;
        notice.card->setVisible(shown);
        box->setVisible(shown);
        if (!shown)
            return;
        notice.card->setBorderColor(LobbyTheme::mix(ink, t.line, 0.45));
        notice.card->setFillTint(fill);
        notice.badge->setIconAndColors(icon, ink, fill);
        notice.title->setText(noticeTitle);
        notice.text->setText(noticeText);
        notice.stillHere->setVisible(stillHere);
        notice.stillHere->setEnabled(!stillHereWaiting);
        notice.dismiss->setVisible(dismiss);
    };

    // In the room, over the seats.
    show(m_idleRoomNotice, m_idleRoomNotice.card, warning, QStringLiteral("time-line"), t.warn, t.warnTint, title,
         text, warning && !match, false);

    // Over the open rooms: the warning while this PC is in the room, else
    // what was closed, until it's dismissed or another room is entered.
    QWidget* browseBox = m_idleBrowseNotice.card ? m_idleBrowseNotice.card->parentWidget() : nullptr;
    if (browseBox)
    {
        if (warning)
            show(m_idleBrowseNotice, browseBox, true, QStringLiteral("time-line"), t.warn, t.warnTint, title, text,
                 !match, false);
        else if (m_idleClosed != IdleClosed::None)
        {
            QString closedText = tr("The room was closed after sitting idle.");
            if (m_idleClosed == IdleClosed::Match)
                closedText = tr("The match was closed because nobody pressed anything for a while.");
            else if (m_idleClosed == IdleClosed::MatchTime)
                closedText = tr("The match was closed because it reached the lobby's time limit.");
            else if (m_idleClosed == IdleClosed::MatchUnknown)
                closedText = tr("The lobby closed the match because it sat idle or reached the time limit.");
            show(m_idleBrowseNotice, browseBox, true, QStringLiteral("information-line"), t.ink2, t.tint,
                 m_idleClosed == IdleClosed::Room ? tr("Room closed") : tr("Match closed"), closedText, false, true);
        }
        else
            show(m_idleBrowseNotice, browseBox, false, QString(), QColor(), QColor(), QString(), QString(), false, false);
    }

    // Over the game: a countdown, while this PC plays the match. The late
    // join banner has the middle of the screen while it's up; this goes back
    // after it.
    if (!(playingIt && m_emulationActive))
        overlay.clear();
    if (m_lateJoin.role != LateJoinRole::None)
        m_idleOverlayText.clear();
    else if (overlay != m_idleOverlayText)
    {
        m_idleOverlayText = overlay;
        emit overlayCenterMessage(overlay);
    }
}

#endif // NETPLAY
