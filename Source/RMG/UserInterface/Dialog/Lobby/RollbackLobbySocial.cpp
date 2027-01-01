/*
 * The parts of the rollback lobby that are about other people: the menu on a
 * player's name, challenges, private messages, @mentions and moderation. They all
 * hang off that one menu, so whatever a name shows up in can offer all of them.
 *
 * Nothing here says that a PC is shared, except to moderators. See
 * LobbyClient::LocalPlayer: a message or a challenge to one of this PC's other
 * players arrives here like any other, and an answer goes out as that player.
 */
#ifdef NETPLAY

#include "RollbackLobbyDialog.hpp"

#include "LobbyBrowsePanels.hpp"
#include "LobbyPrivateChats.hpp"
#include "LobbyPanelLayout.hpp"
#include "LobbySocialDialogs.hpp"
#include "LobbySocialWidgets.hpp"
#include "LobbyTheme.hpp"
#include "LobbyWidgets.hpp"
#include "OnScreenDisplay.hpp"
#include "UserInterface/StreamViewer/StreamViewerHost.hpp"
#include "UserInterface/AppTheme.hpp"

#include <RMG-Core/Settings.hpp>

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QIcon>
#include <QIconEngine>
#include <QDateTime>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPainter>
#include <QPushButton>
#include <QScrollBar>
#include <QSettings>
#include <QSplitter>
#include <QStackedWidget>
#include <QTabBar>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTimer>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>
#include <iterator>
#include <utility>

using namespace UserInterface::Dialog;
using LobbyTheme::Role;
using LobbyTheme::Tokens;

namespace
{
    const char* const CHANNEL_LOBBY = "lobby";
    const char* const CHANNEL_ROOM  = "room";
    const char* const CHANNEL_SPECTATE = "spectate";

    // Render at the requested size even when moving between displays.
    class ChatTabIconEngine final : public QIconEngine
    {
    public:
        explicit ChatTabIconEngine(QString name) : m_name(std::move(name)) {}

        void paint(QPainter* painter, const QRect& rect, QIcon::Mode, QIcon::State) override
        {
            const int side = std::min(rect.width(), rect.height());
            const qreal ratio = painter->device()->devicePixelRatioF();
            const QPoint offset((rect.width() - side) / 2, (rect.height() - side) / 2);
            painter->drawPixmap(rect.topLeft() + offset, LobbyTheme::icon(m_name, LobbyTheme::tokens().ink2, side, ratio));
        }

        QPixmap pixmap(const QSize& size, QIcon::Mode, QIcon::State) override
        {
            return LobbyTheme::icon(m_name, LobbyTheme::tokens().ink2, std::min(size.width(), size.height()), 1.0);
        }

        QIconEngine* clone() const override { return new ChatTabIconEngine(m_name); }

    private:
        QString m_name;
    };

    // Everyone ignored either way, which is what older versions read (and
    // ignore in full); then who's ignored for what.
    const char* const kIgnoredSetting = "Lobby/IgnoredPlayers";
    const char* const kIgnoredChallengesSetting = "Lobby/IgnoredChallenges";
    const char* const kIgnoredMessagesSetting = "Lobby/IgnoredMessages";
    const char* const kSpectatorChatHiddenSetting = "Lobby/SpectatorChatHidden";
    const char* const kDoNotDisturbSetting = "Lobby/DoNotDisturb";
    const char* const kNoSoundsSetting = "Lobby/NoSounds";
    const char* const kNoChallengesSetting = "Lobby/NoChallenges";
    const char* const kNoPrivateMessagesSetting = "Lobby/NoPrivateMessages";
    const char* const kSpectatorOverlaySetting = "Lobby/SpectatorChatOverGame";
    // The Spectators tab's list of who's watching, open over the chat.
    const char* const kSpectatorListOpenSetting = "Lobby/SpectatorListOpen";
    // The most rows of that list over the chat; past it, it scrolls.
    constexpr int kSpectatorListRows = 4;

    // The most of one spectator's comment that goes over the game.
    constexpr int kOverlayCommentChars = 120;
    // How often one person can make this PC make a noise.
    constexpr qint64 kAlertIntervalMs = 30'000;
    // How long past its deadline to wait for the lobby to end a challenge.
    constexpr int kChallengeGraceMs = 3'000;
    constexpr int kMaxMentionRows = 5;
    // How long someone who wrote to us can be answered even with their private
    // messages off. The lobby keeps the same window.
    constexpr qint64 kPmReplyWindowMs = 10 * 60'000;
    // How many names the after-match summary lists before "and 2 more".
    constexpr int kSummaryNames = 3;

    // The top of a player's menu: who this is and what they're up to.
    class PlayerMenuHeader : public QWidget
    {
    public:
        PlayerMenuHeader(const QString& name, const QString& country, const QColor& dot,
                         const QString& status, QWidget* parent)
            : QWidget(parent)
        {
            auto* lay = new QHBoxLayout(this);
            lay->setContentsMargins(11, 6, 11, 9);
            lay->setSpacing(9);
            auto* tile = new PlayerTile(32, this);
            tile->setPlayer(name);
            lay->addWidget(tile);
            auto* words = new QVBoxLayout;
            words->setSpacing(2);
            auto* top = new QHBoxLayout;
            top->setSpacing(6);
            auto* nameLabel = new ElidedLabel(Role::Ink, this);
            nameLabel->setFont(LobbyTheme::uiFont(13, QFont::Bold));
            nameLabel->setText(name);
            top->addWidget(nameLabel);
            auto* flag = new CountryFlag(this);
            flag->setCountry(country);
            auto* flagLayout = new QVBoxLayout;
            flagLayout->setContentsMargins(0, 2, 0, 0);
            flagLayout->addWidget(flag, 0, Qt::AlignVCenter);
            top->addLayout(flagLayout);
            top->addStretch(1);
            words->addLayout(top);
            auto* bottom = new QHBoxLayout;
            bottom->setSpacing(5);
            auto* led = new LedDot(this);
            led->setColor(dot);
            bottom->addWidget(led);
            auto* statusLabel = new QLabel(status, this);
            statusLabel->setTextFormat(Qt::PlainText); // it can hold a room's name
            statusLabel->setFont(LobbyTheme::uiFont(10));
            statusLabel->setProperty("role", "muted");
            bottom->addWidget(statusLabel);
            bottom->addStretch(1);
            words->addLayout(bottom);
            lay->addLayout(words, 1);
        }

    protected:
        void paintEvent(QPaintEvent*) override
        {
            QPainter painter(this);
            painter.fillRect(QRect(0, height() - 1, width(), 1), LobbyTheme::tokens().line);
        }
    };

    bool isNameChar(QChar ch)
    {
        return ch.isLetterOrNumber() || ch.isMark() || ch.isSurrogate() || ch == QChar(0x30FB) ||
               ch == QLatin1Char('_') || ch == QLatin1Char('-') || ch == QLatin1Char('.');
    }

    // Names stored in a list, without blanks or a name twice.
    QStringList storedNames(const QSettings& settings, const char* key)
    {
        QStringList names;
        for (const QString& name : settings.value(key).toStringList())
        {
            if (!name.isEmpty() && !names.contains(name, Qt::CaseInsensitive))
                names << name;
        }
        return names;
    }
} // namespace

// ──────────────────────────────────────────────────────────────────────
//  Set-up
// ──────────────────────────────────────────────────────────────────────

void RollbackLobbyDialog::connectSocialSignals()
{
    m_cooldownTimer = new QTimer(this);
    m_cooldownTimer->setInterval(500);
    connect(m_cooldownTimer, &QTimer::timeout, this, [this]() {
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        m_challengeCooldownUntil.removeIf([now](auto it) { return it.value() <= now; });
        if (m_challengeTray->isLogOpen())
            m_challengeTray->setLogRows(challengeLogRows());
        tickCooldownOutcome();
        if (m_challengeCooldownUntil.isEmpty())
            m_cooldownTimer->stop();
    });
    connect(m_client, &LobbyClient::challengeSent, this, &RollbackLobbyDialog::onChallengeSent);
    connect(m_client, &LobbyClient::challengeIncoming, this, &RollbackLobbyDialog::onChallengeIncoming);
    connect(m_client, &LobbyClient::challengeEnded, this, &RollbackLobbyDialog::onChallengeEnded);
    connect(m_client, &LobbyClient::challengeMissed, this, &RollbackLobbyDialog::onChallengeMissed);

    connect(m_challengesButton, &QPushButton::clicked, this, &RollbackLobbyDialog::toggleChallengeLog);
    connect(m_challengeTray, &ChallengeTray::acceptClicked, this,
            [this](quint64 challengeId) { answerChallenge(challengeId, true); });
    connect(m_challengeTray, &ChallengeTray::declineClicked, this,
            [this](quint64 challengeId) { answerChallenge(challengeId, false); });
    connect(m_challengeTray, &ChallengeTray::challengerMenuRequested, this, &RollbackLobbyDialog::showPlayerMenuForName);
    connect(m_challengeTray, &ChallengeTray::playerMenuRequested, this, [this](quint64 key, const QPoint& globalPos) {
        const auto& entries = ChallengeLog::session().entries();
        const auto entry = std::find_if(entries.cbegin(), entries.cend(),
                                        [key](const ChallengeLogEntry& other) { return other.key == key; });
        if (entry != entries.cend())
            showPlayerMenuForName(entry->name, globalPos);
    });
    connect(m_challengeTray, &ChallengeTray::cancelClicked, this, &RollbackLobbyDialog::cancelOutgoingChallenge);
    connect(m_challengeTray, &ChallengeTray::summaryViewClicked, this, &RollbackLobbyDialog::openChallengeLog);
    connect(m_challengeTray, &ChallengeTray::summaryDismissed, this, &RollbackLobbyDialog::dismissMissedChallengesSummary);
    connect(m_challengeTray, &ChallengeTray::actionClicked, this, &RollbackLobbyDialog::onChallengeLogAction);
    connect(m_challengeTray, &ChallengeTray::messageClicked, this, &RollbackLobbyDialog::onChallengeLogMessage);
    connect(m_challengeTray, &ChallengeTray::logClosed, this, &RollbackLobbyDialog::onChallengeLogClosed);
    connect(m_challengeTray, &ChallengeTray::clearClicked, this, [this]() {
        ChallengeLog::session().clear();
        m_freshLogKeys.clear();
        refreshChallengeTray();
    });
    positionChallengeTray();

    connect(m_client, &LobbyClient::privateMessageFailed, this, &RollbackLobbyDialog::onPrivateMessageFailed);
    connect(m_client, &LobbyClient::modResult, this, &RollbackLobbyDialog::onModResult);
    connect(m_client, &LobbyClient::adminLoggedOut, this, [this]() {
        if (m_moderationDialog)
        {
            m_moderationDialog->deleteLater();
            m_moderationDialog = nullptr;
        }
        updateUserChip();
        appendChatSystemLine(CHANNEL_LOBBY, tr("You've signed out of moderation."));
    });
    connect(m_mentionJump, &QPushButton::clicked, this, [this]() {
        const int tab = m_mentionJumpTab;
        ChatView* view = chatViewFor(tab);
        if (!view || m_pendingMentions[tab].isEmpty())
            return;
        view->setTextCursor(QTextCursor(view->document()->findBlockByNumber(m_pendingMentions[tab].first())));
        view->ensureCursorVisible();
        refreshMentionJump();
    });

    QSettings settings("RMG-K", "n02");
    // Ignoring was one switch per player: those ignored then are ignored both
    // ways. An older version only keeps the one list, so whoever it ignored
    // since is ignored both ways too, and whoever it stopped ignoring isn't.
    const QStringList everyone = storedNames(settings, kIgnoredSetting);
    if (!settings.contains(kIgnoredChallengesSetting) && !settings.contains(kIgnoredMessagesSetting))
    {
        m_ignoredChallenges = everyone;
        m_ignoredMessages = everyone;
    }
    else
    {
        const auto listed = [&everyone](const QString& name) { return everyone.contains(name, Qt::CaseInsensitive); };
        m_ignoredChallenges = storedNames(settings, kIgnoredChallengesSetting);
        m_ignoredMessages = storedNames(settings, kIgnoredMessagesSetting);
        m_ignoredChallenges.removeIf([&listed](const QString& name) { return !listed(name); });
        m_ignoredMessages.removeIf([&listed](const QString& name) { return !listed(name); });
        for (const QString& name : everyone)
        {
            if (!ignoresChallenges(name) && !ignoresMessages(name))
            {
                m_ignoredChallenges << name;
                m_ignoredMessages << name;
            }
        }
    }
    m_doNotDisturb = settings.value(kDoNotDisturbSetting, false).toBool() || settings.value(kNoSoundsSetting, false).toBool();
    m_client->setChallengesOff(settings.value(kNoChallengesSetting, false).toBool());
    m_client->setPrivateMessagesOff(settings.value(kNoPrivateMessagesSetting, false).toBool());
    m_spectatorOverlayToggle->setChecked(settings.value(kSpectatorOverlaySetting, false).toBool());
    connect(m_spectatorOverlayToggle, &QCheckBox::toggled, this, [](bool checked) {
        QSettings("RMG-K", "n02").setValue(kSpectatorOverlaySetting, checked);
    });

    // Show chat, before Over the game on the spectators' strip; while it's
    // off a note takes the chat's place.
    m_spectatorChatHidden = settings.value(kSpectatorChatHiddenSetting, false).toBool();
    m_spectatorChatToggle = new ToggleSwitch(tr("Show chat"), m_spectatorStrip);
    m_spectatorChatToggle->setObjectName("SpectatorChatToggle");
    m_spectatorChatToggle->setFont(LobbyTheme::uiFont(11));
    m_spectatorChatToggle->setChecked(!m_spectatorChatHidden);
    if (auto* stripLay = qobject_cast<QHBoxLayout*>(m_spectatorStrip->layout()))
    {
        // Both switches side by side where there's room, one over the other
        // where the chat is narrow (refreshSpectatorStrip): the strip never
        // holds the chat wider than it was.
        stripLay->removeWidget(m_spectatorOverlayToggle);
        m_spectatorToggles = new QBoxLayout(QBoxLayout::LeftToRight);
        m_spectatorToggles->setSpacing(stripLay->spacing());
        m_spectatorToggles->addWidget(m_spectatorChatToggle, 0, Qt::AlignLeft);
        m_spectatorToggles->addWidget(m_spectatorOverlayToggle, 0, Qt::AlignLeft);
        stripLay->addLayout(m_spectatorToggles);
        stripLay->setAlignment(m_spectatorListToggle, Qt::AlignTop);
        m_spectatorStrip->setMinimumWidth(1);
        m_spectatorStrip->installEventFilter(this);
    }
    QWidget* spectatePage = m_chatViewSpectate->parentWidget();
    m_spectatorChatHiddenNote = new QLabel(tr("Spectator chat is hidden. Turn on Show chat to read it."), spectatePage);
    m_spectatorChatHiddenNote->setObjectName("SpectatorChatHiddenNote");
    m_spectatorChatHiddenNote->setFont(LobbyTheme::uiFont(11));
    m_spectatorChatHiddenNote->setProperty("role", "muted");
    m_spectatorChatHiddenNote->setAlignment(Qt::AlignCenter);
    m_spectatorChatHiddenNote->setWordWrap(true);
    m_spectatorChatHiddenNote->setVisible(false);
    if (auto* pageLay = qobject_cast<QVBoxLayout*>(spectatePage->layout()))
        pageLay->addWidget(m_spectatorChatHiddenNote, 1);
    connect(m_spectatorChatToggle, &QCheckBox::toggled, this, [this](bool shown) {
        m_spectatorChatHidden = !shown;
        QSettings("RMG-K", "n02").setValue(kSpectatorChatHiddenSetting, m_spectatorChatHidden);
        if (!shown)
            setChatUnread(kChatTabSpectators, 0);
        refreshSpectatorStrip();
        refreshChatInput();
        if (shown)
            m_chatViewSpectate->verticalScrollBar()->setValue(m_chatViewSpectate->verticalScrollBar()->maximum());
    });
    // Who's watching: open over the chat until it's closed.
    m_spectatorListOpen = settings.value(kSpectatorListOpenSetting, true).toBool();
    connect(m_spectatorListToggle, &QPushButton::clicked, this, [this]() {
        if (m_spectatorListChevron->isHidden())
            return; // nothing to open or close
        m_spectatorListOpen = !m_spectatorListOpen;
        QSettings("RMG-K", "n02").setValue(kSpectatorListOpenSetting, m_spectatorListOpen);
        refreshSpectatorStrip();
    });
    refreshSpectatorStrip();
}

quint64 RollbackLobbyDialog::chatUserNow(quint64 userId, const QString& name) const
{
    // The player a chat line names, if a menu can open for them: the one it
    // was written with, else whoever has that name now (back under a new id).
    // Someone on this PC has no menu; someone who left has none either.
    const auto& users = m_client->users();
    const auto found = users.constFind(userId);
    if (found != users.constEnd() && (name.isEmpty() || found->username.compare(name, Qt::CaseInsensitive) == 0))
        return m_client->isOnThisPc(userId) ? 0 : userId;
    if (name.isEmpty())
        return 0;
    const quint64 now = userIdForName(name);
    return now != 0 && !m_client->isOnThisPc(now) ? now : 0;
}

void RollbackLobbyDialog::connectChatView(ChatView* view)
{
    view->setUserResolver([this](quint64 userId, const QString& name) { return chatUserNow(userId, name); });
    connect(view, &ChatView::userActivated, this, &RollbackLobbyDialog::showPlayerMenu);
    connect(view->verticalScrollBar(), &QScrollBar::valueChanged, this, [this](int) { refreshMentionJump(); });
}

void RollbackLobbyDialog::resetSocialState()
{
    if (m_cooldownTimer)
        m_cooldownTimer->stop();
    // The challenges go with the session; the log stays for the app's.
    m_incomingChallenges.clear();
    m_outgoingChallenge = LobbyClient::Challenge{};
    m_acceptedChallenge = LobbyClient::Challenge{};
    m_selfPlaying = false;
    m_challengeTray->clearOutcome();
    if (m_challengeTray->isLogOpen())
        closeChallengeLog();
    refreshChallengeTray();
    for (int tab : m_chatPanels.keys())
        if (tab >= kChatTabCount)
            m_panelLayout->mergeChat(tab);
    m_privateChats->clear();
    m_chatDrafts.clear();
    m_chatTopInput->clear();
    for (const auto& panel : std::as_const(m_chatPanels))
        panel.input->clear();
    m_lastPmLocal = 0;
    m_lastPmRemote = 0;
    m_pmReceivedMs.clear();
    m_lastAlertMs.clear();
    m_challengeCooldownUntil.clear();
    for (QList<int>& pending : m_pendingMentions)
        pending.clear();
    m_mentionJump->setVisible(false);
    if (m_moderationDialog)
    {
        m_moderationDialog->deleteLater();
        m_moderationDialog = nullptr;
    }
    // They name players of a session that's over, and ids get reused by the next one.
    if (m_challengeDialog)
        m_challengeDialog->reject();
    if (m_sanctionDialog)
        m_sanctionDialog->reject();
}

bool RollbackLobbyDialog::socialEventFilter(QObject* watched, QEvent* event)
{
    // The message box with focus is the one mentions and Send work on.
    if (event->type() == QEvent::FocusIn && watched->objectName() == QLatin1String("ComposeInput") &&
        watched != m_chatInput)
    {
        m_mentionPopup->hide();
        m_chatInput = static_cast<QLineEdit*>(watched);
    }
    if (watched == m_stage && event->type() == QEvent::Resize)
        positionStageOverlays();
    else if (watched == m_spectatorStrip && event->type() == QEvent::Resize)
        refreshSpectatorStrip();
    else if ((event->type() == QEvent::Resize || event->type() == QEvent::Move) &&
             (watched->objectName() == QLatin1String("ChatCard") || watched->objectName() == QLatin1String("Compose")))
        positionChatOverlays();
    else if (watched == m_chatInput && event->type() == QEvent::FocusOut)
        m_mentionPopup->hide();
    else if (watched == m_chatInput && event->type() == QEvent::KeyPress && m_mentionPopup->isVisible())
    {
        switch (static_cast<QKeyEvent*>(event)->key())
        {
            case Qt::Key_Up:
                m_mentionPopup->moveSelection(-1);
                return true;
            case Qt::Key_Down:
                m_mentionPopup->moveSelection(1);
                return true;
            case Qt::Key_Tab:
            case Qt::Key_Return:
            case Qt::Key_Enter:
                insertMention(m_mentionPopup->selectedName());
                return true;
            case Qt::Key_Escape:
                m_mentionPopup->hide();
                return true;
        }
    }
    return false;
}

void RollbackLobbyDialog::refreshViewerOverlays()
{
    m_viewerHost->refreshOverlays();
}

void RollbackLobbyDialog::refreshChatTabIcons()
{
    if (!m_chatTabs)
        return;
    const auto setChannelIcon = [this](int channel, const QString& name) {
        const QIcon icon(new ChatTabIconEngine(name));
        m_chatTabs->setTabIcon(m_chatTabs->tabIndex(channel), icon);
        if (auto* tabs = m_chatPanels.value(channel).tabs)
            tabs->setTabIcon(tabs->tabIndex(channel), icon);
    };
    setChannelIcon(kChatTabLobby, QStringLiteral("global-line"));
    setChannelIcon(kChatTabRoom, QStringLiteral("n64-controller"));
    refreshSpectatorTab();
}

void RollbackLobbyDialog::alertFrom(quint64 userId)
{
    if (m_doNotDisturb)
        return;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const auto last = m_lastAlertMs.constFind(userId);
    if (last != m_lastAlertMs.constEnd() && now - *last < kAlertIntervalMs)
        return;
    m_lastAlertMs.insert(userId, now);
    QApplication::alert(this);
    QApplication::beep();
}

// ──────────────────────────────────────────────────────────────────────
//  The player menu
// ──────────────────────────────────────────────────────────────────────

quint64 RollbackLobbyDialog::userIdForName(const QString& name) const
{
    for (const auto& user : m_client->users())
    {
        if (user.username.compare(name, Qt::CaseInsensitive) == 0)
            return user.id;
    }
    return 0;
}

void RollbackLobbyDialog::showPlayerMenuForName(const QString& name, const QPoint& globalPos)
{
    if (const quint64 userId = userIdForName(name))
    {
        showPlayerMenu(userId, globalPos);
        return;
    }
    if (name.isEmpty())
        return;

    // Someone who isn't in the lobby now (a name in the challenge log): what
    // needs them online is there but greyed out, and ignoring goes by name.
    LobbyMenu menu(this);
    menu.addHeaderWidget(new PlayerMenuHeader(name, QString(), LobbyTheme::tokens().faint, tr("Offline"), &menu));
    const QString offline = tr("Offline");
    if (m_client->socialSupported())
    {
        menu.addDisabledItem(QStringLiteral("sword-fill"), m_currentRoomId != 0 ? tr("Invite to your room") : tr("Challenge…"),
                             offline);
        menu.addDisabledItem(QStringLiteral("mail-line"), tr("Send a message"), offline);
    }
    menu.addDisabledItem(QStringLiteral("at-line"), tr("Mention in chat"), offline);
    menu.addSeparator();
    addIgnoreItems(menu, name);
    menu.exec(globalPos);
}

void RollbackLobbyDialog::addIgnoreItems(LobbyMenu& menu, const QString& name)
{
    // Each one leaves the menu open, so both can be set in one go.
    QAction* challenges = menu.addCheckItem(QStringLiteral("forbid-line"), tr("Ignore challenges"), ignoresChallenges(name));
    challenges->setObjectName("IgnoreChallengesAction");
    connect(challenges, &QAction::toggled, this,
            [this, name](bool on) { setIgnored(name, on, ignoresMessages(name)); });
    QAction* messages = menu.addCheckItem(QStringLiteral("forbid-line"), tr("Ignore messages"), ignoresMessages(name));
    messages->setObjectName("IgnoreMessagesAction");
    connect(messages, &QAction::toggled, this,
            [this, name](bool on) { setIgnored(name, ignoresChallenges(name), on); });
}

void RollbackLobbyDialog::showPlayerMenu(quint64 userId, const QPoint& globalPos)
{
    showPlayerMenuOn(this, userId, globalPos);
}

void RollbackLobbyDialog::showPlayerMenuOn(QWidget* owner, quint64 userId, const QPoint& globalPos, QWidget* opener)
{
    const auto found = m_client->users().constFind(userId);
    if (found == m_client->users().constEnd() || m_client->isOnThisPc(userId))
        return;
    // A copy: the menu runs an event loop, and presence can change under it.
    const LobbyClient::LobbyUser user = *found;
    const QString name = user.username;
    const bool social = m_client->socialSupported();
    const bool inMyRoom = m_currentRoomId != 0 && user.currentRoomId == m_currentRoomId;
    const bool playing = user.state == QLatin1String("playing");
    const auto theirRoom = m_client->rooms().constFind(user.currentRoomId);
    const bool hasRoom = user.currentRoomId != 0 && theirRoom != m_client->rooms().constEnd();

    QString status;
    if (inMyRoom)
        status = tr("In your room");
    else if (playing && hasRoom)
        status = tr("Playing %1").arg(theirRoom->romName);
    else if (hasRoom)
        status = theirRoom->name;
    else
        status = stateGlyph(user.state);
    const int measured = m_client->measuredPingMs(userId);
    const int estimate = m_client->predictedPingMs(userId);
    if (measured >= 0)
        status += tr(" · %1 ms").arg(measured);
    else if (estimate > 0)
        status += tr(" · ~%1 ms").arg(estimate);
    const QString connection = ConnectionGlyph::displayName(user.connection);
    if (!connection.isEmpty())
        status += QStringLiteral(" · ") + connection;

    LobbyMenu menu(owner);
    if (opener)
        menu.setNoReplayFor(opener);
    menu.addHeaderWidget(new PlayerMenuHeader(name, user.anonymous ? QString() : user.country,
                                              presenceColor(user.state), status, &menu));

    if (social && !inMyRoom)
    {
        const QString title = m_currentRoomId != 0 ? tr("Invite to your room") : tr("Challenge…");
        auto* action = menu.addItem(QStringLiteral("sword-fill"), title);
        const auto updateAction = [this, action, userId, &menu]() {
            const auto user = m_client->users().constFind(userId);
            const QString why = user == m_client->users().constEnd() ? tr("Offline") : challengeUnavailableReason(*user);
            menu.setItemNote(action, why);
            action->setEnabled(why.isEmpty());
        };
        updateAction();
        connect(m_cooldownTimer, &QTimer::timeout, &menu, updateAction);
        connect(action, &QAction::triggered, this, [this, userId]() { startChallenge(userId); });
    }
    if (social)
    {
        if (!user.social)
            menu.addDisabledItem(QStringLiteral("mail-line"), tr("Send a message"), tr("Needs an update"));
        else if (!canMessage(user))
            menu.addDisabledItem(QStringLiteral("mail-line"), tr("Send a message"), tr("Not taking messages"));
        else
        {
            connect(menu.addItem(QStringLiteral("mail-line"), tr("Send a message")), &QAction::triggered, this,
                    [this, userId]() { openPrivateMessage(userId); });
        }
    }
    connect(menu.addItem(QStringLiteral("at-line"), tr("Mention in chat")), &QAction::triggered, this,
            [this, name]() { startMention(name); });

    if (hasRoom && !inMyRoom && (m_currentRoomId == 0 || aloneInRoom()))
    {
        const quint64 roomId = user.currentRoomId;
        if (theirRoom->state == QLatin1String("in_game"))
        {
            const bool canWatch = theirRoom->broadcasting && theirRoom->matchId != 0 &&
                                  !localRomPathForMd5(theirRoom->romMd5).isEmpty() && !isOwnMatch(theirRoom.value());
            if (canWatch)
            {
                connect(menu.addItem(QStringLiteral("eye-line"), tr("Watch match")), &QAction::triggered, this,
                        [this, roomId]() { onMatchWatchRequested(roomId); });
                // The way Watch doesn't go (kWatchOpensViewerWindow). A match
                // watched already is on screen, wherever it is.
                if (kWatchOpensViewerWindow)
                {
                    if (m_currentRoomId == 0 && !watchingStream(theirRoom->matchId))
                        connect(menu.addItem(QStringLiteral("home-4-line"), tr("Watch in Main Window")),
                                &QAction::triggered, this, [this, roomId]() { requestWatch(roomId, false); });
                }
                else
                {
                    connect(menu.addItem(QStringLiteral("external-link-line"), tr("Watch in New Window")),
                            &QAction::triggered, this, [this, roomId]() { onMatchWatchInWindowRequested(roomId); });
                }
            }
        }
        else if (!theirRoom->privateRoom)
        {
            connect(menu.addItem(QStringLiteral("login-box-line"), tr("Join room")), &QAction::triggered, this,
                    [this, roomId]() { onRoomJoinRequested(roomId); });
        }
    }

    menu.addSeparator();
    addIgnoreItems(menu, name);

    // The host's kick, for someone seated in their room.
    if (inMyRoom && m_currentRoomHostId == m_client->selfUserId())
    {
        menu.addHeading(QStringLiteral("vip-crown-fill"), tr("Your room"), false);
        connect(menu.addDangerItem(QStringLiteral("user-unfollow-line"), tr("Remove from room")),
                &QAction::triggered, this, [this, owner, userId, name]() {
            if (QMessageBox::question(owner, tr("Remove player"),
                    QString(tr("Remove %1 from the match?")).arg(name),
                    QMessageBox::Yes | QMessageBox::No, QMessageBox::No) == QMessageBox::Yes)
                m_client->kickFromRoom(userId);
        });
    }

    if (m_client->isModerator())
    {
        menu.addHeading(QStringLiteral("shield-star-fill"), tr("Moderator"), true);
        if (m_client->isModeratorUser(userId))
        {
            // The server refuses these; saying so here saves the trip.
            menu.addDisabledItem(QStringLiteral("logout-circle-r-line"), tr("Kick from lobby"), tr("Is a moderator"));
            menu.addDisabledItem(QStringLiteral("volume-mute-line"), tr("Mute"), QString());
            menu.addDisabledItem(QStringLiteral("auction-line"), tr("Ban…"), QString());
        }
        else
        {
            connect(menu.addItem(QStringLiteral("logout-circle-r-line"), tr("Kick from lobby")),
                    &QAction::triggered, this, [this, name]() { m_client->sendModAction(QStringLiteral("kick"), name); });
            LobbyMenu* mute = menu.addSubmenu(QStringLiteral("volume-mute-line"), tr("Mute"));
            const std::pair<QString, QString> durations[] = {
                { tr("10 minutes"), QStringLiteral("10m") },
                { tr("1 hour"), QStringLiteral("1h") },
                { tr("1 day"), QStringLiteral("1d") },
                { tr("Permanent"), QString() },
            };
            for (const auto& [label, duration] : durations)
            {
                connect(mute->addItem(QString(), label), &QAction::triggered, this, [this, name, duration]() {
                    m_client->sendModAction(QStringLiteral("mute"), name, duration);
                });
            }
            mute->addSeparator();
            connect(mute->addItem(QString(), tr("With a reason…")), &QAction::triggered, this,
                    [this, owner, name]() { openSanctionDialog(false, name, owner); });
            connect(menu.addDangerItem(QStringLiteral("auction-line"), tr("Ban…")), &QAction::triggered, this,
                    [this, owner, name]() { openSanctionDialog(true, name, owner); });
        }
    }

    menu.exec(globalPos);
}

void RollbackLobbyDialog::showUserMenu()
{
    LobbyMenu menu(this);
    menu.setAttribute(Qt::WA_AlwaysShowToolTips);
    if (m_client->socialSupported())
    {
        connect(menu.addItem(QStringLiteral("forbid-line"), tr("Ignored players…")), &QAction::triggered,
                this, &RollbackLobbyDialog::showIgnoredPlayers);
        menu.addSeparator();
    }

    // The switches: an icon, the words and the switch in the menu's columns.
    // They're the menu's rows, so the arrow keys reach them and Space flips one.
    const auto addToggle = [&menu](const char* objectName, const QString& iconName, const QString& text,
                                   const QString& tip, bool checked, bool enabled) {
        auto* toggle = new ToggleSwitch(text, &menu);
        toggle->setObjectName(QString::fromLatin1(objectName));
        toggle->setMenuRow(iconName);
        toggle->setToolTip(tip);
        toggle->setChecked(checked);
        toggle->setEnabled(enabled);
        menu.addLiveWidget(toggle);
        return toggle;
    };
    if (m_client->socialSupported())
    {
        // The lobby advertises whether you take challenges. Notification preferences are local.
        ToggleSwitch* challenges = addToggle("TakeChallenges", QStringLiteral("sword-fill"), tr("Allow challenges"),
                                             QString(), !m_client->challengesOff(), true);
        connect(challenges, &QCheckBox::toggled, this, [this](bool on) {
            m_client->setChallengesOff(!on);
            QSettings("RMG-K", "n02").setValue(kNoChallengesSetting, !on);
            if (!on)
            {
                // Those already waiting are over too.
                for (const auto& challenge : std::as_const(m_incomingChallenges))
                {
                    m_client->respondToChallenge(challenge.id, false);
                    logIncomingChallenge(challenge, ChallengeLogOutcome::YouDeclined);
                }
                m_incomingChallenges.clear();
            }
            refreshChallengeTray();
        });

        // Only where the lobby can hold back messages for us.
        if (m_client->pmSettingsSupported())
        {
            ToggleSwitch* messages = addToggle(
                "AllowPrivateMessages", QStringLiteral("mail-line"), tr("Allow private messages"),
                tr("Off: only players you've written to in the last 10 minutes, and moderators, can message you."),
                !m_client->privateMessagesOff(), true);
            connect(messages, &QCheckBox::toggled, this, [this](bool on) {
                m_client->setPrivateMessagesOff(!on);
                QSettings("RMG-K", "n02").setValue(kNoPrivateMessagesSetting, !on);
            });
        }

        ToggleSwitch* notifications = addToggle("LobbyNotifications", QStringLiteral("notification-line"),
                                                tr("Notifications"),
                                                tr("Sound and taskbar alerts for DMs, mentions, challenges and room joins.\n"
                                                   "When off, challenges and invites appear only in history. In-game chat stays visible."),
                                                !m_doNotDisturb, true);
        connect(notifications, &QCheckBox::toggled, this, [this](bool on) {
            m_doNotDisturb = !on;
            QSettings settings("RMG-K", "n02");
            settings.setValue(kDoNotDisturbSetting, m_doNotDisturb);
            settings.remove(kNoSoundsSetting);
        });
    }

    // A few of the settings, here as well as in Settings: the same stored
    // values, taking effect the way they do there. Shorter words here; the
    // tooltips say the rest.
    const auto addSetting = [&](const char* objectName, const QString& iconName, const QString& text, const QString& tip,
                                SettingsID id, bool enabled, bool reloadOsd) {
        ToggleSwitch* toggle = addToggle(objectName, iconName, text, tip, CoreSettingsGetBoolValue(id), enabled);
        connect(toggle, &QCheckBox::toggled, this, [this, id, reloadOsd](bool on) {
            CoreSettingsSetValue(id, on);
            CoreSettingsSave();
            if (reloadOsd)
            {
                OnScreenDisplayLoadOverlayVisibility();
                refreshViewerOverlays();
            }
        });
    };
    const char* const settingsContext = "UserInterface::Dialog::SettingsDialog";
    addSetting("HideLocationSwitch", QStringLiteral("map-pin-line"), tr("Hide my location"),
               QCoreApplication::translate(settingsContext,
                   "Hides your country flag from everyone.\n"
                   "Players in your game still exchange IP addresses — this hides the flag, not your traffic.\n"
                   "Applies the next time you connect."),
               SettingsID::Rollback_HideLocation, true, false);
    menu.addSeparator();
    addSetting("FullscreenOnStartSwitch", QStringLiteral("header-fullscreen"), tr("Fullscreen on start"),
               QString(), SettingsID::GUI_AutomaticFullscreen, true, false);
    // Both overlays follow the main on-screen display setting.
    const bool osd = CoreSettingsGetBoolValue(SettingsID::GUI_OnScreenDisplayEnabled);
    addSetting("PortLabelsSwitch", QStringLiteral("price-tag-line"), tr("In-game port labels"),
               QString(), SettingsID::GUI_OnScreenDisplayKailleraPortLabels, osd, true);
    addSetting("ViewerCountSwitch", QStringLiteral("eye-line"), tr("In-game spectator count"),
               QCoreApplication::translate("SettingsDialog",
                   "Displays in the top-left corner while playing or watching a match."),
               SettingsID::GUI_OnScreenDisplayLiveReplayStatus, osd, true);

    // How the whole app looks on this PC (Settings > Display has the same
    // choice, and the color), and how the lobby's panels sit. Each picks
    // straight away and leaves the menu open, so the change shows.
    menu.addHeading(QStringLiteral("palette-line"), tr("Appearance"), false);
    using Appearance = UserInterface::AppTheme::Appearance;
    auto* theme = new SegmentedChoice(&menu);
    theme->setObjectName("MenuThemeSegment");
    theme->setAccessibleDescription(tr("Theme"));
    theme->addChoice(QStringLiteral("system"), QStringLiteral("computer-line"), tr("System"));
    theme->addChoice(QStringLiteral("dark"), QStringLiteral("moon-line"), tr("Dark"));
    theme->addChoice(QStringLiteral("light"), QStringLiteral("sun-line"), tr("Light"));
    const Appearance appearance = UserInterface::AppTheme::appearance();
    theme->setCurrent(appearance == Appearance::Dark ? QStringLiteral("dark")
                      : appearance == Appearance::Light ? QStringLiteral("light") : QStringLiteral("system"));
    connect(theme, &SegmentedChoice::picked, this, [](const QString& key) {
        UserInterface::AppTheme::setAppearance(key == QLatin1String("dark") ? Appearance::Dark
                                               : key == QLatin1String("light") ? Appearance::Light : Appearance::System);
    });
    menu.addLiveWidget(theme);
    // The panels as cards with gaps around them, or docked edge to edge.
    auto* layout = new SegmentedChoice(&menu);
    layout->setObjectName("MenuLayoutSegment");
    layout->setAccessibleDescription(tr("Layout"));
    layout->addChoice(QStringLiteral("cards"), QStringLiteral("panels-cards"), tr("Cards"));
    layout->addChoice(QStringLiteral("docked"), QStringLiteral("panels-docked"), tr("Docked"));
    layout->setCurrent(m_docked ? QStringLiteral("docked") : QStringLiteral("cards"));
    connect(layout, &SegmentedChoice::picked, this, [this](const QString& key) {
        setDockedLayout(key == QLatin1String("docked"));
    });
    menu.addLiveWidget(layout);
    menu.addSeparator();
    menu.setToolTipsVisible(true);
    m_panelLayout->addMenuItems(menu);

    if (m_client->isModerator())
    {
        menu.addHeading(QStringLiteral("shield-star-fill"), tr("Moderator"), true);
        connect(menu.addItem(QStringLiteral("shield-star-line"), tr("Moderation…")), &QAction::triggered,
                this, &RollbackLobbyDialog::showModerationDialog);
        connect(menu.addItem(QStringLiteral("logout-box-r-line"), tr("Sign out of moderation")), &QAction::triggered,
                this, [this]() { m_client->sendAdminLogout(); });
    }
    menu.addSeparator();
    QAction* settings = menu.addItem(QStringLiteral("settings-3-line"), tr("Open settings"));
    settings->setEnabled(m_settingsAction && m_settingsAction->isEnabled());
    if (!settings->isEnabled())
        settings->setToolTip(tr("Settings can't be opened right now."));
    // Queued: they open once this menu has closed.
    connect(settings, &QAction::triggered, this, &RollbackLobbyDialog::settingsRequested, Qt::QueuedConnection);

    menu.execBelow(m_userChip, Qt::AlignRight);
}

// ──────────────────────────────────────────────────────────────────────
//  Ignoring
// ──────────────────────────────────────────────────────────────────────

bool RollbackLobbyDialog::ignoresChallenges(const QString& name) const
{
    return m_ignoredChallenges.contains(name, Qt::CaseInsensitive);
}

bool RollbackLobbyDialog::ignoresMessages(const QString& name) const
{
    return m_ignoredMessages.contains(name, Qt::CaseInsensitive);
}

void RollbackLobbyDialog::setIgnored(const QString& name, bool challenges, bool messages)
{
    const auto same = [&name](const QString& other) { return other.compare(name, Qt::CaseInsensitive) == 0; };
    m_ignoredChallenges.removeIf(same);
    m_ignoredMessages.removeIf(same);
    if (challenges)
        m_ignoredChallenges.append(name);
    if (messages)
        m_ignoredMessages.append(name);
    // The list older versions read holds everyone ignored either way.
    QStringList everyone = m_ignoredChallenges;
    for (const QString& other : std::as_const(m_ignoredMessages))
    {
        if (!everyone.contains(other, Qt::CaseInsensitive))
            everyone << other;
    }
    QSettings settings("RMG-K", "n02");
    settings.setValue(kIgnoredChallengesSetting, m_ignoredChallenges);
    settings.setValue(kIgnoredMessagesSetting, m_ignoredMessages);
    settings.setValue(kIgnoredSetting, everyone);
    if (challenges)
    {
        const auto pending = m_incomingChallenges;
        for (const auto& challenge : pending)
            if (same(challenge.fromUsername))
                answerChallenge(challenge.id, false);
    }
    // Their entries leave the log, or come back to it.
    refreshChallengeTray();
}

void RollbackLobbyDialog::showIgnoredPlayers()
{
    QList<IgnoredPlayer> players;
    const auto add = [&players, this](const QString& name) {
        const bool listed = std::any_of(players.cbegin(), players.cend(), [&name](const IgnoredPlayer& player) {
            return player.name.compare(name, Qt::CaseInsensitive) == 0;
        });
        if (!listed)
            players.append({ name, ignoresChallenges(name), ignoresMessages(name) });
    };
    for (const QString& name : std::as_const(m_ignoredChallenges))
        add(name);
    for (const QString& name : std::as_const(m_ignoredMessages))
        add(name);
    auto* dialog = new IgnoredPlayersDialog(players, this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    connect(dialog, &IgnoredPlayersDialog::ignoreChanged, this, &RollbackLobbyDialog::setIgnored);
    dialog->open();
}

// ──────────────────────────────────────────────────────────────────────
//  Challenges
// ──────────────────────────────────────────────────────────────────────

qint64 RollbackLobbyDialog::challengeCooldownSeconds(quint64 userId) const
{
    const qint64 left = m_challengeCooldownUntil.value(userId) - QDateTime::currentMSecsSinceEpoch();
    return left > 0 ? (left + 999) / 1000 : 0;
}

QString RollbackLobbyDialog::challengeUnavailableReason(const LobbyClient::LobbyUser& user) const
{
    const qint64 seconds = challengeCooldownSeconds(user.id);
    if (seconds > 0)
        return tr("%1s").arg(seconds);
    if (!user.social)
        return tr("Needs an update");
    if (user.noChallenges)
        return tr("Not taking challenges");
    if (user.state == QLatin1String("playing"))
        return tr("In a match");
    // A player can still invite to their own room while its match takes people.
    if (inLiveMatch() && !(m_roomSeatsInGame && m_roomLateJoin))
        return tr("You're playing");
    if (m_outgoingChallenge.id != 0)
        return tr("One at a time");
    // An invite needs a free seat. How many it needs isn't known here: the
    // lobby keeps how many players share a PC to itself.
    if (m_currentRoomId != 0)
    {
        if (m_roomMaxPlayers > 0 && m_roomSeatedCount >= m_roomMaxPlayers)
            return tr("Room is full");
        if (m_currentRoomState == QLatin1String("in_game"))
        {
            if (!m_roomLateJoin)
                return tr("Late join is off");
            if (lateJoinOtherBuild(user.id, 0))
                return tr("Different version");
            // The free seats may all be past the match's ports.
            if (std::none_of(std::begin(m_seats), std::end(m_seats), [this](const auto& seat) {
                    return seat.userId == 0 && seat.slot >= 1 && seat.slot <= m_roomMaxPlayers && !pastMatchPorts(seat.slot);
                }))
                return tr("No free port");
        }
    }
    return QString();
}

void RollbackLobbyDialog::showChallengeUnavailable(const LobbyClient::LobbyUser& user, const QString& why)
{
    // The challenge that's out has its own card up already.
    if (why == tr("One at a time"))
        return;

    QString title = tr("Can't challenge %1").arg(user.username);
    QString detail = why;
    QString icon = QStringLiteral("close-circle-line");
    const qint64 seconds = challengeCooldownSeconds(user.id);
    if (seconds > 0)
    {
        // Under the title, where it wraps: a title that long would lose the seconds.
        detail = challengeCooldownText(user.username, seconds);
    }
    else if (!user.social)
    {
        title = tr("%1 needs an update").arg(user.username);
        detail = tr("Their version of RMG-K can't receive challenges.");
    }
    else if (user.noChallenges)
    {
        title = tr("%1 isn't taking challenges").arg(user.username);
        detail = tr("They turned challenges off. You can still send them a message.");
        icon = QStringLiteral("forbid-line");
    }
    const int outcome = m_challengeTray->showOutcome(title, detail, Role::Muted, icon);
    if (seconds > 0)
    {
        m_cooldownOutcome = outcome;
        m_cooldownOutcomeUserId = user.id;
        m_cooldownOutcomeName = user.username;
    }
}

QString RollbackLobbyDialog::challengeCooldownText(const QString& name, qint64 seconds) const
{
    return tr("%1 declined your previous challenge (%2s)").arg(name, QString::number(seconds));
}

void RollbackLobbyDialog::tickCooldownOutcome()
{
    if (!m_challengeTray->isOutcomeShown(m_cooldownOutcome))
        return;
    const qint64 seconds = challengeCooldownSeconds(m_cooldownOutcomeUserId);
    if (seconds > 0)
        m_challengeTray->setOutcomeDetail(challengeCooldownText(m_cooldownOutcomeName, seconds));
    else
        m_challengeTray->clearOutcome();
}

void RollbackLobbyDialog::startChallenge(quint64 userId, const QString& preferredMd5)
{
    if (m_client->isOnThisPc(userId))
        return;
    const auto found = m_client->users().constFind(userId);
    if (found == m_client->users().constEnd())
    {
        m_challengeTray->showOutcome(tr("Can't challenge right now"), tr("Offline"), Role::Muted,
                                     QStringLiteral("close-circle-line"));
        return;
    }
    const QString why = challengeUnavailableReason(*found);
    if (!why.isEmpty())
    {
        showChallengeUnavailable(*found, why);
        return;
    }

    // From a room it's an invite to that room, so there's nothing to set up.
    if (m_currentRoomId != 0)
    {
        m_challengeTargetName = found->username;
        m_challengeTargetGame = m_currentRoomGame;
        m_challengeTargetMd5 = m_currentRoomMd5;
        m_client->sendChallenge(userId, QString(), QString(), QString(), false);
        return;
    }

    const auto selfUser = m_client->users().constFind(m_client->selfUserId());
    ChallengeDialogPlayer self;
    self.name = m_username;
    if (selfUser != m_client->users().constEnd())
    {
        self.name = selfUser->username;
        self.country = selfUser->anonymous ? QString() : selfUser->country;
        self.connection = selfUser->connection;
    }
    ChallengeDialogPlayer target;
    target.name = found->username;
    target.country = found->anonymous ? QString() : found->country;
    target.connection = found->connection;
    target.pingMs = m_client->measuredPingMs(userId);
    target.pingEstimate = target.pingMs < 0;
    if (target.pingEstimate)
    {
        const int estimate = m_client->predictedPingMs(userId);
        target.pingMs = estimate > 0 ? estimate : -1;
    }

    QList<QVariantMap> games;
    for (int i = 0; i < m_browseRomCombo->count(); ++i)
    {
        const QVariantMap game = m_browseRomCombo->itemData(i).toMap();
        if (!game.isEmpty())
            games << game;
    }

    // Challenging someone back starts on the game they wanted, if this PC has it.
    const QString selected = !preferredMd5.isEmpty() && !localRomPathForMd5(preferredMd5).isEmpty()
        ? preferredMd5 : selectedBrowseRom().value("md5").toString();
    auto* dialog = new ChallengeDialog(self, target, games, selected, this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setCoverLookup([this](const QString& md5) { return coverPathForMd5(md5); });
    connect(m_client, &LobbyClient::sharedGamesReceived, dialog, [dialog, userId](quint64 to, const QStringList& md5s) {
        if (to == userId)
            dialog->setSharedGames(md5s);
    });
    const QString targetName = found->username;
    connect(dialog, &QDialog::accepted, this, [this, dialog, userId, targetName]() {
        m_challengeTargetName = targetName;
        m_challengeTargetGame = dialog->romName();
        m_challengeTargetMd5 = dialog->romMd5();
        m_client->sendChallenge(userId, dialog->romName(), dialog->romMd5(), dialog->note(), dialog->liveReplay());
    });
    m_client->requestSharedGames(userId);
    m_challengeDialog = dialog;
    dialog->open();
}

void RollbackLobbyDialog::onChallengeSent(const LobbyClient::Challenge& challenge)
{
    m_challengeTray->clearOutcome();
    m_outgoingChallenge = challenge;
    expireChallengeLater(challenge.id, challenge.expiresAtMs);
    if (challenge.invite)
    {
        appendChatSystemLine(CHANNEL_ROOM, tr("Invited <b>%1</b> to the room").arg(challenge.toUsername.toHtmlEscaped()),
                             QStringLiteral("mail-send-line"));
    }
    refreshPlayBar();
    refreshChallengeTray();
}

void RollbackLobbyDialog::onChallengeIncoming(const LobbyClient::Challenge& challenge)
{
    // The sender just sees it go unanswered, so they can't tell they're ignored.
    // With challenges off, only an older lobby still sends them.
    if (m_client->challengesOff() || ignoresChallenges(challenge.fromUsername))
        return;
    // With notifications off it goes in the log and nowhere else: no card, no
    // sound, nothing over the game.
    if (m_doNotDisturb)
    {
        logIncomingChallenge(challenge, ChallengeLogOutcome::WhileNotificationsOff);
        return;
    }
    m_incomingChallenges.append(challenge);
    expireChallengeLater(challenge.id, challenge.expiresAtMs);
    // Only one this PC shows gets measured: an ignored sender never gets an
    // ICE connection to it.
    m_client->measureChallengePing(challenge);
    refreshChallengeTray();
    alertFrom(challenge.fromUserId);
    // Shown only if a game is running: someone watching can't see the lobby behind it.
    emit overlayMessage(tr("%1 challenges you. Open the lobby to answer.").arg(challenge.fromUsername));
}

void RollbackLobbyDialog::onChallengeMissed(const LobbyClient::Challenge& challenge, const QString& reason)
{
    // Turned away while this PC played: only the badge and the log say so. No
    // card, no sound, nothing over the game.
    if ((!reason.isEmpty() && reason != QLatin1String("busy")) || m_client->challengesOff() ||
        ignoresChallenges(challenge.fromUsername))
        return;
    logIncomingChallenge(challenge, ChallengeLogOutcome::WhilePlaying);
}

QList<ChallengeCardView> RollbackLobbyDialog::incomingChallengeViews()
{
    QList<ChallengeCardView> views;
    const auto& users = m_client->users();
    for (const LobbyClient::Challenge& challenge : std::as_const(m_incomingChallenges))
    {
        ChallengeCardView view;
        view.challengeId = challenge.id;
        view.invite = challenge.invite;
        view.fromName = challenge.fromUsername;
        if (const auto from = users.constFind(challenge.fromUserId); from != users.constEnd())
        {
            view.fromCountry = from->anonymous ? QString() : from->country;
            view.fromConnection = from->connection;
            view.fromPingMs = challengePingMs(challenge, false, &view.fromPingEstimate);
        }

        // Everyone on this PC plays. Only this PC's screen ever says so.
        const bool forSelf = challenge.toUserId == m_client->selfUserId();
        QStringList others;
        if (!forSelf)
            others << lobbyUserName(m_client->selfUserId());
        for (const auto& local : m_client->localPlayers())
        {
            if (local.userId != challenge.toUserId)
                others << local.name;
        }
        if (!others.isEmpty())
        {
            const QString forWhom = forSelf ? tr("For you") : tr("For %1").arg(challenge.toUsername);
            const QString alsoPlaying = others.size() == 1 ? tr("%1 plays too").arg(others.first())
                                                           : tr("%1 play too").arg(others.join(QStringLiteral(", ")));
            view.forDetail = forWhom + QStringLiteral(" · ") + alsoPlaying;
        }

        view.roomPlayers = challenge.roomPlayers;
        view.roomMaxPlayers = challenge.roomMaxPlayers;
        view.roomInGame = challenge.roomInGame;
        view.game = challenge.romName;
        view.coverPath = coverPathForMd5(challenge.romMd5);
        view.gameDetail = challenge.invite ? challenge.roomName
            : challenge.note.isEmpty() ? QString() : QStringLiteral("“%1”").arg(challenge.note);
        view.expiresAtMs = challenge.expiresAtMs;
        view.durationMs = 30'000;

        view.canAccept = !localRomPathForMd5(challenge.romMd5).isEmpty();
        if (!view.canAccept)
            view.warning = tr("You don't have this game");
        else if (m_currentRoomId != 0)
        {
            const auto room = m_client->rooms().constFind(m_currentRoomId);
            view.warning = room != m_client->rooms().constEnd() ? tr("Accepting leaves %1").arg(room->name)
                                                                : tr("Accepting leaves your room");
        }
        else if (m_quickMatchActive)
            view.warning = tr("Accepting stops your search");
        else if (m_spectatingMatchId != 0)
            view.warning = tr("Accepting stops watching");
        views << view;
    }
    return views;
}

OutgoingChallengeView RollbackLobbyDialog::outgoingChallengeView()
{
    OutgoingChallengeView view;
    if (m_outgoingChallenge.id == 0)
        return view;
    view.challengeId = m_outgoingChallenge.id;
    view.title = m_outgoingChallenge.invite ? tr("Invite sent") : tr("Challenge sent");
    view.waitingFor = tr("Waiting for %1").arg(m_outgoingChallenge.toUsername);
    view.toName = m_outgoingChallenge.toUsername;
    const auto to = m_client->users().constFind(m_outgoingChallenge.toUserId);
    if (to != m_client->users().constEnd() && !to->anonymous)
        view.toCountry = to->country;
    // Their ping, measured once the lobby's ping check lands, estimated till then.
    view.pingMs = challengePingMs(m_outgoingChallenge, true, &view.pingEstimate);
    view.game = m_outgoingChallenge.romName;
    view.coverPath = coverPathForMd5(m_outgoingChallenge.romMd5);
    view.expiresAtMs = m_outgoingChallenge.expiresAtMs;
    view.durationMs = 30'000;
    return view;
}

int RollbackLobbyDialog::challengePingMs(const LobbyClient::Challenge& challenge, bool outgoing, bool* estimate) const
{
    // The lobby's ping check measures under the id this PC knows them by.
    const quint64 other = outgoing ? challenge.toUserId : challenge.fromUserId;
    const quint64 pingId = challenge.pingPeerUserId != 0 ? challenge.pingPeerUserId : other;
    const int measured = m_client->measuredPingMs(pingId);
    *estimate = measured < 0;
    if (measured >= 0)
        return measured;
    const int guess = m_client->predictedPingMs(other);
    return guess > 0 ? guess : -1;
}

void RollbackLobbyDialog::answerChallenge(quint64 challengeId, bool accept)
{
    const auto found = std::find_if(m_incomingChallenges.cbegin(), m_incomingChallenges.cend(),
        [challengeId](const LobbyClient::Challenge& challenge) { return challenge.id == challengeId; });
    if (found == m_incomingChallenges.cend())
        return;
    const LobbyClient::Challenge challenge = *found;
    m_incomingChallenges.removeAt(int(found - m_incomingChallenges.cbegin()));
    if (accept)
    {
        stopWatchingForRoom();
        cancelPendingPingCheck();
        // Logged once the lobby says whether it went ahead.
        m_acceptedChallenge = challenge;
    }
    else
    {
        logIncomingChallenge(challenge, ChallengeLogOutcome::YouDeclined);
    }
    m_client->respondToChallenge(challenge.id, accept);
    refreshChallengeTray();
}

void RollbackLobbyDialog::cancelOutgoingChallenge()
{
    if (m_outgoingChallenge.id == 0)
        return;
    // Not waiting for the reply: there's none if the challenge has already ended.
    m_client->cancelChallenge(m_outgoingChallenge.id);
    m_outgoingChallenge = LobbyClient::Challenge{};
    refreshPlayBar();
    refreshChallengeTray();
}

// The lobby's word on how a challenge ended can go missing: its queue to this PC was
// full, or it overtook the message that started the challenge. Nothing else would end it.
void RollbackLobbyDialog::expireChallengeLater(quint64 challengeId, qint64 expiresAtMs)
{
    const qint64 left = expiresAtMs - QDateTime::currentMSecsSinceEpoch();
    QTimer::singleShot(std::max<qint64>(0, left) + kChallengeGraceMs, this, [this, challengeId]() {
        const bool waiting = m_outgoingChallenge.id == challengeId ||
            std::any_of(m_incomingChallenges.cbegin(), m_incomingChallenges.cend(),
                        [challengeId](const LobbyClient::Challenge& challenge) { return challenge.id == challengeId; });
        if (waiting)
            onChallengeEnded(challengeId, 0, QStringLiteral("timeout"));
    });
}

void RollbackLobbyDialog::stopWatchingForRoom()
{
    if (m_spectatingMatchId == 0)
        return;
    m_pendingSpectate = PendingSpectate{};
    emit spectateStreamClosed(QStringLiteral("stopped"));
}

void RollbackLobbyDialog::onChallengeEnded(quint64 challengeId, quint64 toUserId, const QString& result)
{
    // One this PC was asked: the card goes, and the log says how it ended.
    for (int i = 0; i < m_incomingChallenges.size(); ++i)
    {
        if (m_incomingChallenges.at(i).id != challengeId)
            continue;
        const LobbyClient::Challenge challenge = m_incomingChallenges.takeAt(i);
        // Busy: this PC went into a match before answering.
        ChallengeLogOutcome outcome = ChallengeLogOutcome::CouldNotGoAhead;
        if (result == QLatin1String("timeout") || result == QLatin1String("busy"))
            outcome = ChallengeLogOutcome::Missed;
        else if (result == QLatin1String("cancelled"))
            outcome = ChallengeLogOutcome::Withdrawn;
        logIncomingChallenge(challenge, outcome);
        refreshChallengeTray();
        return;
    }
    const bool mine = challengeId != 0 && challengeId == m_outgoingChallenge.id;
    if (challengeId != 0 && !mine)
    {
        // This PC's answer got there first, and saying yes landed in the room.
        if (challengeId == m_acceptedChallenge.id)
        {
            const LobbyClient::Challenge accepted = m_acceptedChallenge;
            m_acceptedChallenge = LobbyClient::Challenge{};
            const QString from = accepted.fromUsername.toHtmlEscaped();
            if (result == QLatin1String("accepted"))
            {
                appendChatSystemLine(CHANNEL_ROOM,
                    (accepted.invite ? tr("You accepted <b>%1</b>'s invite")
                                     : tr("You accepted <b>%1</b>'s challenge")).arg(from),
                    QStringLiteral("sword-fill"));
                logIncomingChallenge(accepted, ChallengeLogOutcome::YouAccepted);
            }
            else
            {
                // Too late: they went into a match or left while this was on its way.
                appendChatSystemLine(CHANNEL_LOBBY, tr("<b>%1</b>'s challenge can't go ahead any more.").arg(from),
                                     QStringLiteral("sword-fill"));
                logIncomingChallenge(accepted, ChallengeLogOutcome::CouldNotGoAhead);
            }
        }
        return;
    }

    QString name = m_challengeTargetName;
    if (mine)
        name = m_outgoingChallenge.toUsername;
    else if (name.isEmpty())
        name = lobbyUserName(toUserId);
    const quint64 targetId = mine ? m_outgoingChallenge.toUserId : toUserId;
    const bool invite = mine ? m_outgoingChallenge.invite : m_currentRoomId != 0;
    ChallengeLogEntry entry;
    entry.name = name;
    entry.incoming = false;
    entry.invite = invite;
    entry.game = mine ? m_outgoingChallenge.romName : m_challengeTargetGame;
    entry.md5 = mine ? m_outgoingChallenge.romMd5 : m_challengeTargetMd5;
    if (invite)
    {
        const auto room = m_client->rooms().constFind(m_currentRoomId);
        if (room != m_client->rooms().constEnd())
            entry.roomName = room->name;
    }
    if (mine)
        m_outgoingChallenge = LobbyClient::Challenge{};

    if (result == QLatin1String("accepted"))
    {
        if (!invite)
            stopWatchingForRoom();
        appendChatSystemLine(CHANNEL_ROOM,
            (invite ? tr("<b>%1</b> accepted your invite") : tr("<b>%1</b> accepted your challenge")).arg(name.toHtmlEscaped()),
            QStringLiteral("sword-fill"));
        logChallenge(entry, ChallengeLogOutcome::Accepted);
        refreshPlayBar();
        refreshChallengeTray();
        return;
    }
    // Called off from here, or one was already out: nothing to say or keep.
    if (result == QLatin1String("cancelled") || result == QLatin1String("pending"))
    {
        refreshPlayBar();
        refreshChallengeTray();
        return;
    }

    QString title;
    QString detail;
    Role role = Role::Muted;
    QString icon = QStringLiteral("close-circle-line");
    ChallengeLogOutcome outcome = ChallengeLogOutcome::Unavailable;
    if (result == QLatin1String("declined"))
    {
        title = tr("%1 declined").arg(name);
        outcome = ChallengeLogOutcome::Declined;
    }
    else if (result == QLatin1String("cooldown"))
    {
        title = tr("%1 declined a moment ago").arg(name);
        outcome = ChallengeLogOutcome::DeclinedRecently;
    }
    else if (result == QLatin1String("timeout"))
    {
        title = tr("No answer");
        detail = tr("%1 didn't answer in time.").arg(name);
        icon = QStringLiteral("time-line");
        outcome = ChallengeLogOutcome::NoAnswer;
    }
    else if (result == QLatin1String("busy"))
    {
        title = tr("%1 is busy").arg(name);
        detail = tr("They've just started a match. You can watch it from the Playing panel.");
        role = Role::Warn;
        icon = QStringLiteral("gamepad-line");
        outcome = ChallengeLogOutcome::InAMatch;
    }
    else if (result == QLatin1String("challenges_off"))
    {
        title = tr("%1 isn't taking challenges").arg(name);
        detail = tr("They turned challenges off. You can still send them a message.");
        icon = QStringLiteral("forbid-line");
        outcome = ChallengeLogOutcome::NotTakingChallenges;
    }
    else if (result == QLatin1String("no_game"))
    {
        title = tr("%1 doesn't have that game").arg(name);
        detail = tr("Try a game you both have.");
        role = Role::Warn;
        icon = QStringLiteral("error-warning-line");
        outcome = ChallengeLogOutcome::NoGame;
    }
    else if (result == QLatin1String("blocked_note"))
    {
        title = tr("Message blocked");
        detail = tr("The chat filter blocked your message. Try again without it.");
        role = Role::Warn;
        icon = QStringLiteral("error-warning-line");
        outcome = ChallengeLogOutcome::NoteBlocked;
    }
    else if (result == QLatin1String("version_mismatch"))
    {
        title = tr("%1 can't join this match").arg(name);
        detail = tr("They're on a different RMG-K version from the host. You can invite them once the match ends.");
        role = Role::Warn;
        icon = QStringLiteral("error-warning-line");
    }
    else if (result == QLatin1String("needs_update"))
    {
        title = tr("%1 needs an update").arg(name);
        detail = tr("Their version of RMG-K can't receive challenges.");
        outcome = ChallengeLogOutcome::NeedsUpdate;
    }
    else if (result == QLatin1String("too_fast"))
    {
        title = tr("That's a lot of challenges");
        detail = tr("Try again in a moment.");
        outcome = ChallengeLogOutcome::TooFast;
    }
    else
    {
        title = tr("Can't challenge right now");
        detail = tr("%1 can't take a challenge at the moment.").arg(name);
    }
    if (targetId && (outcome == ChallengeLogOutcome::Declined || outcome == ChallengeLogOutcome::DeclinedRecently))
    {
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        if (outcome == ChallengeLogOutcome::Declined || m_challengeCooldownUntil.value(targetId) <= now)
            m_challengeCooldownUntil.insert(targetId, now + 60000);
        m_cooldownTimer->start();
    }
    logChallenge(entry, outcome);

    // The room's chat says it too, where the room window covers the lobby.
    if (m_currentRoomId != 0)
        appendChatSystemLine(CHANNEL_ROOM, detail.isEmpty() ? title.toHtmlEscaped() : QStringLiteral("%1. %2").arg(title.toHtmlEscaped(), detail.toHtmlEscaped()), icon);
    m_challengeTray->showOutcome(title, detail, role, icon);
    refreshPlayBar();
    refreshChallengeTray();
}

void RollbackLobbyDialog::positionStageOverlays()
{
    if (!m_stage || !m_toast)
        return;
    m_toast->move(14, m_stage->height() - m_toast->height() - 14);
}

// ──────────────────────────────────────────────────────────────────────
//  The challenges tray and its log
// ──────────────────────────────────────────────────────────────────────

void RollbackLobbyDialog::scheduleChallengeTrayRefresh()
{
    if (m_challengeTrayRefreshQueued)
        return;
    m_challengeTrayRefreshQueued = true;
    QTimer::singleShot(0, this, &RollbackLobbyDialog::refreshChallengeTray);
}

void RollbackLobbyDialog::refreshChallengeTray()
{
    m_challengeTrayRefreshQueued = false;
    if (!m_challengeTray || !m_challengesButton || !m_client)
        return;
    const bool available = m_client->state() == LobbyClient::ConnectionState::Connected && m_client->socialSupported();
    m_challengesButton->setVisible(available);
    m_challengesButton->setUnseen(unseenChallengeCount());
    if (!available && m_challengeTray->isLogOpen())
    {
        m_challengeTray->setLogOpen(false);
        m_challengesButton->setOpen(false);
        m_freshLogKeys.clear();
    }
    m_challengeTray->setIncoming(incomingChallengeViews());
    m_challengeTray->setOutgoing(outgoingChallengeView());
    if (m_challengeTray->isLogOpen())
        m_challengeTray->setLogRows(challengeLogRows());
    m_challengeTray->setAvailable(available);
}

int RollbackLobbyDialog::unseenChallengeCount() const
{
    int unseen = 0;
    for (const ChallengeLogEntry& entry : ChallengeLog::session().entries())
    {
        if (!ignoresChallenges(entry.name))
            unseen += entry.unseen;
    }
    return unseen;
}

QString RollbackLobbyDialog::challengeOutcomeText(ChallengeLogOutcome outcome, Role* role) const
{
    *role = Role::Muted;
    switch (outcome)
    {
        case ChallengeLogOutcome::Missed:
            *role = Role::Warn;
            return tr("Missed");
        case ChallengeLogOutcome::WhilePlaying:
            *role = Role::Warn;
            return tr("While you were playing");
        case ChallengeLogOutcome::WhileNotificationsOff:
            *role = Role::Warn;
            return tr("While notifications were off");
        case ChallengeLogOutcome::Withdrawn:
            return tr("Withdrawn");
        case ChallengeLogOutcome::YouDeclined:
            return tr("You declined");
        case ChallengeLogOutcome::YouAccepted:
            *role = Role::Ok;
            return tr("You accepted");
        case ChallengeLogOutcome::CouldNotGoAhead:
            return tr("Couldn't go ahead");
        case ChallengeLogOutcome::Accepted:
            *role = Role::Ok;
            return tr("Accepted");
        case ChallengeLogOutcome::Declined:
            return tr("Declined");
        case ChallengeLogOutcome::DeclinedRecently:
            return tr("Declined a moment ago");
        case ChallengeLogOutcome::NoAnswer:
            return tr("No answer");
        case ChallengeLogOutcome::InAMatch:
            *role = Role::Warn;
            return tr("In a match");
        case ChallengeLogOutcome::NotTakingChallenges:
            return tr("Not taking challenges");
        case ChallengeLogOutcome::NoGame:
            *role = Role::Warn;
            return tr("Doesn't have the game");
        case ChallengeLogOutcome::NoteBlocked:
            *role = Role::Warn;
            return tr("Message blocked");
        case ChallengeLogOutcome::NeedsUpdate:
            return tr("Needs an update");
        case ChallengeLogOutcome::TooFast:
            return tr("Too many challenges");
        case ChallengeLogOutcome::Unavailable:
            return tr("Couldn't challenge");
    }
    return QString();
}

QList<ChallengeLogRowView> RollbackLobbyDialog::challengeLogRows() const
{
    QList<ChallengeLogRowView> rows;
    const bool inRoom = m_currentRoomId != 0;
    const auto& users = m_client->users();
    for (const ChallengeLogEntry& entry : ChallengeLog::session().entries())
    {
        if (ignoresChallenges(entry.name))
            continue;
        ChallengeLogRowView row;
        row.key = entry.key;
        row.name = entry.name;
        row.incoming = entry.incoming;
        row.game = entry.game;
        row.what = challengeOutcomeText(entry.outcome, &row.whatRole);
        row.timeMs = entry.timeMs;
        row.count = entry.count;
        row.fresh = entry.unseen > 0 || m_freshLogKeys.contains(entry.key);
        // From a room, the same button sends an invite to it.
        row.action = inRoom ? tr("Invite") : entry.incoming ? tr("Challenge back") : tr("Challenge again");

        // By name: ids change when people reconnect.
        const quint64 userId = userIdForName(entry.name);
        const auto user = users.constFind(userId);
        if (userId == 0 || user == users.constEnd())
        {
            row.unavailable = tr("Offline");
        }
        else
        {
            row.country = user->anonymous ? QString() : user->country;
            const bool here = m_client->isOnThisPc(userId);
            if (here)
                row.unavailable = tr("On this PC");
            else if (inRoom && user->currentRoomId == m_currentRoomId)
                row.unavailable = tr("In your room");
            else
                row.unavailable = challengeUnavailableReason(*user);
            row.canMessage = !here && user->social && canMessage(*user);
        }

        QStringList tip;
        if (entry.invite && !entry.roomName.isEmpty())
            tip << tr("Room invite: %1").arg(entry.roomName);
        if (!entry.game.isEmpty())
            tip << entry.game;
        if (!entry.forName.isEmpty())
            tip << tr("For %1").arg(entry.forName);
        tip << QDateTime::fromMSecsSinceEpoch(entry.timeMs).toString(QStringLiteral("hh:mm:ss"));
        row.tip = tip.join(QLatin1Char('\n'));
        rows << row;
    }
    return rows;
}

void RollbackLobbyDialog::logIncomingChallenge(const LobbyClient::Challenge& challenge, ChallengeLogOutcome outcome)
{
    ChallengeLogEntry entry;
    entry.name = challenge.fromUsername;
    entry.incoming = true;
    entry.invite = challenge.invite;
    entry.game = challenge.romName;
    entry.md5 = challenge.romMd5;
    entry.roomName = challenge.roomName;
    if (challenge.toUserId != 0 && challenge.toUserId != m_client->selfUserId())
        entry.forName = challenge.toUsername;
    logChallenge(entry, outcome);
}

void RollbackLobbyDialog::logChallenge(ChallengeLogEntry entry, ChallengeLogOutcome outcome)
{
    if (entry.name.isEmpty() || ignoresChallenges(entry.name))
        return;
    entry.outcome = outcome;
    entry.timeMs = QDateTime::currentMSecsSinceEpoch();
    // Seen as it happens only by someone looking at the open log.
    const bool looking = m_challengeTray->isLogOpen() && isActiveWindow();
    ChallengeLog::session().add(entry, looking);
    scheduleChallengeTrayRefresh();
}

void RollbackLobbyDialog::toggleChallengeLog()
{
    if (m_challengeTray->isLogOpen())
        closeChallengeLog();
    else
        openChallengeLog();
}

void RollbackLobbyDialog::openChallengeLog()
{
    // What nobody had seen stays marked while the log is open, and counts as seen now.
    m_freshLogKeys.clear();
    for (const ChallengeLogEntry& entry : ChallengeLog::session().entries())
    {
        if (entry.unseen > 0)
            m_freshLogKeys.insert(entry.key);
    }
    ChallengeLog::session().markSeen();
    dismissMissedChallengesSummary();
    m_challengeTray->setLogOpen(true);
    m_challengesButton->setOpen(true);
    refreshChallengeTray();
}

void RollbackLobbyDialog::closeChallengeLog()
{
    m_challengeTray->setLogOpen(false);
    onChallengeLogClosed();
}

void RollbackLobbyDialog::onChallengeLogClosed()
{
    m_challengesButton->setOpen(false);
    m_freshLogKeys.clear();
    refreshChallengeTray();
}

void RollbackLobbyDialog::onChallengeLogAction(quint64 key)
{
    const auto& entries = ChallengeLog::session().entries();
    const auto entry = std::find_if(entries.cbegin(), entries.cend(),
                                    [key](const ChallengeLogEntry& other) { return other.key == key; });
    if (entry == entries.cend())
        return;
    const quint64 userId = userIdForName(entry->name);
    const auto user = m_client->users().constFind(userId);
    // The row's button only shows when this would work, but presence can change under a click.
    if (userId == 0 || user == m_client->users().constEnd() || m_client->isOnThisPc(userId) ||
        !challengeUnavailableReason(*user).isEmpty())
    {
        refreshChallengeTray();
        return;
    }
    startChallenge(userId, entry->md5);
}

void RollbackLobbyDialog::onChallengeLogMessage(quint64 key)
{
    const auto& entries = ChallengeLog::session().entries();
    const auto entry = std::find_if(entries.cbegin(), entries.cend(),
                                    [key](const ChallengeLogEntry& other) { return other.key == key; });
    if (entry == entries.cend())
        return;
    const quint64 userId = userIdForName(entry->name);
    const auto user = m_client->users().constFind(userId);
    if (userId == 0 || user == m_client->users().constEnd() || !user->social || !canMessage(*user))
        return;
    // The conversation opens in the chat, which the log may cover.
    closeChallengeLog();
    openPrivateMessage(userId);
}

void RollbackLobbyDialog::noteSelfPresence()
{
    const auto self = m_client->users().constFind(m_client->selfUserId());
    const bool playing = self != m_client->users().constEnd() && self->state == QLatin1String("playing");
    if (playing == m_selfPlaying)
        return;
    m_selfPlaying = playing;
    if (playing)
    {
        m_playingSinceMs = QDateTime::currentMSecsSinceEpoch();
        return;
    }
    showMissedChallengesSummary();
}

void RollbackLobbyDialog::showMissedChallengesSummary()
{
    // A summary still up from an earlier match takes in this one's too.
    const qint64 since = m_missedSummarySinceMs != 0 ? m_missedSummarySinceMs : m_playingSinceMs;
    int count = 0;
    QStringList names;
    for (const ChallengeLogEntry& entry : ChallengeLog::session().entries())
    {
        if (entry.unseen <= 0 || entry.timeMs < since || ignoresChallenges(entry.name))
            continue;
        count += entry.unseen;
        if (!names.contains(entry.name, Qt::CaseInsensitive))
            names << entry.name;
    }
    if (count == 0)
        return;
    m_missedSummarySinceMs = since;
    // The log lists them newest first; the summary goes in the order they came.
    std::reverse(names.begin(), names.end());
    const QString title = count == 1 ? tr("1 challenge while you were playing")
                                     : tr("%1 challenges while you were playing").arg(count);
    const QString who = names.size() <= kSummaryNames
        ? names.join(QStringLiteral(", "))
        : tr("%1 and %2 more").arg(names.mid(0, kSummaryNames).join(QStringLiteral(", "))).arg(names.size() - kSummaryNames);
    m_challengeTray->setSummary(title, who);
}

void RollbackLobbyDialog::dismissMissedChallengesSummary()
{
    m_missedSummarySinceMs = 0;
    m_challengeTray->setSummary(QString(), QString());
}

// ──────────────────────────────────────────────────────────────────────
//  Private messages
// ──────────────────────────────────────────────────────────────────────

void RollbackLobbyDialog::openPrivateMessage(quint64 userId)
{
    const auto found = m_client->users().constFind(userId);
    if (found == m_client->users().constEnd() || m_client->isOnThisPc(userId))
        return;
    // Carry on any conversation they're already in with this PC.
    quint64 local = m_privateChats->localFor(userId);
    if (local == 0)
        local = m_client->selfUserId();
    m_privateChats->conversation(local, lobbyUserName(local), userId, found->username, local == m_client->selfUserId());
    refreshPrivateMessageStatus(userId);
    m_privateChats->open(local, userId);
}

bool RollbackLobbyDialog::canMessage(const LobbyClient::LobbyUser& user) const
{
    if (!user.noPrivateMessages || m_client->isModerator())
        return true;
    const auto wrote = m_pmReceivedMs.constFind(user.id);
    return wrote != m_pmReceivedMs.constEnd() &&
           QDateTime::currentMSecsSinceEpoch() - *wrote < kPmReplyWindowMs;
}

void RollbackLobbyDialog::sendCurrentPrivateMessage(const QString& text)
{
    if (const PrivateConversation* pm = m_privateChats->conversationAt(activeChatTab()))
        m_client->sendPrivateMessage(pm->remoteId, pm->localId, text);
}

void RollbackLobbyDialog::onPrivateMessage(const LobbyClient::ChatMessage& msg)
{
    const bool outgoing = m_client->isOnThisPc(msg.fromUserId);
    if (!outgoing && !msg.fromAdmin && ignoresMessages(msg.fromUsername))
        return;
    const quint64 local = outgoing ? msg.fromUserId : msg.toUserId;
    const quint64 remote = outgoing ? msg.toUserId : msg.fromUserId;
    const QString localName = outgoing ? msg.fromUsername : msg.toUsername;
    const QString remoteName = outgoing ? msg.toUsername : msg.fromUsername;

    ChatView* view = m_privateChats->conversation(local, localName, remote, remoteName, local == m_client->selfUserId());
    refreshPrivateMessageStatus(remote);
    const auto ts = QDateTime::fromMSecsSinceEpoch(msg.serverTimeMs).toString("hh:mm");
    view->addLine(chatMessageHtml(ts, msg.fromUserId, msg.fromUsername, chatBodyHtml(msg.message, nullptr), msg.fromAdmin, outgoing));
    // Its tab shows up if it isn't open, but never takes over the one being read.
    m_privateChats->noteMessage(local, remote, msg.serverTimeMs, !outgoing);
    if (outgoing)
        return;

    m_lastPmLocal = local;
    m_lastPmRemote = remote;
    // They can be answered for a while even if they take no messages.
    m_pmReceivedMs.insert(remote, QDateTime::currentMSecsSinceEpoch());
    const auto sender = m_client->users().constFind(remote);
    if (QTreeWidgetItem* row = m_userItems.value(remote); row && sender != m_client->users().constEnd())
        refreshPlayerRow(row, *sender);
    refreshChatInput();
    const bool looking = m_privateChats->isCurrent(local, remote);
    if (!looking)
        alertFrom(remote);
    // Not roomChatReceived: that also writes the line into a saved replay.
    emit overlayMessage(tr("%1 (private): %2").arg(msg.fromUsername, msg.message));
}

void RollbackLobbyDialog::onPrivateMessageFailed(quint64 toUserId, const QString& reason)
{
    ChatView* view = m_privateChats->existingView(toUserId);
    if (!view)
        return;
    QString why = tr("That message couldn't be delivered.");
    if (reason == QLatin1String("user_gone"))
        why = tr("They've left the lobby, so that message went nowhere.");
    else if (reason == QLatin1String("needs_update"))
        why = tr("Their version of RMG-K can't receive private messages.");
    else if (reason == QLatin1String("pms_off"))
        why = tr("They aren't taking private messages, so that one wasn't delivered.");
    view->addLine(QString("<i style='color:%1;'>%2</i>").arg(LobbyTheme::tokens().muted.name(), why.toHtmlEscaped()));
}

void RollbackLobbyDialog::refreshPrivateMessageStatus(quint64 userId)
{
    const auto found = m_client->users().constFind(userId);
    if (found == m_client->users().constEnd())
        return;
    QString status = stateGlyph(found->state);
    const int measured = m_client->measuredPingMs(userId);
    const int estimate = m_client->predictedPingMs(userId);
    if (measured >= 0)
        status += tr(" · %1 ms").arg(measured);
    else if (estimate > 0)
        status += tr(" · ~%1 ms").arg(estimate);
    m_privateChats->setRemoteStatus(userId, found->state, status, found->anonymous ? QString() : found->country,
                                    found->social && found->state != QLatin1String("playing"));
    // Whether they take messages may have changed under the open conversation.
    const auto matches = [this, userId](int tab) {
        const auto* pm = m_privateChats->conversationAt(tab);
        return pm && pm->remoteId == userId;
    };
    if (matches(m_chatTabs->currentTab()) || std::any_of(m_chatPanels.keyBegin(), m_chatPanels.keyEnd(), matches))
        refreshChatInput();
}

// ──────────────────────────────────────────────────────────────────────
//  Spectator chat, as a player
// ──────────────────────────────────────────────────────────────────────

void RollbackLobbyDialog::refreshPlayerSpectatorChat()
{
    if (!m_chatTabs || !m_client)
        return;

    // Out of the room, a player's tab goes, lines and all. So it does where the
    // lobby neither lets players read spectator chat nor names who's watching
    // (also when its operator turns the chat off mid-match): the tab would be
    // just a count.
    const bool tabUseful = m_client->spectatorChatSupported() || m_client->viewerListSupported();
    if (m_currentRoomId == 0 || !tabUseful)
    {
        if (m_playerChatMatchId != 0)
        {
            m_spectateChatLines.remove(m_playerChatMatchId);
            m_playerChatMatchId = 0;
            m_playerChatLive = false;
            // Streams being watched keep the tab.
            refreshSpectatorChatAvailability();
        }
        // A stream watched from the lobby: its count changes with the list.
        refreshSpectatorStrip();
        if (m_currentRoomId != 0)
            refreshRoomTitleTip();
        return;
    }
    const auto room = m_client->rooms().constFind(m_currentRoomId);
    if (room == m_client->rooms().constEnd())
        return; // this room's first listing hasn't arrived yet

    // A broadcast match gets the tab: who's watching, and, where the lobby
    // lets players read it, its spectators' chat (live while it runs).
    const bool broadcast = m_currentMatchId != 0 && room->broadcasting && room->matchId == m_currentMatchId;
    const bool live = broadcast && m_client->spectatorChatSupported();
    const bool wasLive = m_playerChatLive;
    if (broadcast && m_playerChatMatchId != m_currentMatchId)
    {
        if (m_playerChatMatchId != 0)
            m_spectateChatLines.remove(m_playerChatMatchId);
        m_playerChatMatchId = m_currentMatchId;
        // Live from here where the lobby allows it, so the tab shows this
        // match's chat (chatStream); either way it's the stream the tab shows.
        m_playerChatLive = live;
        m_spectateChatLines.remove(m_playerChatMatchId);
        m_pendingMentions[kChatTabSpectators].clear();
        setChatTabAvailable(kChatTabSpectators, true);
        refreshSpectateChatView(true);
        if (live)
            appendSpectateSystemLine(m_playerChatMatchId,
                                     tr("Spectators' comments show up here, and they can see your replies."),
                                     QStringLiteral("eye-line"));
        setChatUnread(kChatTabSpectators, 0);
    }
    else if (!live && wasLive)
    {
        const int unread = m_chatUnread[kChatTabSpectators];
        appendSpectateSystemLine(m_playerChatMatchId, tr("Spectator chat is closed until your next match."),
                                 QStringLiteral("eye-line"));
        setChatUnread(kChatTabSpectators, unread);
    }
    const bool changed = live != wasLive;
    m_playerChatLive = live;
    refreshSpectatorStrip();
    refreshRoomTitleTip();
    if (changed)
    {
        // Also hands the tab back to a stream being watched, if any.
        refreshSpectateChatView();
        refreshSpectatorTab();
        refreshChatInput();
    }
}

void RollbackLobbyDialog::onSpectatorChatSharingChanged()
{
    // A player's own match keeps its tab where the lobby names who's watching
    // (refreshPlayerSpectatorChat). Its chat closes or opens afresh: the lines
    // so far, a half-typed reply and the unread count go either way.
    const quint64 tracked = m_playerChatMatchId;
    if (m_playerChatMatchId != 0)
    {
        const bool shown = m_chatStreamShown == m_playerChatMatchId;
        m_spectateChatLines.remove(m_playerChatMatchId);
        m_pendingMentions[kChatTabSpectators].clear();
        m_playerChatLive = false;
        if (shown)
        {
            m_chatDrafts.remove(kChatTabSpectators);
            if (m_topDraftTab == kChatTabSpectators)
                m_chatTopInput->clear();
            if (m_chatPanels.contains(kChatTabSpectators))
                m_chatPanels.value(kChatTabSpectators).input->clear();
            refreshSpectateChatView(true);
        }
        setChatUnread(kChatTabSpectators, 0);
    }
    refreshPlayerSpectatorChat();
    // A tab that just appeared for the match says so itself.
    if (m_playerChatLive && tracked != 0 && m_playerChatMatchId == tracked)
    {
        appendSpectateSystemLine(m_playerChatMatchId,
                                 tr("Spectators' comments show up here, and they can see your replies."),
                                 QStringLiteral("eye-line"));
        setChatUnread(kChatTabSpectators, 0);
    }
    // Those watching: whether the players read along (the tab's tooltip, the
    // message box).
    refreshSpectatorStrip();
    refreshSpectatorTab();
    refreshChatInput();
}

bool RollbackLobbyDialog::ownSpectatorChatOff() const
{
    return m_client && !m_client->spectatorChatSupported() && m_playerChatMatchId != 0 &&
           m_chatStreamShown == m_playerChatMatchId;
}

void RollbackLobbyDialog::refreshSpectatorTab()
{
    const int index = m_chatTabs->tabIndex(kChatTabSpectators);
    m_chatTabs->setTabIcon(index, QIcon(new ChatTabIconEngine(QStringLiteral("eye-line"))));
    m_spectatorEye->setColorOverride(LobbyTheme::tokens().stateWatch);

    const bool shared = m_client && m_client->spectatorChatSupported();
    const bool own = m_playerChatMatchId != 0 && m_chatStreamShown == m_playerChatMatchId;
    QStringList tip;
    tip << tr("Spectators");
    if (!own && !shared)
        tip << tr("The players can't see it.");
    // With several streams open, which one this is; pick another in the
    // Watching strip.
    const int streams = (m_spectatingMatchId != 0 ? 1 : 0) + (m_viewerHost ? m_viewerHost->count() : 0);
    if (!own && streams > 1)
        tip << tr("This is %1's chat. Click another stream under Watching to switch.").arg(m_streamTitles.value(m_chatStreamShown));
    m_chatTabs->setTabToolTip(index, tip.join(QLatin1Char('\n')));
    if (auto* tabs = m_chatPanels.value(kChatTabSpectators).tabs)
    {
        const int at = tabs->tabIndex(kChatTabSpectators);
        tabs->setTabIcon(at, m_chatTabs->tabIcon(index));
        tabs->setTabToolTip(at, m_chatTabs->tabToolTip(index));
    }
}

void RollbackLobbyDialog::refreshSpectatorStrip()
{
    if (!m_spectatorStrip || !m_client || !m_spectatorChatToggle)
        return;
    // A player's own match (live, or over until the next), or a match watched.
    const bool own = m_playerChatMatchId != 0 && m_chatStreamShown == m_playerChatMatchId;
    const bool watching = !own && m_chatStreamShown != 0 && watchingStream(m_chatStreamShown);
    int viewers = -1;
    QList<quint64> viewerIds;
    const auto& rooms = m_client->rooms();
    if (own)
    {
        const auto room = rooms.constFind(m_currentRoomId);
        if (room != rooms.constEnd())
        {
            viewers = room->viewerCount;
            viewerIds = room->viewerIds;
        }
    }
    else if (watching)
    {
        for (const auto& room : rooms)
        {
            if (room.matchId == m_chatStreamShown)
            {
                viewers = room.viewerCount;
                viewerIds = room.viewerIds;
                break;
            }
        }
    }
    m_spectatorStrip->setVisible(own || watching);
    m_spectatorCount->setText(tr("%1 watching").arg(std::max(viewers, 0)));
    m_spectatorListToggle->setVisible(viewers >= 0);
    // Where the lobby keeps its spectators' chat from the players, a player's
    // tab is only who's watching: no chat, and no switches for it. Show chat
    // keeps the player's own choice for when it's back.
    const bool chatOff = own && !m_client->spectatorChatSupported();
    const bool chatShown = !chatOff && !m_spectatorChatHidden;
    // Comments over the game are a player's; with the chat hidden there are none.
    m_spectatorOverlayToggle->setVisible(own && !chatOff);
    m_spectatorOverlayToggle->setEnabled(!m_spectatorChatHidden);
    m_spectatorChatToggle->setVisible(!chatOff);
    {
        const QSignalBlocker blocker(m_spectatorChatToggle);
        m_spectatorChatToggle->setChecked(!m_spectatorChatHidden);
    }
    m_chatViewSpectate->setVisible(chatShown);
    m_spectatorChatHiddenNote->setVisible(!chatOff && m_spectatorChatHidden);

    // Who's watching, where the server names them: with no chat shown, the
    // tab's main content; over the chat, a few rows the count opens and closes.
    const bool named = m_client->viewerListSupported() && (own || watching) && viewers >= 0;
    const bool fill = named && !chatShown;
    const bool listed = fill || (named && m_spectatorListOpen && viewers > 0);
    const bool collapsible = named && chatShown && viewers > 0;
    m_spectatorListChevron->setVisible(collapsible);
    m_spectatorListChevron->setIconName(m_spectatorListOpen ? QStringLiteral("arrow-up-s-line")
                                                            : QStringLiteral("arrow-down-s-line"));
    m_spectatorListToggle->setAttribute(Qt::WA_TransparentForMouseEvents, !collapsible);
    m_spectatorListToggle->setCursor(collapsible ? Qt::PointingHandCursor : Qt::ArrowCursor);
    m_spectatorListBox->setVisible(listed);
    if (listed)
    {
        refreshSpectatorList(viewerIds, viewers);
        const int rows = m_spectatorList->topLevelItemCount();
        m_spectatorList->setVisible(rows > 0);
        m_spectatorListEmpty->setVisible(rows == 0 && !m_spectatorListMore->isVisibleTo(m_spectatorListBox));
        m_spectatorListRule->setVisible(!fill);
        if (fill)
        {
            m_spectatorList->setMinimumHeight(0);
            m_spectatorList->setMaximumHeight(QWIDGETSIZE_MAX);
        }
        else
        {
            const int rowHeight = rows > 0 ? m_spectatorList->sizeHintForRow(0) : 0;
            m_spectatorList->setFixedHeight(std::min(rows, kSpectatorListRows) * rowHeight);
        }
    }
    if (auto* pageLay = qobject_cast<QBoxLayout*>(m_spectatorListBox->parentWidget()->layout()))
    {
        pageLay->setStretchFactor(m_spectatorListBox, fill ? 1 : 0);
        pageLay->setStretchFactor(m_spectatorChatHiddenNote, fill ? 0 : 1);
    }

    // By its width even while its tab isn't shown: the stack its page is in
    // sizes it then too. Short of room the switches go one over the other,
    // then the count drops its word (the eye and the tooltip say it).
    bool countShort = false;
    if (m_spectatorToggles)
    {
        const QMargins margins = m_spectatorStrip->layout()->contentsMargins();
        const int spacing = m_spectatorStrip->layout()->spacing();
        const int count = m_spectatorListToggle->sizeHint().width();
        int wanted = margins.left() + margins.right() + count;
        int widest = 0;
        for (QWidget* toggle : { static_cast<QWidget*>(m_spectatorChatToggle), static_cast<QWidget*>(m_spectatorOverlayToggle) })
        {
            if (!toggle->isVisibleTo(m_spectatorStrip))
                continue;
            wanted += spacing + toggle->sizeHint().width();
            widest = std::max(widest, toggle->sizeHint().width());
        }
        const auto direction = m_spectatorStrip->width() >= wanted ? QBoxLayout::LeftToRight : QBoxLayout::TopToBottom;
        if (m_spectatorToggles->direction() != direction)
            m_spectatorToggles->setDirection(direction);
        const int stacked = margins.left() + margins.right() + count + (widest > 0 ? spacing + widest : 0);
        countShort = m_spectatorStrip->width() < stacked;
        if (countShort)
            m_spectatorCount->setText(QString::number(std::max(viewers, 0)));
    }
    // Where the count can't be clicked, the strip under it has its tooltip.
    const QString countWords = countShort ? tr("%1 watching").arg(std::max(viewers, 0)) : QString();
    m_spectatorStrip->setToolTip(countWords);
    QStringList tip;
    if (countShort)
        tip << countWords;
    tip << (m_spectatorListOpen ? tr("Hide who's watching") : tr("Show who's watching"));
    m_spectatorListToggle->setToolTip(collapsible ? tip.join(QLatin1Char('\n')) : QString());
}

void RollbackLobbyDialog::showSpectatorCommentOverGame(const LobbyClient::ChatMessage& msg)
{
    if (!m_spectatorOverlayToggle->isChecked() || m_spectatorChatHidden || m_client->isOnThisPc(msg.fromUserId))
        return;
    QString text = msg.message.simplified();
    if (text.size() > kOverlayCommentChars)
        text = text.left(kOverlayCommentChars) + QStringLiteral("…");
    // Not roomChatReceived: that also writes the line into a saved replay.
    emit overlayMessage((msg.fromPlayer ? tr("%1: %2") : tr("%1 (watching): %2")).arg(msg.fromUsername, text));
}

// ──────────────────────────────────────────────────────────────────────
//  Mentions
// ──────────────────────────────────────────────────────────────────────

QString RollbackLobbyDialog::chatIconHtml(const QString& icon, const QColor& color, int px) const
{
    // The document needs each tinted icon registered under a name of its own.
    const QString name = QString("lobby-icon://%1/%2").arg(icon, color.name().mid(1));
    const QPixmap pixmap = LobbyTheme::icon(icon, color, px, devicePixelRatioF());
    m_chatIcons.insert(name, pixmap);
    QList<ChatView*> views = m_privateChats ? m_privateChats->views() : QList<ChatView*>();
    views << m_chatViewLobby << m_chatViewRoom << m_chatViewSpectate;
    for (ChatView* view : views)
    {
        if (view)
            view->document()->addResource(QTextDocument::ImageResource, QUrl(name), pixmap);
    }
    return QString("<img src='%1' width='%2' height='%2' style='vertical-align:middle;'>").arg(name).arg(px);
}

QString RollbackLobbyDialog::chatBodyHtml(const QString& message, bool* mentionsMe) const
{
    if (mentionsMe)
        *mentionsMe = false;

    const Tokens& t = LobbyTheme::tokens();
    QString out;
    int copied = 0;
    for (int at = message.indexOf(QLatin1Char('@')); at >= 0; at = message.indexOf(QLatin1Char('@'), at + 1))
    {
        if (at > 0 && isNameChar(message.at(at - 1)))
            continue;
        // Names can hold . and -, so which one this is takes the online list, and
        // the longest that fits wins. "@Mira." is Mira unless someone is "Mira.".
        const LobbyClient::LobbyUser* best = nullptr;
        for (const auto& user : m_client->users())
        {
            const int length = int(user.username.size());
            if (at + 1 + length > message.size() || (best && length <= best->username.size()))
                continue;
            if (QStringView(message).mid(at + 1, length).compare(user.username, Qt::CaseInsensitive) != 0)
                continue;
            const QChar next = at + 1 + length < message.size() ? message.at(at + 1 + length) : QChar();
            if (next.isLetterOrNumber() || next.isMark() || next.isSurrogate() || next == QLatin1Char('_'))
                continue;
            best = &user;
        }
        if (!best)
            continue;

        const bool here = m_client->isOnThisPc(best->id);
        if (here && mentionsMe)
            *mentionsMe = true;
        out += message.mid(copied, at - copied).toHtmlEscaped();
        const QString token = QStringLiteral("@") + best->username.toHtmlEscaped();
        out += here
            ? QString("<b style='color:%1;'>%2</b>").arg(t.warn.name(), token)
            : QString("<a href='%1' style='color:%2; text-decoration:none;'><b>%3</b></a>")
                  .arg(ChatView::userHref(best->id, best->username), t.ink.name(), token);
        copied = at + 1 + int(best->username.size());
        at = copied - 1;
    }
    out += message.mid(copied).toHtmlEscaped();
    return out;
}

QString RollbackLobbyDialog::chatMentionLineHtml(const QString& line) const
{
    // A table because QTextEdit's rich-text subset only fills table cells, not
    // plain blocks. Mixed down to a solid colour for the same reason, and square
    // because it can't round them.
    const Tokens& t = LobbyTheme::tokens();
    return QString("<table width=\"100%\" cellspacing=\"0\" cellpadding=\"0\" style=\"background-color:%1;\"><tr>"
                   "<td width=\"3\" style=\"background-color:%2;\"></td>"
                   "<td style=\"padding:3px 4px 3px 6px; color:%3;\">%4</td></tr></table>")
        .arg(LobbyTheme::mix(t.warn, t.panel, 0.13).name(), t.warn.name(), t.ink.name(), line);
}

void RollbackLobbyDialog::noteMention(const QString& channel, const LobbyClient::ChatMessage& msg)
{
    const int tab = channel == QLatin1String(CHANNEL_ROOM) ? kChatTabRoom
        : channel == QLatin1String(CHANNEL_SPECTATE) ? kChatTabSpectators : kChatTabLobby;
    ChatView* view = tab == kChatTabRoom ? m_chatViewRoom : tab == kChatTabSpectators ? m_chatViewSpectate : m_chatViewLobby;

    if (!chatTabShown(tab))
    {
        if (m_chatTabAvailable[tab])
        {
            m_chatMentioned[tab] = true;
            // appendChatLine counted the line already, except on the lobby's tab.
            setChatUnread(tab, m_chatUnread[tab] + (tab == kChatTabLobby ? 1 : 0));
        }
    }
    else if (view->verticalScrollBar()->value() < view->verticalScrollBar()->maximum())
    {
        m_pendingMentions[tab].append(view->document()->lastBlock().blockNumber());
        refreshMentionJump();
    }
    // Someone playing isn't interrupted: the badge waits for them, and their switch
    // says whether comments reach the game.
    if (tab == kChatTabSpectators && !watchingStream(m_chatStreamShown))
        return;
    alertFrom(msg.fromUserId);
    // Room and spectator chat already reach the in-game overlay. Not roomChatReceived
    // for the lobby: that also writes the line into a saved replay.
    if (channel == QLatin1String(CHANNEL_LOBBY))
        emit overlayMessage(tr("%1: %2").arg(msg.fromUsername, msg.message));
}

void RollbackLobbyDialog::startMention(const QString& name)
{
    // Mentions from a private conversation go to Room or Global.
    QLineEdit* input = m_chatInput;
    if (m_privateChats->conversationAt(activeChatTab()) || !input->isVisible())
    {
        const int tab = m_currentRoomId != 0 ? kChatTabRoom : kChatTabLobby;
        if (m_chatPanels.contains(tab))
        {
            m_chatPanels.value(tab).tabs->setCurrentTab(tab);
            input = m_chatPanels.value(tab).input;
        }
        else
        {
            m_chatTabs->setCurrentTab(tab);
            input = m_chatTopInput;
        }
    }
    input->insert(QStringLiteral("@%1 ").arg(name));
    input->setFocus();
}

void RollbackLobbyDialog::refreshMentionPopup()
{
    if (!m_mentionPopup || !m_chatInput)
        return;

    const QString text = m_chatInput->text();
    const int cursor = m_chatInput->cursorPosition();
    int start = cursor;
    while (start > 0 && isNameChar(text.at(start - 1)))
        --start;
    const bool mention = start > 0 && text.at(start - 1) == QLatin1Char('@') &&
                         (start == 1 || !isNameChar(text.at(start - 2)));
    // "/w " at the start of the box completes a name the same way.
    const bool whisper = !mention && start == 3 && text.startsWith(QLatin1String("/w "));
    if (!(mention || whisper) ||
        (m_privateChats->conversationAt(activeChatTab()) && !whisper))
    {
        m_mentionPopup->hide();
        return;
    }

    const QString typed = text.mid(start, cursor - start);
    const bool inRoomTab = activeChatTab() == kChatTabRoom;
    QList<MentionCandidate> seated;
    QList<MentionCandidate> others;
    for (const auto& user : m_client->users())
    {
        // Players on this PC can be mentioned, but there's no one to message.
        if (user.id == m_client->selfUserId() || (whisper && m_client->isOnThisPc(user.id)) ||
            !user.username.startsWith(typed, Qt::CaseInsensitive))
            continue;
        MentionCandidate candidate;
        candidate.name = user.username;
        candidate.state = user.state;
        candidate.country = user.anonymous ? QString() : user.country;
        candidate.note = stateGlyph(user.state);
        int slot = 0;
        for (const auto& seat : m_seats)
        {
            if (seat.userId == user.id)
                slot = seat.slot;
        }
        if (inRoomTab && slot != 0)
        {
            candidate.note = QStringLiteral("P%1").arg(slot);
            seated << candidate;
        }
        else
        {
            others << candidate;
        }
    }
    const auto byName = [](const MentionCandidate& a, const MentionCandidate& b) {
        return a.name.compare(b.name, Qt::CaseInsensitive) < 0;
    };
    std::sort(seated.begin(), seated.end(), byName);
    std::sort(others.begin(), others.end(), byName);
    const QString heading = seated.isEmpty() ? QString() : tr("In this room");
    QList<MentionCandidate> rows = seated + others;
    if (rows.size() > kMaxMentionRows)
        rows.resize(kMaxMentionRows);
    if (rows.isEmpty())
    {
        m_mentionPopup->hide();
        return;
    }
    QWidget* host = chatCardFor(activeChatTab());
    if (m_mentionPopup->parentWidget() != host)
        m_mentionPopup->setParent(host);
    m_mentionPopup->setCandidates(rows, int(typed.size()), heading);
    positionChatOverlays();
    m_mentionPopup->show();
    m_mentionPopup->raise();
}

void RollbackLobbyDialog::insertMention(const QString& name)
{
    if (name.isEmpty())
        return;
    const QString text = m_chatInput->text();
    const int cursor = m_chatInput->cursorPosition();
    int start = cursor;
    while (start > 0 && isNameChar(text.at(start - 1)))
        --start;
    const QString replaced = text.left(start) + name + QLatin1Char(' ');
    m_chatInput->setText(replaced + text.mid(cursor));
    m_chatInput->setCursorPosition(int(replaced.size()));
    m_mentionPopup->hide();
}

void RollbackLobbyDialog::refreshMentionJump()
{
    if (!m_mentionJump || !m_chatTabs)
        return;
    // Prefer the selected tab, then any other visible channel.
    m_mentionJumpTab = -1;
    QList<int> shown = m_chatPanels.keys();
    shown.prepend(m_chatTabs->currentTab());
    for (const int tab : shown)
    {
        ChatView* view = chatViewFor(tab);
        if (!view || !chatTabShown(tab))
            continue;
        QList<int>& pending = m_pendingMentions[tab];
        pending.removeIf([view](int blockNumber) {
            const QTextCursor cursor(view->document()->findBlockByNumber(blockNumber));
            return view->cursorRect(cursor).top() < view->viewport()->height();
        });
        if (!pending.isEmpty() && m_mentionJumpTab < 0)
            m_mentionJumpTab = tab;
    }
    if (m_mentionJumpTab < 0)
    {
        m_mentionJump->hide();
        return;
    }
    const QList<int>& pending = m_pendingMentions[m_mentionJumpTab];
    if (m_mentionJump->parentWidget() != chatCardFor(m_mentionJumpTab))
        m_mentionJump->setParent(chatCardFor(m_mentionJumpTab));
    m_mentionJump->setText(pending.size() == 1 ? tr("@ 1 mention below ↓") : tr("@ %1 mentions below ↓").arg(pending.size()));
    m_mentionJump->adjustSize();
    positionChatOverlays();
    m_mentionJump->show();
    m_mentionJump->raise();
}

void RollbackLobbyDialog::positionChatOverlays()
{
    if (!m_chatCard || !m_chatInput)
        return;
    // Both sit just above a message box: the names above the one in use, the
    // jump above the one under its chat.
    // Over that box, but inside the card: side by side it can be narrow.
    if (m_mentionPopup && m_mentionPopup->parentWidget()->isAncestorOf(m_chatInput))
    {
        QWidget* host = m_mentionPopup->parentWidget();
        QWidget* compose = m_chatInput->parentWidget();
        const QRect box(compose->mapTo(host, QPoint()), compose->size());
        const int right = host->width() - 8;
        const QSize hint = m_mentionPopup->sizeHint();
        const int width = std::max(box.width(), std::min(hint.width(), right - 8));
        m_mentionPopup->setGeometry(std::min(box.left(), right - width), box.top() - 5 - hint.height(), width, hint.height());
    }
    if (m_mentionJump && m_mentionJumpTab >= 0)
    {
        QWidget* host = chatCardFor(m_mentionJumpTab);
        QWidget* compose = m_chatPanels.contains(m_mentionJumpTab)
            ? m_chatPanels.value(m_mentionJumpTab).input->parentWidget() : m_chatTopCompose;
        const QRect box(compose->mapTo(host, QPoint()), compose->size());
        const int right = host->width() - 8;
        const int left = box.left() + (box.width() - m_mentionJump->width()) / 2;
        m_mentionJump->move(std::max(8, std::min(left, right - m_mentionJump->width())),
                            box.top() - 6 - m_mentionJump->height());
    }
}

// ──────────────────────────────────────────────────────────────────────
//  Moderation
// ──────────────────────────────────────────────────────────────────────

void RollbackLobbyDialog::openSanctionDialog(bool ban, const QString& name, QWidget* owner)
{
    auto* dialog = new SanctionDialog(ban ? SanctionDialog::Kind::Ban : SanctionDialog::Kind::Mute, name, owner);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    connect(m_client, &LobbyClient::modTargetInfo, dialog,
            [dialog, name](const QString& target, const QStringList& others, bool) {
        if (target.compare(name, Qt::CaseInsensitive) == 0)
            dialog->setOthers(others);
    });
    connect(dialog, &QDialog::accepted, this, [this, dialog, name]() {
        m_client->sendModAction(dialog->action(), name, dialog->duration(), dialog->reason());
    });
    m_client->sendModAction(QStringLiteral("inspect"), name);
    m_sanctionDialog = dialog;
    dialog->open();
}

void RollbackLobbyDialog::showModerationDialog()
{
    if (!m_moderationDialog)
    {
        m_moderationDialog = new ModerationDialog(m_moderatorName, this);
        connect(m_moderationDialog, &ModerationDialog::liftRequested, this, [this](const QString& kind, const QString& ip) {
            m_client->sendModAction(kind, ip);
            m_client->sendModAction(QStringLiteral("list"), QString());
        });
    }
    m_moderationDialog->show();
    m_moderationDialog->raise();
    m_client->sendModAction(QStringLiteral("list"), QString());
}

void RollbackLobbyDialog::onModResult(const QString& action, const QString& target, const QString& ip, qint64 untilMs)
{
    QString span;
    if (untilMs > 0)
    {
        const qint64 minutes = std::max<qint64>(1, (untilMs - QDateTime::currentMSecsSinceEpoch() + 30'000) / 60'000);
        span = minutes < 60 ? tr("%1 min").arg(minutes)
             : minutes < 48 * 60 ? tr("%1 h").arg(minutes / 60)
                                 : tr("%1 days").arg(minutes / (24 * 60));
    }
    const QString who = target.toHtmlEscaped();
    QString text;
    m_undoAction.clear();
    m_undoIp = ip;
    if (action == QLatin1String("kick"))
    {
        text = tr("Kicked <b>%1</b>").arg(who);
    }
    else if (action == QLatin1String("mute"))
    {
        text = span.isEmpty() ? tr("Muted <b>%1</b>").arg(who) : tr("Muted <b>%1</b> for %2").arg(who, span);
        m_undoAction = QStringLiteral("unmute");
    }
    else
    {
        text = span.isEmpty() ? tr("Banned <b>%1</b>").arg(who) : tr("Banned <b>%1</b> for %2").arg(who, span);
        m_undoAction = QStringLiteral("unban");
    }
    m_toast->showMessage(text, !m_undoAction.isEmpty());
    positionStageOverlays();

    if (m_moderationDialog)
    {
        QString plain = text;
        plain.remove(QStringLiteral("<b>"));
        plain.remove(QStringLiteral("</b>"));
        m_moderationDialog->addLogEntry(plain);
        if (m_moderationDialog->isVisible())
            m_client->sendModAction(QStringLiteral("list"), QString());
    }
}

#endif // NETPLAY
