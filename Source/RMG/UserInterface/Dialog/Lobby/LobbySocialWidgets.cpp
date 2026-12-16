#ifdef NETPLAY

#include "LobbySocialWidgets.hpp"
#include "UserInterface/AppTheme.hpp"

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QChildEvent>
#include <QContextMenuEvent>
#include <QDateTime>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QHelpEvent>
#include <QToolTip>
#include <QKeyEvent>
#include <QLabel>
#include <QLinearGradient>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QScrollBar>
#include <QStyleOptionTab>
#include <QTextBlock>
#include <QTextCursor>
#include <QTimer>
#include <QToolButton>
#include <QUrl>
#include <QVariantAnimation>
#include <QVBoxLayout>
#include <QWidgetAction>

#include <algorithm>
#include <memory>
#include <utility>

using namespace UserInterface::Dialog;
using LobbyTheme::Role;
using LobbyTheme::Tokens;

// ── LobbyMenu ────────────────────────────────────────────────────────

namespace
{
    constexpr int kMenuIconLeft = 11;
    constexpr int kMenuIconSize = 15;
    constexpr int kMenuTextLeft = 36;
    constexpr int kMenuRadius   = 8;

    const char* const kIconProperty   = "lobbyMenuIcon";
    const char* const kDangerProperty = "lobbyMenuDanger";
    const char* const kNoteProperty   = "lobbyMenuNote";
    const char* const kPingProperty   = "lobbyMenuPing";     // ping limit bars as the icon
    const char* const kSwatchProperty = "lobbyMenuSwatch";   // a color swatch as the icon
    const char* const kStayProperty   = "lobbyMenuStayOpen"; // triggering it leaves the menu open

    // A heading between a menu's groups of items.
    class MenuHeading : public QWidget
    {
    public:
        MenuHeading(const QString& iconName, const QString& text, bool moderator, bool first, QWidget* parent)
            : QWidget(parent), m_icon(iconName), m_text(text.toUpper()), m_moderator(moderator), m_first(first)
        {
            setFixedHeight(first ? 22 : 28);
            setAttribute(Qt::WA_TransparentForMouseEvents);
        }

        // QMenu leaves out a widget whose size hint is empty, which a fixed
        // height alone (width 0) is.
        QSize sizeHint() const override
        {
            const int text = QFontMetrics(LobbyTheme::pixelFont(9, 0.9)).horizontalAdvance(m_text);
            return QSize(kMenuIconLeft + (m_icon.isEmpty() ? 0 : 16) + text + 8, height());
        }

    protected:
        void paintEvent(QPaintEvent*) override
        {
            QPainter painter(this);
            const Tokens& t = LobbyTheme::tokens();
            const QColor color = m_moderator ? t.accentInk : t.muted;
            if (m_first)
                painter.translate(0, -6);
            else
                painter.fillRect(QRect(0, 4, width(), 1), t.line);
            int x = kMenuIconLeft;
            if (!m_icon.isEmpty())
            {
                painter.drawPixmap(x, 13, LobbyTheme::icon(m_icon, color, 11, devicePixelRatioF()));
                x += 16;
            }
            const QFont font = LobbyTheme::pixelFont(9, 0.9);
            painter.setFont(font);
            painter.setPen(color);
            painter.drawText(QRectF(x, 11 + LobbyTheme::pixelTextDrop(font), width() - x - 8, 15),
                             Qt::AlignLeft | Qt::AlignVCenter, m_text);
        }

    private:
        QString m_icon;
        QString m_text;
        bool m_moderator;
        bool m_first;
    };
} // namespace

LobbyMenu::LobbyMenu(QWidget* parent)
    : QMenu(parent)
{
    setObjectName("LobbyMenu");
    setFont(LobbyTheme::uiFont(12));
    // Rounded corners need the window itself to be see-through at the corners.
    setWindowFlag(Qt::FramelessWindowHint);
    setWindowFlag(Qt::NoDropShadowWindowHint);
    setAttribute(Qt::WA_TranslucentBackground);
    setMinimumWidth(232);
    connect(this, &QMenu::aboutToShow, this, &LobbyMenu::fitActionsToWindow);
}

void LobbyMenu::execBelow(QAbstractButton* button, Qt::Alignment alignment)
{
    // Only the opener should swallow a second click. Other controls can
    // still take the same click that dismisses this menu.
    setNoReplayFor(button);
    connect(this, &QMenu::aboutToShow, button, [button]() { button->setDown(true); });
    connect(this, &QMenu::aboutToHide, button, [button]() { button->setDown(false); });
    adjustSize();
    const int x = alignment.testFlag(Qt::AlignRight) ? button->width() - sizeHint().width() : 0;
    exec(button->mapToGlobal(QPoint(x, button->height() + 4)));
}

// Qt sizes menu scrolling to the monitor. If the lobby is shorter, keep
// the remaining actions reachable inside the window through a submenu.
void LobbyMenu::fitActionsToWindow()
{
    restoreOverflow();
    const auto items = actions();
    const int available = lobbyPopupBounds(parentWidget()).height();
    if (items.size() < 3 || sizeHint().height() <= available)
        return;

    const int moreRowHeight = fontMetrics().height() + 16;
    int split = 1;
    while (split < items.size() &&
           actionGeometry(items[split]).bottom() + moreRowHeight + 6 < available)
        ++split;
    if (split == items.size())
        return;

    m_overflow = addSubmenu(QString(), tr("More"));
    for (qsizetype i = split; i < items.size(); ++i)
    {
        removeAction(items[i]);
        m_overflow->addAction(items[i]);
    }
}

void LobbyMenu::restoreOverflow()
{
    if (!m_overflow)
        return;
    m_overflow->restoreOverflow();
    for (QAction* item : m_overflow->actions())
    {
        m_overflow->removeAction(item);
        addAction(item);
    }
    delete m_overflow;
    m_overflow = nullptr;
}

QAction* LobbyMenu::addItem(const QString& iconName, const QString& text)
{
    QAction* action = addAction(text);
    action->setProperty(kIconProperty, iconName);
    return action;
}

QAction* LobbyMenu::addDangerItem(const QString& iconName, const QString& text)
{
    QAction* action = addItem(iconName, text);
    action->setProperty(kDangerProperty, true);
    return action;
}

void LobbyMenu::setItemNote(QAction* action, const QString& note)
{
    if (action->property(kNoteProperty).toString() == note)
        return;
    action->setProperty(kNoteProperty, note);
    updateGeometry();
    update();
}

QAction* LobbyMenu::addDisabledItem(const QString& iconName, const QString& text, const QString& why)
{
    QAction* action = addItem(iconName, text);
    action->setEnabled(false);
    setItemNote(action, why);
    return action;
}

LobbyMenu* LobbyMenu::addSubmenu(const QString& iconName, const QString& text)
{
    auto* submenu = new LobbyMenu(this);
    submenu->setTitle(text);
    submenu->setMinimumWidth(150);
    QAction* action = addMenu(submenu);
    action->setProperty(kIconProperty, iconName);
    return submenu;
}

void LobbyMenu::addHeading(const QString& iconName, const QString& text, bool moderator)
{
    addHeaderWidget(new MenuHeading(iconName, text, moderator, actions().isEmpty(), this));
}

void LobbyMenu::addHeaderWidget(QWidget* widget)
{
    auto* action = new QWidgetAction(this);
    action->setDefaultWidget(widget);
    action->setEnabled(false);
    addAction(action);
}

void LobbyMenu::addLiveWidget(QWidget* widget)
{
    auto* action = new QWidgetAction(this);
    action->setDefaultWidget(widget);
    addAction(action);
}

QAction* LobbyMenu::addCheckItem(const QString& iconName, const QString& text, bool checked, QActionGroup* group)
{
    QAction* action = addItem(iconName, text);
    action->setCheckable(true);
    action->setChecked(checked);
    action->setProperty(kStayProperty, true);
    if (group)
        group->addAction(action);
    return action;
}

QAction* LobbyMenu::addPingItem(int maxPingMs, const QString& text, bool checked, QActionGroup* group)
{
    QAction* action = addCheckItem(QString(), text, checked, group);
    action->setProperty(kPingProperty, maxPingMs);
    return action;
}

QAction* LobbyMenu::addSwatchItem(const QColor& color, const QString& text, bool checked, QActionGroup* group)
{
    QAction* action = addCheckItem(QString(), text, checked, group);
    action->setProperty(kSwatchProperty, color);
    return action;
}

void LobbyMenu::mouseReleaseEvent(QMouseEvent* event)
{
    QAction* action = actionAt(event->position().toPoint());
    if (action && action->isEnabled() && action->property(kStayProperty).toBool())
    {
        action->trigger();
        update();
        return;
    }
    QMenu::mouseReleaseEvent(event);
}

void LobbyMenu::keyPressEvent(QKeyEvent* event)
{
    QAction* action = activeAction();
    if ((event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter || event->key() == Qt::Key_Space) &&
        action && action->isEnabled() && action->property(kStayProperty).toBool())
    {
        action->trigger();
        update();
        return;
    }
    QMenu::keyPressEvent(event);
}

void LobbyMenu::showEvent(QShowEvent* event)
{
    QMenu::showEvent(event);
    // Item widths are measured before notes exist as far as Qt knows.
    int wanted = minimumWidth();
    const QFontMetrics fm(font());
    const QFontMetrics noteMetrics(LobbyTheme::uiFont(10));
    for (QAction* action : actions())
    {
        const QString note = action->property(kNoteProperty).toString();
        if (!note.isEmpty())
            wanted = std::max(wanted, kMenuTextLeft + fm.horizontalAdvance(action->text()) + 16 +
                                          noteMetrics.horizontalAdvance(note) + 11);
    }
    const QRect bounds = lobbyPopupBounds(parentWidget());
    setGeometry(fitLobbyPopup(QRect(pos(), QSize(std::max(wanted, width()), height())), bounds));
}

void LobbyMenu::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const Tokens& t = LobbyTheme::tokens();

    const QRectF box = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    QPainterPath shape;
    shape.addRoundedRect(box, kMenuRadius, kMenuRadius);
    painter.fillPath(shape, t.panel2);
    painter.setClipPath(shape);

    for (QAction* action : actions())
    {
        const QRect r = actionGeometry(action).adjusted(1, 0, -1, 0);
        if (!action->isVisible() || r.isEmpty() || qobject_cast<QWidgetAction*>(action))
            continue;
        if (action->isSeparator())
        {
            painter.fillRect(QRect(0, r.center().y(), width(), 1), t.line);
            continue;
        }

        const bool enabled = action->isEnabled();
        const bool danger = action->property(kDangerProperty).toBool();
        const bool active = enabled && action == activeAction();
        if (active)
            painter.fillRect(r, danger ? LobbyTheme::mix(t.bad, t.panel2, 0.16) : t.raise);

        const QColor ink = !enabled ? t.faint : danger ? t.bad : active ? t.ink : t.ink2;
        const QColor iconColor = !enabled ? t.faint : danger ? t.bad : active ? t.ink2 : t.muted;

        const QString iconName = action->property(kIconProperty).toString();
        const QVariant ping = action->property(kPingProperty);
        const QVariant swatch = action->property(kSwatchProperty);
        const int textLeft = iconName.isEmpty() && !ping.isValid() && !swatch.isValid() ? 13 : kMenuTextLeft;
        if (!iconName.isEmpty())
        {
            painter.drawPixmap(r.left() + kMenuIconLeft, r.center().y() - kMenuIconSize / 2,
                               LobbyTheme::icon(iconName, iconColor, kMenuIconSize, devicePixelRatioF()));
        }
        else if (ping.isValid())
        {
            painter.drawPixmap(r.left() + kMenuIconLeft, r.center().y() - 7,
                               LobbyTheme::pingLimitIcon(ping.toInt(), iconColor, devicePixelRatioF()));
        }
        else if (swatch.isValid())
        {
            const QRectF chip(r.left() + kMenuIconLeft + 0.5, r.center().y() - 6.5, 14, 14);
            painter.setPen(QPen(t.line2, 1.0));
            painter.setBrush(swatch.value<QColor>());
            painter.drawRoundedRect(chip, 4, 4);
        }
        if (action->isCheckable() && action->isChecked())
        {
            painter.drawPixmap(r.right() - 24, r.center().y() - 7,
                               LobbyTheme::icon(QStringLiteral("check-line"), enabled ? t.accentInk : t.faint, 14,
                                                devicePixelRatioF()));
        }
        painter.setFont(font());
        painter.setPen(ink);
        painter.drawText(r.adjusted(textLeft, 0, -11, 0), Qt::AlignLeft | Qt::AlignVCenter | Qt::TextHideMnemonic, action->text());

        const QString note = action->property(kNoteProperty).toString();
        if (action->menu())
        {
            painter.drawPixmap(r.right() - 20, r.center().y() - 7,
                               LobbyTheme::icon(QStringLiteral("arrow-right-s-line"), t.muted, 14, devicePixelRatioF()));
        }
        else if (!note.isEmpty())
        {
            painter.setFont(LobbyTheme::uiFont(10));
            painter.setPen(t.faint);
            painter.drawText(r.adjusted(textLeft, 0, -11, 0), Qt::AlignRight | Qt::AlignVCenter, note);
        }
    }

    painter.setClipping(false);
    painter.setPen(QPen(t.line2, 1.0));
    painter.setBrush(Qt::NoBrush);
    painter.drawPath(shape);
}

// ── ChatTabBar ───────────────────────────────────────────────────────

namespace
{
    const char* const kTabFaceProperty = "chatTabFace";
    const char* const kTabAttentionProperty = "chatTabAttention";
    // A face's least width while its tab is the current one.
    const char* const kTabFaceCurrentMinimumProperty = "chatTabFaceCurrentMinimum";
    // Shorter than the tab, so it never makes the tab taller.
    constexpr int kTabFaceHeight = 22;
    constexpr int kOverflowWidth = 26;

    // "⋯", for the tabs out of the row; a dot when one of them has something unread.
    class TabOverflowButton : public QToolButton
    {
    public:
        explicit TabOverflowButton(QWidget* parent)
            : QToolButton(parent)
        {
            setAttribute(Qt::WA_Hover);
            setCursor(Qt::PointingHandCursor);
            setFocusPolicy(Qt::NoFocus);
        }

        QColor dot; // invalid: none

    protected:
        void paintEvent(QPaintEvent*) override
        {
            QPainter painter(this);
            painter.setRenderHint(QPainter::Antialiasing);
            const Tokens& t = LobbyTheme::tokens();
            const bool hover = underMouse() || isDown();
            if (hover)
            {
                painter.setPen(Qt::NoPen);
                painter.setBrush(t.raise);
                painter.drawRoundedRect(QRectF(rect()).adjusted(1.5, 3.5, -1.5, -3.5), 5, 5);
            }
            painter.setPen(Qt::NoPen);
            painter.setBrush(hover ? t.ink : t.muted);
            const QPointF middle = QRectF(rect()).center();
            for (int i = -1; i <= 1; ++i)
                painter.drawEllipse(QPointF(middle.x() + i * 5.0, middle.y() + 1.0), 1.6, 1.6);
            if (dot.isValid())
            {
                painter.setBrush(dot);
                painter.drawEllipse(QPointF(width() - 5.5, 7.5), 3.0, 3.0);
            }
        }
    };
} // namespace

// The tab being dragged, over the other tabs' faces. Its own face is over it.
class ChatTabBar::LiftedTab : public QWidget
{
public:
    explicit LiftedTab(ChatTabBar* bar)
        : QWidget(bar), m_bar(bar)
    {
        setAttribute(Qt::WA_TransparentForMouseEvents);
        hide();
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        const int index = m_bar->tabIndex(m_bar->m_liftedTab);
        if (index < 0)
            return;
        QPainter painter(this);
        painter.setFont(m_bar->font());
        m_bar->paintTab(painter, index, -m_bar->tabRect(index).left());
        UserInterface::AppTheme::paintTabAccent(painter, QRectF(rect()));
    }

private:
    ChatTabBar* m_bar;
};

ChatTabBar::ChatTabBar(PanelHeader* header)
    : QTabBar(header), m_header(header)
{
    setAttribute(Qt::WA_Hover);
    m_slide = new QVariantAnimation(this);
    m_slide->setStartValue(1.0);
    m_slide->setEndValue(0.0);
    m_slide->setDuration(130);
    m_slide->setEasingCurve(QEasingCurve::OutCubic);
    connect(m_slide, &QVariantAnimation::valueChanged, this, [this]() {
        positionBadges();
        update();
    });
    connect(m_slide, &QVariantAnimation::finished, this, &ChatTabBar::endSlide);
    m_lifted = new LiftedTab(this);

    // Tabs shrink, then the ones that don't fit go to the overflow menu: the
    // bar never scrolls (scrolling took Lobby and Room out of view with it).
    setUsesScrollButtons(false);
    setElideMode(Qt::ElideNone);
    connect(this, &QTabBar::currentChanged, this, [this]() {
        // Not when the dragged tab's index changes as it moves.
        if (currentTab() != m_dragTab)
        {
            endDrag();
            endSlide();
        }
        // The current tab is always in the row, with room for its close
        // button: which tabs fit can change with it.
        if (count() > 0)
            refreshTab(currentIndex() >= 0 ? currentIndex() : 0);
        positionBadges();
    });

    m_overflow = new TabOverflowButton(this);
    m_overflow->setObjectName("ChatTabOverflow");
    m_overflow->setToolTip(tr("More tabs"));
    m_overflow->setAccessibleName(tr("More tabs"));
    m_overflow->hide();
    connect(m_overflow, &QToolButton::clicked, this, &ChatTabBar::showOverflowMenu);
}

ChatTabBar::~ChatTabBar()
{
    if (m_dragTab >= 0)
        QApplication::restoreOverrideCursor();
}

int ChatTabBar::tabId(int index) const
{
    const QVariant id = tabData(index);
    return id.isValid() ? id.toInt() : -1;
}

int ChatTabBar::tabIndex(int id) const
{
    for (int index = 0; index < count(); ++index)
    {
        if (tabId(index) == id)
            return index;
    }
    return -1;
}

QList<int> ChatTabBar::tabOrder() const
{
    QList<int> ids;
    for (int index = 0; index < count(); ++index)
        ids << tabId(index);
    return ids;
}

void ChatTabBar::setTabOrder(const QList<int>& ids)
{
    int to = 0;
    bool moved = false;
    for (const int id : ids)
    {
        const int from = tabIndex(id);
        if (from < 0)
            continue;
        if (from != to)
        {
            moveTab(from, to);
            moved = true;
        }
        ++to;
    }
    // moveTab counts hidden tabs' widths in where it puts the others.
    if (moved)
        refreshTab(0);
}

void ChatTabBar::tabInserted(int index)
{
    int id = 0;
    for (int other = 0; other < count(); ++other)
    {
        if (other != index)
            id = std::max(id, tabId(other) + 1);
    }
    setTabData(index, id);
    endDrag();
    QTabBar::tabInserted(index);
}

void ChatTabBar::tabRemoved(int index)
{
    endDrag();
    endSlide();
    QTabBar::tabRemoved(index);
}

QSize ChatTabBar::minimumSizeHint() const
{
    return QSize(kOverflowWidth * 2, QTabBar::minimumSizeHint().height());
}

int ChatTabBar::naturalWidth(int index) const
{
    if (const QWidget* face = tabFace(index))
        return face->sizeHint().width() + 2;
    if (tabText(index).isEmpty())
    {
        const QWidget* badge = tabButton(index, QTabBar::RightSide);
        return 38 + (badge ? badge->width() + 2 : 0);
    }
    if (!tabIcon(index).isNull())
        return leastWidth(index) + fontMetrics().horizontalAdvance(tabText(index)) + 6;
    return QTabBar::tabSizeHint(index).width();
}

int ChatTabBar::leastWidth(int index) const
{
    const QWidget* face = tabFace(index);
    if (!face)
    {
        if (tabIcon(index).isNull())
            return naturalWidth(index);
        const QWidget* badge = tabButton(index, QTabBar::RightSide);
        return 38 + (badge ? badge->width() + 2 : 0);
    }
    int least = face->minimumSizeHint().width();
    if (index == currentIndex())
        least = std::max(least, face->property(kTabFaceCurrentMinimumProperty).toInt());
    return std::min(least, face->sizeHint().width()) + 2;
}

void ChatTabBar::setEqualWidthTabs(bool equal)
{
    if (m_equalWidth == equal)
        return;
    m_equalWidth = equal;
    emit equalWidthTabsChanged(equal);
    if (count())
        refreshTab(0);
    updateGeometry();
    update();
}

QList<int> ChatTabBar::equalWidths() const
{
    // The narrowest tab can still show a player tile and its close button.
    constexpr int minimum = 50;
    constexpr int maximum = 168;
    QList<int> widths(count(), 0);
    QList<int> row;
    for (int i = 0; i < count(); ++i)
        if (isTabVisible(i))
            row.append(i);
    if (row.isEmpty())
        return widths;

    int room = width();
    if (row.size() > 1 && row.size() * minimum > room)
    {
        room -= kOverflowWidth;
        const int capacity = std::max(1, room / minimum);
        const int selected = row.indexOf(currentIndex());
        row.resize(capacity);
        if (selected >= capacity)
            row.last() = currentIndex();
    }
    const int size = std::clamp(room / int(row.size()), 1, maximum);
    for (int index : row)
        widths[index] = size;
    return widths;
}

// Keep the selected label readable. Inactive channels can collapse to an
// icon and conversations can share the remaining space for their names.
QList<int> ChatTabBar::fittedWidths() const
{
    if (m_equalWidth)
        return equalWidths();
    const int n = count();
    QList<int> natural(n, 0);
    QList<int> widths(n, 0);
    const int selected = currentIndex();
    int spare = width();
    int visible = 0;
    for (int i = 0; i < n; ++i)
    {
        if (!isTabVisible(i))
            continue;
        ++visible;
        natural[i] = naturalWidth(i);
        widths[i] = i == selected && !tabFace(i) ? natural[i] : leastWidth(i);
        spare -= widths[i];
    }
    if (width() <= 0)
        return natural;

    // Overflow conversations from the end first, then channels. Leave the
    // selected tab in the row even if it's the only one that fits.
    if (spare < 0 && visible > 1)
    {
        spare -= kOverflowWidth;
        for (bool faces : { true, false })
        {
            for (int i = n - 1; i >= 0 && spare < 0; --i)
            {
                if (widths[i] && i != selected && (tabFace(i) != nullptr) == faces)
                {
                    spare += widths[i];
                    widths[i] = 0;
                }
            }
        }
    }

    if (selected >= 0 && widths[selected])
    {
        const int extra = std::min(spare, natural[selected] - widths[selected]);
        widths[selected] += extra;
        spare -= extra;
    }
    // A channel label either fits or collapses to its icon. Give any
    // remaining space to inactive conversations, shortest names first.
    QList<int> conversations;
    for (int i = 0; i < n && spare > 0; ++i)
    {
        if (!widths[i] || i == selected)
            continue;
        if (tabFace(i))
            conversations.append(i);
        else if (const int extra = natural[i] - widths[i]; extra <= spare)
        {
            widths[i] = natural[i];
            spare -= extra;
        }
    }
    std::sort(conversations.begin(), conversations.end(), [&](int a, int b) { return natural[a] < natural[b]; });
    int remaining = conversations.size();
    for (int i : conversations)
    {
        const int extra = std::min(spare / remaining, natural[i] - widths[i]);
        widths[i] += extra;
        spare -= extra;
        --remaining;
    }
    return widths;
}

void ChatTabBar::showTab(int index, bool visible)
{
    if (isTabVisible(index) == visible)
        return;
    endDrag();
    setTabVisible(index, visible);
}

void ChatTabBar::setTabFace(int index, QWidget* face)
{
    face->setProperty(kTabFaceProperty, true);
    // Until it's placed: QTabBar counts a button's current size into the tab's height.
    face->resize(face->sizeHint().width(), kTabFaceHeight);
    setTabButton(index, QTabBar::LeftSide, face);
}

QWidget* ChatTabBar::tabFace(int index) const
{
    QWidget* face = tabButton(index, QTabBar::LeftSide);
    return face && face->property(kTabFaceProperty).toBool() ? face : nullptr;
}

void ChatTabBar::setTabAttention(int index, bool attention)
{
    if (QWidget* face = tabFace(index))
        face->setProperty(kTabAttentionProperty, attention);
    positionBadges();
}

void ChatTabBar::refreshTab(int index)
{
    // The same text, but QTabBar lays every tab out again for it.
    setTabText(index, tabText(index));
}

// The width fittedWidths gives it, both ways, so QTabBar lays the tabs out
// exactly so: 0 for a tab out of the row.
QSize ChatTabBar::tabSizeHint(int index) const
{
    QSize size = QTabBar::tabSizeHint(index);
    size.setWidth(fittedWidths().value(index));
    return size;
}

bool ChatTabBar::event(QEvent* event)
{
    if (event->type() == QEvent::Move)
        updateDivider();
    if (event->type() == QEvent::WindowDeactivate)
        endDrag();
    else if (event->type() == QEvent::HoverEnter || event->type() == QEvent::HoverMove)
        refreshHand();
    if (event->type() == QEvent::ToolTip)
    {
        auto* help = static_cast<QHelpEvent*>(event);
        const int index = tabAt(help->pos());
        if (index >= 0 && tabToolTip(index).isEmpty() && !tabText(index).isEmpty())
        {
            QStyleOptionTab option;
            initStyleOption(&option, index);
            if (m_equalWidth ? fontMetrics().horizontalAdvance(tabText(index)) > channelTextRect(index).width()
                             : option.text != tabText(index))
                QToolTip::showText(help->globalPos(), tabText(index), this, tabRect(index));
            else
                QToolTip::hideText();
            return true;
        }
    }
    return QTabBar::event(event);
}

void ChatTabBar::initStyleOption(QStyleOptionTab* option, int index) const
{
    QTabBar::initStyleOption(option, index);
    if (!m_equalWidth && !tabFace(index) && !option->icon.isNull() && !tabText(index).isEmpty() && option->rect.width() < naturalWidth(index))
    {
        // Even the selected label may exceed the whole row beside overflow.
        const int room = option->rect.width() - leastWidth(index) - 6;
        option->text = index == currentIndex() && room > 0
            ? fontMetrics().elidedText(tabText(index), Qt::ElideRight, room) : QString();
    }
    // The pointer holds the dragged tab; the others under it aren't hovered.
    if (m_dragTab >= 0)
        option->state &= ~QStyle::State_MouseOver;
}

void ChatTabBar::paintEvent(QPaintEvent* event)
{
    // Some styles still paint an icon for a zero-width tab over the overflow button.
    if (!m_equalWidth && m_liftedTab < 0 && m_overflow->isHidden())
    {
        QTabBar::paintEvent(event);
        return;
    }
    // While a tab is dragged, or slides home: each where it's drawn, and the
    // lifted one not here.
    QPainter painter(this);
    for (const int id : rowTabs())
    {
        if (id != m_liftedTab)
            paintTab(painter, tabIndex(id), drawnShift(tabIndex(id)));
    }
}

QRect ChatTabBar::channelTextRect(int index) const
{
    const QWidget* badge = tabButton(index, QTabBar::RightSide);
    const int right = 5 + (badge ? badge->width() + 4 : 0);
    return tabRect(index).adjusted(tabIcon(index).isNull() ? 7 : 27, 2, -right, 0);
}

// The shift goes to the painter, not to the option's rect: the style sheet
// places a tab's text by the bar's tabRect, not by the option.
void ChatTabBar::paintTab(QPainter& painter, int index, int shift)
{
    QStyleOptionTab option;
    initStyleOption(&option, index);
    painter.save();
    painter.translate(shift, 0);
    // Let the theme paint the tab itself. Paint the label separately so
    // only its ink fades, including when the tab is lifted for dragging.
    const bool channel = m_equalWidth && !tabFace(index);
    if (channel)
    {
        option.icon = QIcon();
        option.text.clear();
    }
    style()->drawControl(QStyle::CE_TabBarTab, &option, &painter, this);
    if (channel)
    {
        const auto& theme = LobbyTheme::tokens();
        const bool active = option.state & (QStyle::State_Selected | QStyle::State_MouseOver);
        const QRect label = channelTextRect(index);
        tabIcon(index).paint(&painter, QRect(option.rect.left() + 7, label.center().y() - 7, 16, 16));
        drawFadedText(painter, label, tabText(index), active ? theme.ink : theme.muted);
    }
    painter.restore();
}

QSize ChatTabBar::minimumTabSizeHint(int index) const
{
    return tabSizeHint(index);
}

void ChatTabBar::tabLayoutChange()
{
    QTabBar::tabLayoutChange();
    positionBadges();
}

void ChatTabBar::showOverflowMenu()
{
    LobbyMenu menu(this);
    for (int index = 0; index < count(); ++index)
    {
        if (!isTabVisible(index) || tabRect(index).width() > 0)
            continue;
        const QString name = !accessibleTabName(index).isEmpty() ? accessibleTabName(index) : tabText(index);
        const QWidget* face = tabFace(index);
        const QWidget* badge = tabButton(index, QTabBar::RightSide);
        const bool unread = face ? face->property(kTabAttentionProperty).toBool() : badge != nullptr;
        QAction* item = menu.addItem(QString(), unread ? name + QStringLiteral("  •") : name);
        connect(item, &QAction::triggered, this, [this, index]() { setCurrentIndex(index); });
    }
    menu.execBelow(m_overflow, Qt::AlignRight);
}

ChatTabBar::HiddenUnread ChatTabBar::unreadOutOfRow() const
{
    HiddenUnread found = HiddenUnread::None;
    for (int index = 0; index < count(); ++index)
    {
        if (!isTabVisible(index) || tabRect(index).width() > 0)
            continue;
        const QWidget* face = tabFace(index);
        const QWidget* badge = tabButton(index, QTabBar::RightSide);
        if (face ? !face->property(kTabAttentionProperty).toBool() : !badge)
            continue;
        // A fixed tab's badge is amber for a mention; the dot matches it.
        if (face || !badge->property("mention").toBool())
            return HiddenUnread::Message;
        found = HiddenUnread::Mention;
    }
    return found;
}

void ChatTabBar::childEvent(QChildEvent* event)
{
    QTabBar::childEvent(event);
    // Faces and badges. QTabBar moves them each time it lays out or scrolls the
    // tabs, so each move gets corrected.
    if (event->added() && event->child()->isWidgetType())
        event->child()->installEventFilter(this);
}

bool ChatTabBar::eventFilter(QObject* watched, QEvent* event)
{
    if (event->type() == QEvent::Move && watched->parent() == this && watched != m_overflow)
    {
        for (int index = 0; index < count(); ++index)
        {
            if (watched == tabButton(index, QTabBar::LeftSide) || watched == tabButton(index, QTabBar::RightSide))
            {
                placeTabButtons(index);
                break;
            }
        }
    }
    return QTabBar::eventFilter(watched, event);
}

void ChatTabBar::mousePressEvent(QMouseEvent* event)
{
    // Taken, so the release comes here too.
    if (event->button() == Qt::MiddleButton && tabFace(tabAt(event->position().toPoint())))
    {
        event->accept();
        return;
    }
    const int pressed = tabId(tabAt(event->position().toPoint()));
    QTabBar::mousePressEvent(event);
    if (event->button() == Qt::LeftButton)
    {
        m_pressedTab = pressed;
        m_pressPos = event->position().toPoint();
    }
}

void ChatTabBar::mouseMoveEvent(QMouseEvent* event)
{
    if (!(event->buttons() & Qt::LeftButton))
    {
        m_pressedTab = -1;
        endDrag();
    }
    // Not position(): it's off when it came through a face that has moved since.
    const QPoint pos = mapFromGlobal(event->globalPosition()).toPoint();
    if (m_pressedTab >= 0 && (pos - m_pressPos).manhattanLength() >= QApplication::startDragDistance())
        beginDrag();
    if (m_dragTab >= 0)
    {
        const bool outside = !rect().adjusted(-24, -16, 24, 16).contains(pos);
        if (outside)
        {
            // Hand the drag to the lobby's panel overlay. A cancelled drop
            // must leave the tabs in their original order.
            const int tab = m_dragTab;
            setTabOrder(m_dragOrder);
            endDrag();
            endSlide();
            emit panelDragStarted(tab, event->globalPosition().toPoint());
            event->accept();
            return;
        }
        dragTo(pos.x());
    }
    QTabBar::mouseMoveEvent(event);
}

void ChatTabBar::mouseReleaseEvent(QMouseEvent* event)
{
    if (event->button() == Qt::MiddleButton)
    {
        const int index = tabAt(event->position().toPoint());
        if (tabFace(index))
        {
            emit tabCloseRequested(index);
            return;
        }
    }
    if (event->button() == Qt::LeftButton)
    {
        m_pressedTab = -1;
        endDrag();
    }
    QTabBar::mouseReleaseEvent(event);
}

void ChatTabBar::contextMenuEvent(QContextMenuEvent* event)
{
    if (m_dragTab >= 0)
        return;
    const int index = tabAt(event->pos());
    if (index >= 0)
    {
        emit tabMenuRequested(index, event->globalPos());
        return;
    }
    QTabBar::contextMenuEvent(event);
}

void ChatTabBar::hideEvent(QHideEvent* event)
{
    m_pressedTab = -1;
    endDrag();
    endSlide();
    QTabBar::hideEvent(event);
}

void ChatTabBar::beginDrag()
{
    const int id = std::exchange(m_pressedTab, -1);
    const int index = tabIndex(id);
    const QList<int> row = rowTabs();
    // The press made it the current tab, so it's in the row.
    if (index < 0 || index != currentIndex() || !row.contains(id))
        return;
    endSlide();
    const QRect rect = tabRect(index);
    m_dragTab = id;
    m_dragGrab = std::clamp(m_pressPos.x() - rect.left(), 0, rect.width());
    m_dragLeft = rect.left();
    m_dragSlot = int(row.indexOf(id));
    m_dragOrder = tabOrder();

    m_liftedTab = id;
    setProperty("tabAccentElsewhere", true); // m_lifted paints it
    m_lifted->show();
    m_lifted->raise();
    for (const QTabBar::ButtonPosition side : { QTabBar::LeftSide, QTabBar::RightSide })
    {
        if (QWidget* part = tabButton(index, side))
            part->raise();
    }
    QToolTip::hideText();
    QApplication::setOverrideCursor(Qt::ClosedHandCursor);
}

void ChatTabBar::dragTo(int x)
{
    QList<int> others = rowTabs();
    const int left = tabRect(tabIndex(others.first())).left();
    const int end = tabRect(tabIndex(others.last())).right() + 1;
    const int width = tabRect(tabIndex(m_dragTab)).width();
    m_dragLeft = std::clamp(x - m_dragGrab, left, std::max(left, end - width));

    // The place it's nearest to: before all the others, after the first, ...
    const int slot = int(others.indexOf(m_dragTab));
    others.removeAt(slot);
    int nearest = 0;
    int at = left;
    for (int i = 1, off = std::abs(m_dragLeft - left); i <= others.size(); ++i)
    {
        at += tabRect(tabIndex(others[i - 1])).width();
        if (std::abs(m_dragLeft - at) < off)
        {
            off = std::abs(m_dragLeft - at);
            nearest = i;
        }
    }
    if (nearest != slot)
    {
        const QHash<int, int> lefts = drawnLefts();
        setTabOrder(dragOrder(nearest));
        slideFrom(lefts);
    }
    positionBadges();
    update();
}

void ChatTabBar::endDrag()
{
    if (m_dragTab < 0)
        return;
    const QHash<int, int> lefts = drawnLefts();
    m_dragTab = -1;
    QApplication::restoreOverrideCursor();
    slideFrom(lefts);
    if (tabOrder() != m_dragOrder)
        emit tabsReordered();
}

// The tabs that aren't in the row follow the ones that are: each stays right
// behind the tab that was before it. One with no face goes by those alone, so
// Lobby dragged past a conversation is still before Room when that shows up.
QList<int> ChatTabBar::dragOrder(int slot) const
{
    if (slot == m_dragSlot)
        return m_dragOrder;
    QList<int> order = rowTabs();
    order.removeOne(m_dragTab);
    order.insert(slot, m_dragTab);
    const auto hasFace = [this](int id) { return tabFace(tabIndex(id)) != nullptr; };
    for (int i = 0; i < m_dragOrder.size(); ++i)
    {
        const int id = m_dragOrder[i];
        if (order.contains(id))
            continue;
        const bool face = hasFace(id);
        int at = -1;
        for (int before = i - 1; before >= 0 && at < 0; --before)
        {
            if (face || !hasFace(m_dragOrder[before]))
                at = int(order.indexOf(m_dragOrder[before])) + 1;
        }
        // The first of those: still ahead of the others.
        for (int other = 0; other < order.size() && at < 0 && !face; ++other)
        {
            if (!hasFace(order[other]))
                at = other;
        }
        order.insert(std::max(at, 0), id);
    }
    return order;
}

QList<int> ChatTabBar::rowTabs() const
{
    QList<int> ids;
    for (int index = 0; index < count(); ++index)
    {
        if (isTabVisible(index) && tabRect(index).width() > 0)
            ids << tabId(index);
    }
    return ids;
}

int ChatTabBar::drawnShift(int index) const
{
    if (m_dragTab < 0 && m_slideFrom.isEmpty())
        return 0;
    const int id = tabId(index);
    if (id >= 0 && id == m_dragTab)
        return m_dragLeft - tabRect(index).left();
    return qRound(m_slideFrom.value(id) * m_slide->currentValue().toReal());
}

QHash<int, int> ChatTabBar::drawnLefts() const
{
    QHash<int, int> lefts;
    for (const int id : rowTabs())
        lefts.insert(id, tabRect(tabIndex(id)).left() + drawnShift(tabIndex(id)));
    return lefts;
}

void ChatTabBar::slideFrom(const QHash<int, int>& lefts)
{
    m_slide->stop();
    m_slideFrom.clear();
    for (const int id : rowTabs())
    {
        if (id != m_dragTab && lefts.contains(id))
            m_slideFrom.insert(id, lefts.value(id) - tabRect(tabIndex(id)).left());
    }
    m_slide->start();
}

void ChatTabBar::endSlide()
{
    if (m_slideFrom.isEmpty() && m_liftedTab < 0)
        return;
    m_slide->stop();
    m_slideFrom.clear();
    if (m_dragTab < 0)
    {
        m_liftedTab = -1;
        m_lifted->hide();
        setProperty("tabAccentElsewhere", false);
    }
    positionBadges();
    update();
}

// An open hand over the bar while its tabs can be dragged. Off the tabs too:
// there the panel can (PanelLayout, which has the hand to itself otherwise).
void ChatTabBar::refreshHand()
{
    const bool hand = !rowTabs().isEmpty();
    if (hand && !testAttribute(Qt::WA_SetCursor))
        setCursor(Qt::OpenHandCursor);
    else if (!hand && m_hand)
        unsetCursor();
    m_hand = hand;
}

void ChatTabBar::updateDivider()
{
    const int index = currentIndex();
    QRect gap;
    if (index >= 0 && isTabVisible(index))
    {
        // Keep the tab's 1px sides and the 2px trailing margin on the divider.
        gap = tabRect(index).translated(drawnShift(index), 0).adjusted(1, 0, -3, 0);
        gap = gap.intersected(rect()).translated(pos());
    }
    m_header->setDividerGap(gap);
}

void ChatTabBar::positionBadges()
{
    updateDivider();
    int rowEnd = 0;
    int outOfRow = 0;
    for (int index = 0; index < count(); ++index)
    {
        placeTabButtons(index);
        if (!isTabVisible(index))
            continue;
        const QRect rect = tabRect(index);
        if (rect.width() > 0)
            rowEnd = std::max(rowEnd, rect.right() + 1);
        else
            ++outOfRow;
    }
    if (const int lifted = tabIndex(m_liftedTab); lifted >= 0)
        m_lifted->setGeometry(tabRect(lifted).translated(drawnShift(lifted), 0));
    refreshHand();
    // The "⋯" right after the last tab in the row, with a dot for anything
    // unread among the tabs out of it.
    m_overflow->setVisible(outOfRow > 0);
    if (outOfRow > 0)
    {
        const int height = std::min(this->height(), 30);
        m_overflow->setGeometry(std::min(rowEnd, width() - kOverflowWidth), (this->height() - height) / 2,
                                kOverflowWidth, height);
        const HiddenUnread unread = unreadOutOfRow();
        auto* button = static_cast<TabOverflowButton*>(m_overflow);
        const Tokens& t = LobbyTheme::tokens();
        button->dot = unread == HiddenUnread::None ? QColor() : unread == HiddenUnread::Mention ? t.warn : t.liveBg;
        button->setToolTip(outOfRow == 1 ? tr("1 more tab") : tr("%1 more tabs").arg(outOfRow));
        button->raise();
        button->update();
    }
}

void ChatTabBar::placeTabButtons(int index)
{
    if (!isTabVisible(index))
        return;
    // A tab out of the row shows none of its parts.
    const bool inRow = tabRect(index).width() > 0;
    if (QWidget* face = tabFace(index))
    {
        if (face->isHidden() == inRow)
            face->setVisible(inRow);
        // Across the whole tab, inside its border.
        const QRect tab = tabRect(index).translated(drawnShift(index), 0).adjusted(1, 0, -1, 0);
        const QRect rect = m_equalWidth ? tab
            : QRect(tab.left(), tab.top() + (tab.height() - kTabFaceHeight + 1) / 2, tab.width(), kTabFaceHeight);
        if (inRow && face->geometry() != rect)
            face->setGeometry(rect);
    }

    constexpr int gap = 5;
    QWidget* badge = tabButton(index, QTabBar::RightSide);
    if (badge && badge->isHidden() == inRow)
        badge->setVisible(inRow);
    if (!badge || !inRow)
        return;
    if (m_equalWidth)
    {
        const QRect tab = tabRect(index).translated(drawnShift(index), 0);
        badge->move(tab.right() + 1 - 5 - badge->width(), tab.top() + (tab.height() - badge->height()) / 2);
        return;
    }

    QStyleOptionTab option;
    initStyleOption(&option, index);
    const QRect button = style()->subElementRect(QStyle::SE_TabBarTabRightButton, &option, this);
    const QRect text = style()->subElementRect(QStyle::SE_TabBarTabText, &option, this);
    // With no text, where QTabBar has it.
    const bool textless = option.text.isEmpty();
    const int left = textless ? button.left() : std::min(button.left(), text.right() + 1 + gap);
    const QPoint pos(left + drawnShift(index), button.top());
    if ((textless || text.isValid()) && badge->pos() != pos)
        badge->move(pos);
}

// ── PlayerTile ───────────────────────────────────────────────────────

PlayerTile::PlayerTile(int side, QWidget* parent)
    : QWidget(parent)
{
    setFixedSize(side, side);
}

void PlayerTile::setPlayer(const QString& name)
{
    m_name = name;
    update();
}

void PlayerTile::setDimmed(bool dimmed)
{
    m_dimmed = dimmed;
    update();
}

void PlayerTile::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const Tokens& t = LobbyTheme::tokens();

    // The color scheme's, as your own avatar in the header is.
    QColor top = t.accentHi;
    QColor bottom = t.accentLo;
    QColor ink = t.onAccent;
    if (m_dimmed)
    {
        top = LobbyTheme::mix(top, t.line2, 0.25);
        bottom = LobbyTheme::mix(bottom, t.line2, 0.25);
        ink = LobbyTheme::mix(ink, t.line2, 0.5);
    }

    const qreal radius = width() * 0.22;
    QPainterPath shape;
    shape.addRoundedRect(QRectF(rect()), radius, radius);
    QLinearGradient fill(0, 0, width(), height());
    fill.setColorAt(0, top);
    fill.setColorAt(1, bottom);
    painter.fillPath(shape, fill);
    painter.setClipPath(shape);
    painter.fillRect(QRect(0, height() - 2, width(), 2), QColor(0, 0, 0, 56));
    painter.fillRect(QRect(0, 0, width(), 1), QColor(255, 255, 255, 70));
    painter.setRenderHint(QPainter::Antialiasing, false);
    LobbyTheme::paintScanlines(painter, QRectF(rect()), QColor(0, 0, 0, 28));

    painter.setPen(ink);
    painter.setFont(LobbyTheme::pixelFont(int(width() * 0.46)));
    painter.drawText(QRectF(rect()).translated(0, LobbyTheme::pixelTextDrop(painter.font())), Qt::AlignCenter, LobbyTheme::nameInitial(m_name));
}

// ── ChatView ─────────────────────────────────────────────────────────

namespace
{
    const QString kUserScheme = QStringLiteral("lobby-user:");

    // QTextEdit::append only follows new lines while the view is exactly at
    // the bottom. When the text grows without an append, the reader is left
    // a few lines up and every later append stays parked there. That happens
    // when the splitter narrows the chat column and lines rewrap. Remember
    // whether the reader was at the bottom and keep them there when the range
    // grows; scrolling up still holds the view.
    void keepChatAtBottom(QTextEdit* view)
    {
        QScrollBar* bar = view->verticalScrollBar();
        auto atBottom = std::make_shared<bool>(true);
        QObject::connect(bar, &QScrollBar::valueChanged, view, [bar, atBottom](int value) {
            *atBottom = value >= bar->maximum();
        });
        QObject::connect(bar, &QScrollBar::rangeChanged, view, [bar, atBottom](int, int max) {
            if (*atBottom) bar->setValue(max);
        });
    }
} // namespace

ChatView::ChatView(QWidget* parent)
    : QTextEdit(parent)
{
    setReadOnly(true);
    setLineWrapMode(QTextEdit::WidgetWidth);
    setFrameShape(QFrame::NoFrame);
    setFont(LobbyTheme::uiFont(12));
    viewport()->setAutoFillBackground(false);
    viewport()->setMouseTracking(true);
    keepChatAtBottom(this);
}

QString ChatView::userHref(quint64 userId, const QString& name)
{
    // lobby-user:<id>/<name, percent-encoded>
    QString href = kUserScheme + QString::number(userId);
    if (!name.isEmpty())
        href += QLatin1Char('/') + QString::fromLatin1(QUrl::toPercentEncoding(name));
    return href;
}

void ChatView::setUserResolver(std::function<quint64(quint64, const QString&)> resolver)
{
    m_resolver = std::move(resolver);
}

void ChatView::addLine(const QString& html)
{
    append(html);

    // Breathing room between messages.
    QTextCursor cursor(document()->lastBlock());
    QTextBlockFormat format = cursor.blockFormat();
    format.setBottomMargin(5);
    cursor.setBlockFormat(format);
}

quint64 ChatView::userAt(const QPoint& pos) const
{
    const QString href = anchorAt(pos);
    if (!href.startsWith(kUserScheme))
        return 0;
    const QString rest = href.mid(kUserScheme.size());
    const qsizetype slash = rest.indexOf(QLatin1Char('/'));
    const quint64 userId = (slash < 0 ? rest : rest.left(slash)).toULongLong();
    if (userId == 0)
        return 0;
    if (!m_resolver)
        return userId;
    const QString name = slash < 0 ? QString() : QUrl::fromPercentEncoding(rest.mid(slash + 1).toLatin1());
    return m_resolver(userId, name);
}

void ChatView::mousePressEvent(QMouseEvent* event)
{
    m_pressPos = event->position().toPoint();
    QTextEdit::mousePressEvent(event);
}

void ChatView::mouseMoveEvent(QMouseEvent* event)
{
    // The pointer only over a name that opens a menu; text everywhere else,
    // and on a name whose player has gone.
    viewport()->setCursor(userAt(event->position().toPoint()) != 0 ? Qt::PointingHandCursor : Qt::IBeamCursor);
    QTextEdit::mouseMoveEvent(event);
}

void ChatView::mouseReleaseEvent(QMouseEvent* event)
{
    QTextEdit::mouseReleaseEvent(event);
    // A click, not the end of selecting text.
    const QPoint pos = event->position().toPoint();
    if (event->button() != Qt::LeftButton || (pos - m_pressPos).manhattanLength() > 3)
        return;
    if (const quint64 userId = userAt(pos))
        emit userActivated(userId, event->globalPosition().toPoint());
}

void ChatView::contextMenuEvent(QContextMenuEvent* event)
{
    // A scroll area receives this from its viewport, in the viewport's coordinates.
    if (const quint64 userId = userAt(event->pos()))
    {
        emit userActivated(userId, event->globalPos());
        return;
    }
    QTextEdit::contextMenuEvent(event);
}

// ── UndoToast ────────────────────────────────────────────────────────

namespace
{
    constexpr qint64 kToastMs = 8'000;

    // How much of the toast's time is left, as a thin bar.
    class ToastMeter : public QWidget
    {
    public:
        explicit ToastMeter(QWidget* parent) : QWidget(parent) { setFixedSize(34, 3); }
        void setFraction(qreal fraction) { m_fraction = fraction; update(); }

    protected:
        void paintEvent(QPaintEvent*) override
        {
            QPainter painter(this);
            const Tokens& t = LobbyTheme::tokens();
            painter.fillRect(rect(), t.line2);
            painter.fillRect(QRectF(0, 0, width() * m_fraction, height()), t.ink2);
        }

    private:
        qreal m_fraction = 1.0;
    };
} // namespace

UndoToast::UndoToast(QWidget* parent)
    : QFrame(parent)
{
    setObjectName("UndoToast");
    setFixedHeight(40);
    auto* lay = new QHBoxLayout(this);
    lay->setContentsMargins(12, 0, 8, 0);
    lay->setSpacing(10);
    lay->addWidget(new IconLabel(QStringLiteral("check-line"), Role::Ok, 16, this));
    m_text = new QLabel(this);
    m_text->setFont(LobbyTheme::uiFont(12));
    m_text->setTextFormat(Qt::RichText);
    lay->addWidget(m_text);
    m_meter = new ToastMeter(this);
    lay->addWidget(m_meter);
    m_undo = new LobbyButton(tr("Undo"), LobbyButton::Kind::Ghost, this);
    m_undo->setObjectName("ToastUndo");
    m_undo->setButtonSize(LobbyButton::Size::Small);
    lay->addWidget(m_undo);
    connect(m_undo, &QPushButton::clicked, this, [this]() {
        hide();
        m_timer->stop();
        emit undoClicked();
    });

    m_timer = new QTimer(this);
    m_timer->setInterval(100);
    connect(m_timer, &QTimer::timeout, this, &UndoToast::tick);
    setVisible(false);
}

void UndoToast::showMessage(const QString& text, bool canUndo)
{
    m_text->setText(text);
    m_undo->setVisible(canUndo);
    m_meter->setVisible(canUndo);
    m_shownAtMs = QDateTime::currentMSecsSinceEpoch();
    m_timer->start();
    adjustSize();
    show();
    raise();
    tick();
}

void UndoToast::tick()
{
    const qint64 elapsed = QDateTime::currentMSecsSinceEpoch() - m_shownAtMs;
    if (elapsed >= kToastMs)
    {
        m_timer->stop();
        hide();
        return;
    }
    static_cast<ToastMeter*>(m_meter)->setFraction(1.0 - qreal(elapsed) / kToastMs);
}

void UndoToast::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const Tokens& t = LobbyTheme::tokens();
    painter.setPen(QPen(t.line2, 1.0));
    painter.setBrush(t.panel2);
    painter.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 9, 9);
}

// ── MentionPopup ─────────────────────────────────────────────────────

namespace
{
    constexpr int kMentionRow = 26;
    constexpr int kMentionHeading = 22;
    constexpr int kMentionFooter = 25;

} // namespace

QColor UserInterface::Dialog::presenceColor(const QString& state)
{
    const Tokens& t = LobbyTheme::tokens();
    if (state == QLatin1String("hosting") || state == QLatin1String("in_room")) return t.stateRoom;
    if (state == QLatin1String("searching")) return t.warn;
    if (state == QLatin1String("playing"))   return t.live;
    if (state == QLatin1String("spectating")) return t.stateWatch;
    if (state == QLatin1String("idle") || state == QLatin1String("browsing")) return t.ok;
    return t.muted;
}

void UserInterface::Dialog::tipOnlyWhenElided(ElidedLabel* label)
{
    setToolTipWhenElided(label, [label]() { return label->isElided(); });
}

MentionPopup::MentionPopup(QWidget* parent)
    : QFrame(parent)
{
    setObjectName("MentionPopup");
    setMouseTracking(true);
    setFocusPolicy(Qt::NoFocus);
    setVisible(false);
}

void MentionPopup::setCandidates(const QList<MentionCandidate>& candidates, int typed, const QString& heading)
{
    m_rows = candidates;
    m_typed = typed;
    m_heading = heading;
    m_selected = 0;
    updateGeometry();
    update();
}

void MentionPopup::moveSelection(int delta)
{
    if (m_rows.isEmpty())
        return;
    m_selected = (m_selected + delta + int(m_rows.size())) % int(m_rows.size());
    update();
}

QString MentionPopup::selectedName() const
{
    return m_selected >= 0 && m_selected < m_rows.size() ? m_rows.at(m_selected).name : QString();
}

int MentionPopup::rowsTop() const
{
    return m_heading.isEmpty() ? 1 : kMentionHeading;
}

QSize MentionPopup::sizeHint() const
{
    return QSize(200, rowsTop() + int(m_rows.size()) * kMentionRow + kMentionFooter);
}

int MentionPopup::rowAt(const QPoint& pos) const
{
    const int row = (pos.y() - rowsTop()) / kMentionRow;
    return pos.y() >= rowsTop() && row < m_rows.size() ? row : -1;
}

void MentionPopup::mouseMoveEvent(QMouseEvent* event)
{
    const int row = rowAt(event->position().toPoint());
    if (row >= 0 && row != m_selected)
    {
        m_selected = row;
        update();
    }
}

void MentionPopup::mousePressEvent(QMouseEvent* event)
{
    const int row = rowAt(event->position().toPoint());
    if (row >= 0)
        emit picked(m_rows.at(row).name);
}

void MentionPopup::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const Tokens& t = LobbyTheme::tokens();

    const QRectF box = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    QPainterPath shape;
    shape.addRoundedRect(box, 8, 8);
    painter.fillPath(shape, t.panel2);
    painter.setClipPath(shape);

    if (!m_heading.isEmpty())
    {
        QFont font = LobbyTheme::uiFont(9, QFont::DemiBold);
        font.setLetterSpacing(QFont::AbsoluteSpacing, 0.9);
        painter.setFont(font);
        painter.setPen(t.muted);
        painter.drawText(QRect(10, 0, width() - 20, kMentionHeading), Qt::AlignLeft | Qt::AlignVCenter, m_heading.toUpper());
    }

    int y = rowsTop();
    for (int i = 0; i < m_rows.size(); ++i, y += kMentionRow)
    {
        const MentionCandidate& row = m_rows.at(i);
        const QRect r(0, y, width(), kMentionRow);
        if (i == m_selected)
        {
            painter.fillRect(r, t.raise);
            painter.fillRect(QRect(0, y, 2, kMentionRow), t.accent);
        }
        painter.setPen(Qt::NoPen);
        painter.setBrush(presenceColor(row.state));
        painter.drawEllipse(QPointF(13.5, r.center().y() + 0.5), 3.5, 3.5);

        const QFont strong = LobbyTheme::uiFont(12, QFont::Bold);
        const QFont plain = LobbyTheme::uiFont(12);
        const QString head = row.name.left(m_typed);
        const QString rest = row.name.mid(m_typed);
        int x = 24;
        painter.setFont(strong);
        painter.setPen(t.ink);
        painter.drawText(QRect(x, y, 200, kMentionRow), Qt::AlignLeft | Qt::AlignVCenter, head);
        x += QFontMetrics(strong).horizontalAdvance(head);
        painter.setFont(plain);
        painter.setPen(i == m_selected ? t.ink : t.ink2);
        painter.drawText(QRect(x, y, 200, kMentionRow), Qt::AlignLeft | Qt::AlignVCenter, rest);
        x += QFontMetrics(plain).horizontalAdvance(rest);

        const QPixmap flag = LobbyTheme::flag(row.country, devicePixelRatioF());
        if (!flag.isNull())
            painter.drawPixmap(QPointF(x + 7, r.center().y() - 4.5), flag);

        painter.setFont(LobbyTheme::uiFont(10));
        painter.setPen(t.muted);
        painter.drawText(r.adjusted(0, 0, -10, 0), Qt::AlignRight | Qt::AlignVCenter, row.note);
    }

    painter.fillRect(QRect(0, y, width(), 1), t.line);
    painter.setFont(LobbyTheme::uiFont(10));
    painter.setPen(t.muted);
    painter.drawText(QRect(10, y + 1, width() - 20, kMentionFooter - 1), Qt::AlignLeft | Qt::AlignVCenter,
                     tr("↑↓ choose   Tab insert   Esc close"));

    painter.setClipping(false);
    painter.setPen(QPen(t.line2, 1.0));
    painter.setBrush(Qt::NoBrush);
    painter.drawPath(shape);
}

#endif // NETPLAY
