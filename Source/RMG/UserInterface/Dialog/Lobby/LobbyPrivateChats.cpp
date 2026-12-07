#ifdef NETPLAY

#include "LobbyPrivateChats.hpp"

#include "LobbySocialWidgets.hpp"
#include "LobbyTheme.hpp"
#include "LobbyWidgets.hpp"

#include <QEnterEvent>
#include <QFrame>
#include <QHBoxLayout>
#include <QHelpEvent>
#include <QLabel>
#include <QPainter>
#include <QStackedWidget>
#include <QToolButton>
#include <QToolTip>
#include <QVBoxLayout>

#include <algorithm>

using namespace UserInterface::Dialog;
using LobbyTheme::Role;

namespace
{
    // How wide a name gets on its tab before it's elided. Past that, short of
    // room, the tab shrinks like a browser's: the name elides, then goes,
    // leaving the player's tile.
    constexpr int kMaxTabNameWidth = 112;
    constexpr int kFaceLeft = 8;    // the tile's left
    constexpr int kFaceTile = 16;
    constexpr int kFaceGap = 5;
    constexpr int kFaceClose = 16;
    constexpr int kFaceRight = 3;   // after the close button
    constexpr int kFaceEnd = 6;     // after the tile, when it's all there is
    constexpr int kLeastName = 22;  // a name with less room than this isn't shown
    // The current tab, at its least: the tile and the close button.
    constexpr int kCurrentLeast = kFaceLeft + kFaceTile + kFaceGap + kFaceClose + kFaceRight;
} // namespace

// ── The tab's face ───────────────────────────────────────────────────

// What a conversation's tab shows: the other player's tile and name, the unread
// count, and a close button. The tab bar sizes the tab from it and lays it over
// the tab, so clicks off the close button fall through to the bar. As the bar
// fills, the tab shrinks: its name elides and then goes, down to the tile
// alone. Selecting a compact tab makes room for its close button on the right.
class PrivateChats::Face : public QWidget
{
public:
    Face()
    {
        setAttribute(Qt::WA_Hover);
        // What ChatTabBar leaves it as the current tab.
        setProperty("chatTabFaceCurrentMinimum", kCurrentLeast);
        m_tile = new PlayerTile(kFaceTile, this);
        m_tile->setAttribute(Qt::WA_TransparentForMouseEvents);
        m_name = new ElidedLabel(Role::Muted, this);
        m_name->setFont(LobbyTheme::uiFont(12, QFont::DemiBold));
        // The face's tooltip says more than the name alone would (event()).
        m_name->setAttribute(Qt::WA_TransparentForMouseEvents);
        m_badge = new QLabel(this);
        m_badge->setObjectName("ChatBadge");
        m_badge->setFont(LobbyTheme::uiFont(9, QFont::Bold));
        m_badge->setAlignment(Qt::AlignCenter);
        m_badge->setAttribute(Qt::WA_TransparentForMouseEvents);
        m_badge->setVisible(false);
        // The count's stand-in on the tile, when there's no room for the count.
        m_dot = new UnreadDot(this);
        m_dot->setVisible(false);
        m_close = new IconButton(QStringLiteral("close-line"), kFaceClose, this);
        m_close->setObjectName("PmTabClose");
        m_close->setAccessibleName(PrivateChats::tr("Close"));
    }

    IconButton* closeButton() const { return m_close; }

    void setConversation(const PrivateConversation& c, const QString& tip)
    {
        m_tile->setPlayer(c.remoteName);
        m_tile->setDimmed(c.gone);
        // Two of this PC's players can each be talking with the same person.
        m_name->setText(c.localIsOwner ? c.remoteName : PrivateChats::tr("%1 (to %2)").arg(c.remoteName, c.localName));
        m_gone = c.gone;
        m_tip = tip;
        if (c.unread > 0)
            m_badge->setText(c.unread > 99 ? QStringLiteral("99+") : QString::number(c.unread));
        m_unread = c.unread > 0;
        m_badge->adjustSize();
        refreshName();
        updateGeometry();
        placeParts();
    }

    void setSelected(bool selected)
    {
        m_selected = selected;
        refreshName();
        placeParts();
    }

    QSize sizeHint() const override
    {
        const int name = std::min(m_name->sizeHint().width(), kMaxTabNameWidth);
        return QSize(kFaceLeft + kFaceTile + kFaceGap + name + badgeRoom() + kFaceGap + kFaceClose + kFaceRight, kFaceTile + 6);
    }

    // The tile alone (something unread is a dot on it then).
    QSize minimumSizeHint() const override
    {
        return QSize(kFaceLeft + kFaceTile + kFaceEnd, kFaceTile + 6);
    }

protected:
    bool event(QEvent* event) override
    {
        // The name alone shows only while it's cut off; who it's to, or that
        // they left, always.
        if (event->type() == QEvent::ToolTip)
        {
            const bool cut = m_name->isHidden() || m_name->isElided();
            auto* help = static_cast<QHelpEvent*>(event);
            const bool overClose = m_close->isVisible() && m_close->geometry().contains(help->pos());
            if (!overClose && !m_tip.isEmpty() && (cut || m_tip.contains(QLatin1Char('\n'))))
                QToolTip::showText(help->globalPos(), m_tip, this);
            else
                QToolTip::hideText();
            return true;
        }
        return QWidget::event(event);
    }

    void resizeEvent(QResizeEvent* event) override
    {
        QWidget::resizeEvent(event);
        placeParts();
    }

    void enterEvent(QEnterEvent* event) override
    {
        QWidget::enterEvent(event);
        refreshName();
    }

    void leaveEvent(QEvent* event) override
    {
        QWidget::leaveEvent(event);
        refreshName();
    }

private:
    // Something unread, while the tab is too narrow for its count.
    class UnreadDot : public QWidget
    {
    public:
        explicit UnreadDot(QWidget* parent)
            : QWidget(parent)
        {
            setFixedSize(8, 8);
            setAttribute(Qt::WA_TransparentForMouseEvents);
        }

    protected:
        void paintEvent(QPaintEvent*) override
        {
            QPainter painter(this);
            painter.setRenderHint(QPainter::Antialiasing);
            painter.setPen(QPen(LobbyTheme::tokens().panel, 1.0));
            painter.setBrush(LobbyTheme::tokens().liveBg);
            painter.drawEllipse(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5));
        }
    };

    int badgeRoom() const { return m_unread ? kFaceGap + m_badge->sizeHint().width() : 0; }

    // Left to right: the tile, the name, the count, the close button. Short of
    // room the name goes first, then the count turns into a dot on the tile.
    void placeParts()
    {
        const int h = height();
        const int y = (h - kFaceTile) / 2;
        const int closeRoom = kFaceGap + kFaceClose + kFaceRight;
        const int fullLeast = kFaceLeft + kFaceTile + kFaceGap + kLeastName + badgeRoom() + closeRoom;
        const bool closeAtEnd = m_selected || width() >= fullLeast;
        m_tile->move(kFaceLeft, y);
        int right = width() - (closeAtEnd ? closeRoom : kFaceEnd);
        if (closeAtEnd)
            m_close->setGeometry(width() - kFaceRight - kFaceClose, y, kFaceClose, kFaceTile);
        m_close->setVisible(closeAtEnd);
        const int nameLeft = kFaceLeft + kFaceTile + kFaceGap;
        const QSize badge = m_badge->sizeHint();
        const bool count = m_unread && right - nameLeft >= badge.width();
        m_badge->setVisible(count);
        m_dot->setVisible(m_unread && !count);
        m_dot->move(kFaceLeft + kFaceTile - 5, y - 2);
        m_dot->raise();
        if (count)
        {
            right -= badge.width();
            m_badge->setGeometry(right, (h - badge.height()) / 2, badge.width(), badge.height());
            right -= kFaceGap;
        }
        const int nameWidth = std::min(right - nameLeft, kMaxTabNameWidth);
        m_name->setVisible(nameWidth >= kLeastName);
        if (nameWidth >= kLeastName)
            m_name->setGeometry(nameLeft, (h - m_name->sizeHint().height()) / 2, nameWidth, m_name->sizeHint().height());
    }

    // The colors the stylesheet gives the fixed tabs' text.
    void refreshName()
    {
        m_name->setRole(m_gone ? Role::Faint : m_selected ? Role::Ink : underMouse() ? Role::Ink2 : Role::Muted);
    }

    PlayerTile* m_tile;
    ElidedLabel* m_name;
    QLabel* m_badge;
    UnreadDot* m_dot;
    IconButton* m_close;
    QString m_tip;
    bool m_unread = false;
    bool m_selected = false;
    bool m_gone = false;
};

// ── The page ─────────────────────────────────────────────────────────

// Who the conversation is with and what they're doing, over its lines.
class PrivateChats::Page : public QWidget
{
public:
    explicit Page(QWidget* parent)
        : QWidget(parent)
    {
        auto* root = new QVBoxLayout(this);
        root->setContentsMargins(0, 0, 0, 0);
        root->setSpacing(0);

        auto* header = new QFrame(this);
        header->setObjectName("PmThreadHeader");
        auto* headerLay = new QHBoxLayout(header);
        headerLay->setContentsMargins(6, 3, 6, 3);
        headerLay->setSpacing(5);
        m_dot = new LedDot(header);
        headerLay->addWidget(m_dot);
        m_name = new ElidedLabel(Role::Ink, header);
        m_name->setFont(LobbyTheme::uiFont(12, QFont::Bold));
        headerLay->addWidget(m_name);
        m_flag = new CountryFlag(header);
        headerLay->addWidget(m_flag);
        m_to = new StatusTag(StatusTag::Kind::Neutral, header);
        m_to->setVisible(false);
        headerLay->addWidget(m_to);
        m_status = new ElidedLabel(Role::Muted, header);
        m_status->setFont(LobbyTheme::uiFont(11));
        m_status->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        headerLay->addWidget(m_status, 1);
        m_challenge = new IconButton(QStringLiteral("sword-fill"), 24, header);
        m_challenge->setObjectName("PmChallenge");
        m_challenge->setAccessibleName(PrivateChats::tr("Challenge"));
        headerLay->addWidget(m_challenge);
        m_more = new IconButton(QStringLiteral("more-2-fill"), 24, header);
        m_more->setObjectName("PmMore");
        m_more->setAccessibleName(PrivateChats::tr("More"));
        headerLay->addWidget(m_more);
        root->addWidget(header);

        // The same margins as the other tabs' chat.
        m_view = new ChatView(this);
        auto* viewWrap = new QVBoxLayout;
        viewWrap->setContentsMargins(10, 6, 4, 2);
        viewWrap->addWidget(m_view);
        root->addLayout(viewWrap, 1);
        m_view->addLine(QString("<i style='color:%1;'>%2</i>")
            .arg(LobbyTheme::tokens().muted.name(),
                 PrivateChats::tr("Only the two of you see this. It's gone when either of you leaves the lobby.")));
    }

    ChatView* view() const { return m_view; }
    IconButton* challengeButton() const { return m_challenge; }
    IconButton* moreButton() const { return m_more; }

    void setStatus(const QString& state, const QString& statusText, const QString& country, bool canChallenge)
    {
        m_state = state;
        m_statusText = statusText;
        m_country = country;
        m_canChallenge = canChallenge;
    }

    void refresh(const PrivateConversation& c)
    {
        const LobbyTheme::Tokens& t = LobbyTheme::tokens();
        m_dot->setColor(c.gone ? t.faint : presenceColor(m_state));
        m_name->setText(c.remoteName);
        m_name->setRole(c.gone ? Role::Faint : Role::Ink);
        m_flag->setCountry(m_country);
        m_to->setVisible(!c.localIsOwner);
        if (!c.localIsOwner)
            m_to->setTag(StatusTag::Kind::Neutral, PrivateChats::tr("To %1").arg(c.localName));
        m_status->setText(c.localGone ? PrivateChats::tr("%1 left this PC").arg(c.localName)
                          : c.gone ? PrivateChats::tr("Left the lobby") : m_statusText);
        // A challenge goes out as this PC's owner, so answering as someone else it
        // would come from a name the other side wasn't talking to.
        m_challenge->setVisible(!c.gone && m_canChallenge && c.localIsOwner);
        m_more->setVisible(!c.gone);
    }

private:
    LedDot* m_dot;
    ElidedLabel* m_name;
    CountryFlag* m_flag;
    StatusTag* m_to;
    ElidedLabel* m_status;
    IconButton* m_challenge;
    IconButton* m_more;
    ChatView* m_view;
    QString m_state;
    QString m_statusText;
    QString m_country;
    bool m_canChallenge = true;
};

// ── PrivateChats ─────────────────────────────────────────────────────

PrivateChats::PrivateChats(ChatTabBar* tabs, QStackedWidget* stack, QObject* parent)
    : QObject(parent), m_tabs(tabs), m_stack(stack)
{
    m_currentPage = m_stack->widget(m_tabs->currentTab());
    connect(m_tabs, &QTabBar::currentChanged, this, &PrivateChats::onCurrentChanged);
    connect(m_tabs, &QTabBar::tabCloseRequested, this, [this](int index) { close(m_tabs->tabId(index)); });
    connect(m_tabs, &ChatTabBar::tabMenuRequested, this, [this](int index, const QPoint& globalPos) {
        if (const PrivateConversation* c = conversationAt(m_tabs->tabId(index)); c && !c->gone)
            emit menuRequested(c->remoteId, globalPos);
    });
}

ChatView* PrivateChats::conversation(quint64 localId, const QString& localName,
                                     quint64 remoteId, const QString& remoteName, bool localIsOwner)
{
    const quint64 key = keyOf(localId, remoteId);
    if (const auto it = m_entries.constFind(key); it != m_entries.constEnd())
        return it->page->view();

    Entry& entry = m_entries[key];
    entry.conversation.localId = localId;
    entry.conversation.localName = localName;
    entry.conversation.localIsOwner = localIsOwner;
    entry.conversation.remoteId = remoteId;
    entry.conversation.remoteName = remoteName;
    entry.page = new Page(m_stack);
    entry.face = new Face;
    m_keyOfPage.insert(entry.page, key);

    // Tab and page are both the newest: the tab's id is the page's index.
    m_stack->addWidget(entry.page);
    const int index = m_tabs->addTab(QString());
    m_tabs->setTabFace(index, entry.face);
    m_tabs->showTab(index, false);

    entry.page->view()->setUserResolver(m_userResolver);
    connect(entry.page->view(), &ChatView::userActivated, this, &PrivateChats::userActivated);
    connect(entry.page->challengeButton(), &QToolButton::clicked, this, [this, remoteId]() {
        emit challengeRequested(remoteId);
    });
    IconButton* more = entry.page->moreButton();
    connect(more, &QToolButton::clicked, this, [this, remoteId, more]() {
        emit menuRequested(remoteId, more->mapToGlobal(QPoint(0, more->height())));
    });
    Page* page = entry.page;
    connect(entry.face->closeButton(), &QToolButton::clicked, this, [this, page]() {
        close(m_stack->indexOf(page));
    });

    refreshTab(entry);
    return entry.page->view();
}

bool PrivateChats::open(quint64 localId, quint64 remoteId)
{
    const auto it = m_entries.constFind(keyOf(localId, remoteId));
    if (it == m_entries.constEnd())
        return false;
    const int index = m_tabs->tabIndex(tabOf(*it));
    m_tabs->showTab(index, true);
    m_tabs->setCurrentIndex(index);
    emit tabsChanged();
    return true;
}

void PrivateChats::noteMessage(quint64 localId, quint64 remoteId, qint64 timeMs, bool incoming)
{
    const auto it = m_entries.find(keyOf(localId, remoteId));
    if (it == m_entries.end())
        return;
    it->conversation.lastMs = timeMs;
    const int index = m_tabs->tabIndex(tabOf(*it));
    const bool shown = m_tabs->isTabVisible(index);
    m_tabs->showTab(index, true);
    if (incoming && m_tabs->currentIndex() != index)
        setUnread(*it, it->conversation.unread + 1);
    if (!shown)
        emit tabsChanged();
}

void PrivateChats::close(int tab)
{
    Entry* entry = entryAt(tab);
    if (!entry)
        return;
    const int index = m_tabs->tabIndex(tab);
    if (m_tabs->currentIndex() == index)
    {
        // Back to where they were, else the nearest tab to the left, else to
        // the right. With none, Lobby: it comes out of the split chat's second
        // pane. Before hiding: Qt would otherwise move on to the next visible tab.
        int next = m_previousPage ? m_tabs->tabIndex(m_stack->indexOf(m_previousPage)) : -1;
        if (next < 0 || next == index || !m_tabs->isTabVisible(next))
        {
            next = index - 1;
            while (next >= 0 && !m_tabs->isTabVisible(next))
                --next;
            for (int right = index + 1; right < m_tabs->count() && next < 0; ++right)
            {
                if (m_tabs->isTabVisible(right))
                    next = right;
            }
        }
        m_tabs->setCurrentIndex(next >= 0 ? next : m_tabs->tabIndex(0));
    }
    m_tabs->showTab(index, false);
    setUnread(*entry, 0);
    emit tabsChanged();
}

void PrivateChats::clear()
{
    if (conversationAt(m_tabs->currentTab()))
        m_tabs->setCurrentTab(0); // Lobby
    // From the end, so the tabs before keep their indexes. The pages after all
    // the tabs: a tab finds its page by its id.
    for (int index = m_tabs->count() - 1; index >= 0; --index)
    {
        const Entry* entry = entryAt(m_tabs->tabId(index));
        if (!entry)
            continue;
        QPointer<Face> face = entry->face;
        m_tabs->removeTab(index);
        if (face)
            face->deleteLater();
    }
    for (const Entry& entry : m_entries)
    {
        m_stack->removeWidget(entry.page);
        entry.page->deleteLater();
    }
    m_entries.clear();
    m_keyOfPage.clear();
    emit currentChanged();
    emit tabsChanged();
}

const PrivateConversation* PrivateChats::conversationAt(int tab) const
{
    const Entry* entry = entryAt(tab);
    return entry ? &entry->conversation : nullptr;
}

bool PrivateChats::isCurrent(quint64 localId, quint64 remoteId) const
{
    const PrivateConversation* c = conversationAt(m_tabs->currentTab());
    return c && c->localId == localId && c->remoteId == remoteId;
}

quint64 PrivateChats::localFor(quint64 remoteId) const
{
    const PrivateConversation* latest = nullptr;
    for (const Entry& entry : m_entries)
    {
        const PrivateConversation& c = entry.conversation;
        if (c.remoteId == remoteId && !c.gone && (!latest || c.lastMs > latest->lastMs))
            latest = &c;
    }
    return latest ? latest->localId : 0;
}

ChatView* PrivateChats::existingView(quint64 remoteId) const
{
    const quint64 local = localFor(remoteId);
    const auto it = m_entries.constFind(keyOf(local, remoteId));
    return local != 0 && it != m_entries.constEnd() ? it->page->view() : nullptr;
}

QList<ChatView*> PrivateChats::views() const
{
    QList<ChatView*> out;
    for (const Entry& entry : m_entries)
        out << entry.page->view();
    return out;
}

void PrivateChats::setRemoteStatus(quint64 remoteId, const QString& state, const QString& statusText,
                                   const QString& country, bool canChallenge)
{
    for (Entry& entry : m_entries)
    {
        if (entry.conversation.remoteId != remoteId || entry.conversation.gone)
            continue;
        entry.page->setStatus(state, statusText, country, canChallenge);
        entry.page->refresh(entry.conversation);
    }
}

void PrivateChats::setUserResolver(std::function<quint64(quint64, const QString&)> resolver)
{
    m_userResolver = std::move(resolver);
    for (Entry& entry : m_entries)
        entry.page->view()->setUserResolver(m_userResolver);
}

void PrivateChats::markGone(quint64 userId)
{
    bool current = false;
    for (Entry& entry : m_entries)
    {
        PrivateConversation& c = entry.conversation;
        if ((c.remoteId != userId && c.localId != userId) || c.gone)
            continue;
        c.gone = true;
        c.localGone = c.localId == userId;
        entry.page->view()->addLine(QString("<i style='color:%1;'>%2</i>")
            .arg(LobbyTheme::tokens().muted.name(),
                 c.localGone ? tr("%1 left this PC. Nobody can answer as them any more.").arg(c.localName.toHtmlEscaped())
                             : tr("%1 left the lobby. Messages can't reach them.").arg(c.remoteName.toHtmlEscaped())));
        refreshTab(entry);
        current = current || tabOf(entry) == m_tabs->currentTab();
    }
    if (current)
        emit currentChanged();
}

PrivateChats::Entry* PrivateChats::entryAt(int tab)
{
    const auto key = m_keyOfPage.constFind(m_stack->widget(tab));
    if (key == m_keyOfPage.constEnd())
        return nullptr;
    const auto it = m_entries.find(*key);
    return it != m_entries.end() ? &it.value() : nullptr;
}

const PrivateChats::Entry* PrivateChats::entryAt(int tab) const
{
    const auto key = m_keyOfPage.constFind(m_stack->widget(tab));
    if (key == m_keyOfPage.constEnd())
        return nullptr;
    const auto it = m_entries.constFind(*key);
    return it != m_entries.constEnd() ? &it.value() : nullptr;
}

int PrivateChats::tabOf(const Entry& entry) const
{
    return m_stack->indexOf(entry.page);
}

void PrivateChats::refreshTab(const Entry& entry)
{
    const PrivateConversation& c = entry.conversation;
    const int index = m_tabs->tabIndex(tabOf(entry));
    QString tip = c.remoteName;
    if (!c.localIsOwner)
        tip += QLatin1Char('\n') + tr("To %1").arg(c.localName);
    if (c.localGone)
        tip += QLatin1Char('\n') + tr("%1 left this PC").arg(c.localName);
    else if (c.gone)
        tip += QLatin1Char('\n') + tr("Left the lobby");
    if (entry.face)
    {
        // The face shows the name alone only while the tab cuts it off.
        entry.face->setConversation(c, tip);
        entry.face->setSelected(index == m_tabs->currentIndex());
    }
    entry.page->refresh(c);
    m_tabs->setTabToolTip(index, tip);
    m_tabs->setAccessibleTabName(index, c.remoteName);
    m_tabs->setTabAttention(index, c.unread > 0);
    m_tabs->refreshTab(index);
}

void PrivateChats::setUnread(Entry& entry, int unread)
{
    if (entry.conversation.unread == unread)
        return;
    entry.conversation.unread = unread;
    refreshTab(entry);
}

void PrivateChats::onCurrentChanged(int index)
{
    const int tab = m_tabs->tabId(index);
    if (QWidget* page = m_stack->widget(tab); page != m_currentPage)
    {
        m_previousPage = m_currentPage;
        m_currentPage = page;
    }
    for (Entry& entry : m_entries)
    {
        const bool selected = tabOf(entry) == tab;
        if (entry.face)
            entry.face->setSelected(selected);
        if (selected)
            setUnread(entry, 0);
    }
}

#endif // NETPLAY
