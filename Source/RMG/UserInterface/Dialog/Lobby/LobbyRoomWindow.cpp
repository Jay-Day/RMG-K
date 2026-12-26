#ifdef NETPLAY

#include "LobbyRoomWindow.hpp"
#include "LobbyPanelLayout.hpp"
#include "LobbyTheme.hpp"
#include "LobbyWidgets.hpp"

#include <QApplication>
#include <QCloseEvent>
#include <QHBoxLayout>
#include <QHelpEvent>
#include <QIcon>
#include <QKeyEvent>
#include <QMap>
#include <QMouseEvent>
#include <QScrollArea>
#include <QScrollBar>
#include <QPainter>
#include <QPainterPath>
#include <QTimer>
#include <QToolTip>
#include <QVBoxLayout>

#include <algorithm>
#include <functional>

using namespace UserInterface::Dialog;
using LobbyTheme::Tokens;

namespace
{
    constexpr int kListGap = 5; // between the list view's strips
    constexpr int kStripWidth = 480; // narrower, they're slim
    constexpr int kScrollBarWidth = 8;
    // Narrower than this, the footer's buttons show only their icons.
    constexpr int kNarrowWidth = 620;
    // The least the page is shown of.
    constexpr int kLeastWidth = 420;
    constexpr int kLeastHeight = 96;
    // A card's least width, and what's beside the row of them.
    constexpr int kLeastCard = 116;
    constexpr int kCardMargins = 16;
    // Shorter than this, a wide card is a tight one.
    constexpr int kWideHeight = 170;
    // The room's chat, until the player drags its divider: this wide beside
    // the seats, this tall above or below them.
    constexpr int kChatWidth = 300;
    constexpr int kChatHeight = 190;
}

// ── RoomSummary ──────────────────────────────────────────────────────

namespace
{
    constexpr int kSummaryIcon = 11;
    constexpr int kSummaryIconGap = 5;

    QFont summaryFont(bool lead)
    {
        return LobbyTheme::uiFont(11, lead ? QFont::DemiBold : QFont::Normal);
    }
}

RoomSummary::RoomSummary(QWidget* parent)
    : QAbstractButton(parent)
{
    setObjectName("RoomSummary");
    setCursor(Qt::PointingHandCursor);
    setAttribute(Qt::WA_Hover);
    // The settings button beside it is the one the keyboard reaches.
    setFocusPolicy(Qt::NoFocus);
    setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
}

void RoomSummary::setSummary(const QString& lead, const QStringList& items)
{
    if (lead == m_lead && items == m_items)
        return;
    m_lead = lead;
    m_items = items;
    setAccessibleDescription(summaryText());
    updateGeometry();
    update();
}

QString RoomSummary::restText() const
{
    const QString separator = QStringLiteral(" · ");
    if (m_items.isEmpty())
        return QString();
    return (m_lead.isEmpty() ? QString() : separator) + m_items.join(separator);
}

QString RoomSummary::summaryText() const
{
    return m_lead + restText();
}

QSize RoomSummary::sizeHint() const
{
    const int text = QFontMetrics(summaryFont(true)).horizontalAdvance(m_lead) +
                     QFontMetrics(summaryFont(false)).horizontalAdvance(restText());
    return QSize(kSummaryIcon + kSummaryIconGap + text + 1, QFontMetrics(summaryFont(false)).height());
}

QSize RoomSummary::minimumSizeHint() const
{
    return QSize(kSummaryIcon + kSummaryIconGap + 12, sizeHint().height());
}

bool RoomSummary::isElided() const
{
    return sizeHint().width() > width();
}

void RoomSummary::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    const Tokens& t = LobbyTheme::tokens();
    const bool hover = isEnabled() && underMouse();
    painter.drawPixmap(0, (height() - kSummaryIcon) / 2,
                       LobbyTheme::icon(QStringLiteral("header-sliders"), hover ? t.ink2 : t.muted, kSummaryIcon,
                                        devicePixelRatioF()));
    QRect area = rect().adjusted(kSummaryIcon + kSummaryIconGap, 0, 0, 0);
    if (!m_lead.isEmpty())
    {
        const QFont font = summaryFont(true);
        const QFontMetrics fm(font);
        const QString lead = fm.elidedText(m_lead, Qt::ElideRight, area.width());
        painter.setFont(font);
        painter.setPen(hover ? t.ink : t.ink2);
        painter.drawText(area, Qt::AlignLeft | Qt::AlignVCenter, lead);
        area.setLeft(area.left() + fm.horizontalAdvance(lead));
    }
    const QString rest = restText();
    if (rest.isEmpty() || area.width() <= 0)
        return;
    const QFont font = summaryFont(false);
    painter.setFont(font);
    painter.setPen(hover ? t.ink2 : t.muted);
    painter.drawText(area, Qt::AlignLeft | Qt::AlignVCenter,
                     QFontMetrics(font).elidedText(rest, Qt::ElideRight, area.width()));
}

RoomWindow::RoomWindow(QWidget* parent)
    : QWidget(parent)
{
    setObjectName("RoomPage");
    auto* outer = new QVBoxLayout(this);
    m_card = new LobbyCard(this);
    outer->addWidget(m_card);
    m_root = new QVBoxLayout(m_card);
    m_root->setSpacing(0);

    m_header = new PanelHeader(m_card, "RoomPageHeader");
    auto* title = new QHBoxLayout(m_header);
    title->setContentsMargins(12, 0, kHeaderIconInset, 0);
    title->setSpacing(kHeaderIconGap);
    m_titleLeft = new QHBoxLayout;
    m_titleLeft->setSpacing(10);
    title->addLayout(m_titleLeft, 1);
    title->addSpacing(6);
    m_titleRight = new QHBoxLayout;
    m_titleRight->setSpacing(kHeaderIconGap);
    title->addLayout(m_titleRight);

    auto* rule = new QFrame(m_header);
    rule->setObjectName("BrandSeparator");
    rule->setFixedSize(1, 22);
    title->addSpacing(4);
    title->addWidget(rule);
    title->addSpacing(4);

    // Over the room lists or a panel of its own: its icon is where it is now
    // (setApart), its menu the dialog's.
    m_place = new IconButton(QStringLiteral("window-maximize"), kHeaderIconSide, m_header);
    m_place->setObjectName("RoomPlaceButton");
    m_place->setToolTip(tr("Move room"));
    m_place->setAccessibleName(m_place->toolTip());
    title->addWidget(m_place);

    m_minimize = new IconButton(QStringLiteral("subtract-line"), kHeaderIconSide, m_header);
    m_minimize->setObjectName("RoomMinimizeButton");
    m_minimize->setToolTip(tr("Back to lobby"));
    m_minimize->setAccessibleName(m_minimize->toolTip());
    connect(m_minimize, &QToolButton::clicked, this, &RoomWindow::backToLobbyRequested);
    title->addWidget(m_minimize);

    m_popOut = new IconButton(QStringLiteral("external-link-line"), kHeaderIconSide, m_header);
    m_popOut->setObjectName("RoomPopOutButton");
    connect(m_popOut, &QToolButton::clicked, this, [this]() { emit popOutRequested(!m_poppedOut); });
    title->addWidget(m_popOut);

    m_close = new IconButton(QStringLiteral("close-line"), kHeaderIconSide, m_header);
    m_close->setObjectName("RoomCloseButton");
    title->addWidget(m_close);

    m_root->addWidget(m_header);

    // The body, and the room's chat on a side of it once it has one, with a
    // 1 px rule between them (as docked panels have).
    m_bodySplit = new PanelSplitter(Qt::Vertical, m_card);
    m_bodySplit->setObjectName("RoomChatSplitter");
    m_bodySplit->setChildrenCollapsible(false);
    m_bodySplit->setDocked(true, 0);
    m_bodySplit->installEventFilter(this);
    m_root->addWidget(m_bodySplit, 1);
    connect(m_bodySplit, &QSplitter::splitterMoved, this, [this]() {
        if (!m_chat || m_bodySplit->indexOf(m_chat) < 0)
            return;
        const int size = m_bodySplit->sizes().value(m_bodySplit->indexOf(m_chat));
        if (size <= 0)
            return;
        (chatAcross() ? m_chatWidth : m_chatHeight) = size;
        emit chatExtentChanged();
    });

    setPoppedOut(false);
}

void RoomWindow::setChat(QWidget* chat, Qt::Edge side)
{
    if (chat == m_chat && side == m_chatSide && (!chat || m_bodySplit->indexOf(chat) >= 0))
        return;
    // One taken away has its new place already (PanelLayout reparents it
    // before this), or is on its way out.
    m_chat = chat;
    m_chatSide = side;
    if (chat)
    {
        m_bodySplit->setOrientation(chatAcross() ? Qt::Horizontal : Qt::Vertical);
        if (m_bodySplit->indexOf(chat) < 0)
            m_bodySplit->addWidget(chat);
        // Whichever comes first goes first; the other follows.
        const bool before = side == Qt::LeftEdge || side == Qt::TopEdge;
        if (m_scroll)
            m_bodySplit->insertWidget(0, before ? chat : m_scroll);
        for (int i = 0; i < m_bodySplit->count(); ++i)
        {
            m_bodySplit->setCollapsible(i, false);
            m_bodySplit->setStretchFactor(i, m_bodySplit->widget(i) == chat ? 0 : 1);
        }
        applyChatExtent();
    }
    placeScrollBar();
}

QWidget* RoomWindow::chatArea() const
{
    return m_bodySplit;
}

QSize RoomWindow::chatExtent() const
{
    return QSize(m_chatWidth, m_chatHeight);
}

void RoomWindow::setChatExtent(const QSize& extent)
{
    m_chatWidth = std::max(0, extent.width());
    m_chatHeight = std::max(0, extent.height());
    applyChatExtent();
}

int RoomWindow::chatBeside() const
{
    if (!m_chat || !chatAcross())
        return 0;
    return (m_chatWidth > 0 ? m_chatWidth : kChatWidth) + m_bodySplit->handleWidth();
}

int RoomWindow::chatAbove() const
{
    if (!m_chat || chatAcross())
        return 0;
    return std::max(m_chatHeight > 0 ? m_chatHeight : kChatHeight, m_chat->minimumSizeHint().height()) +
           m_bodySplit->handleWidth();
}

void RoomWindow::applyChatExtent()
{
    if (!m_chat || !m_scroll || m_bodySplit->count() < 2 || m_bodySplit->indexOf(m_chat) < 0)
        return;
    const bool across = chatAcross();
    const int total = (across ? m_bodySplit->width() : m_bodySplit->height()) - m_bodySplit->handleWidth();
    if (total <= 0)
        return;
    // As much as it asks for, as long as the body keeps what it needs.
    const int want = across ? (m_chatWidth > 0 ? m_chatWidth : kChatWidth) : (m_chatHeight > 0 ? m_chatHeight : kChatHeight);
    const QSize chatLeast = m_chat->minimumSizeHint().expandedTo(m_chat->minimumSize());
    const QSize bodyLeast = m_scroll->minimumSizeHint().expandedTo(m_scroll->minimumSize());
    const int least = across ? chatLeast.width() : chatLeast.height();
    const int room = total - (across ? bodyLeast.width() : bodyLeast.height());
    const int chat = std::max(least, std::min(want, room));
    // A chat on its way out can still be in there, hidden.
    QList<int> sizes;
    for (int i = 0; i < m_bodySplit->count(); ++i)
    {
        QWidget* widget = m_bodySplit->widget(i);
        sizes << (widget == m_chat ? chat : widget == m_scroll ? std::max(1, total - chat) : 0);
    }
    if (m_bodySplit->sizes() != sizes)
        m_bodySplit->setSizes(sizes);
}

void RoomWindow::setApart(bool apart)
{
    m_apart = apart;
    // A panel of its own is always up: there's no lobby to go back to.
    m_minimize->setVisible(!m_poppedOut && !apart);
    m_place->setIconName(apart ? QStringLiteral("panels-cards") : QStringLiteral("window-maximize"));
}

void RoomWindow::setPoppedOut(bool poppedOut)
{
    m_poppedOut = poppedOut;
    updatePageMargins();
    m_minimize->setVisible(!poppedOut && !m_apart);
    // Out of the lobby, it goes back with its own button to where it was.
    m_place->setVisible(!poppedOut);
    m_popOut->setIconName(poppedOut ? QStringLiteral("arrow-go-back-line") : QStringLiteral("external-link-line"));
    const QString tip = poppedOut ? tr("Put room back in the lobby window") : tr("Pop out room");
    m_popOut->setToolTip(tip);
    m_popOut->setAccessibleName(poppedOut ? tr("Put room back") : tr("Pop out room"));
}

void RoomWindow::setBody(QWidget* body, QWidget* seatRow, QWidget* footer, QWidget* actions)
{
    m_seatRow = seatRow;
    m_scroll = new QScrollArea(m_bodySplit);
    m_scroll->setObjectName("RoomPageScroll");
    m_scroll->setFrameShape(QFrame::NoFrame);
    m_scroll->setWidgetResizable(true);
    m_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_scroll->setMinimumSize(kLeastWidth, kLeastHeight);
    m_scroll->setWidget(body);
    body->setAutoFillBackground(false);
    m_scroll->viewport()->setAutoFillBackground(false);
    m_bodySplit->insertWidget(0, m_scroll);
    m_bodySplit->setStretchFactor(m_bodySplit->indexOf(m_scroll), 1);
    m_bodySplit->setCollapsible(m_bodySplit->indexOf(m_scroll), false);
    // In list view the seats can shrink to one slim player before the rest
    // of the page needs to scroll.
    m_listScroll = new QScrollArea(body);
    m_listScroll->setObjectName("RoomSeatScroll");
    m_listScroll->setFrameShape(QFrame::NoFrame);
    m_listScroll->setWidgetResizable(true);
    m_listScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_listScroll->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
    m_listScroll->setMinimumHeight(PortCard::stripHeight(PortCard::Mode::Slim));
    m_listScroll->viewport()->setAutoFillBackground(false);
    m_listScroll->installEventFilter(this);
    m_listScroll->hide();
    // Under the seats and the chat, wherever the chat is, and above the
    // action bar: it never scrolls away with the seats.
    m_footer = footer;
    m_root->addWidget(footer);
    m_root->addWidget(actions);

    m_scrollBar = new QScrollBar(Qt::Vertical, m_card);
    m_scrollBar->hide();
    QScrollBar* page = m_scroll->verticalScrollBar();
    connect(page, &QScrollBar::rangeChanged, this, &RoomWindow::placeScrollBar);
    connect(page, &QScrollBar::valueChanged, m_scrollBar, &QScrollBar::setValue);
    connect(m_scrollBar, &QScrollBar::valueChanged, page, &QScrollBar::setValue);
    m_scroll->installEventFilter(this);
    // The room there is, what else is on the page, and how many seats share it.
    m_scroll->viewport()->installEventFilter(this);
    body->installEventFilter(this);
    m_seatRow->installEventFilter(this);
    m_cardGap = m_seatRow->layout()->spacing();
}

void RoomWindow::setListMode(bool list)
{
    if (list == m_list)
        return;
    m_list = list;
    m_scroll->setMinimumHeight(list ? m_listScroll->minimumHeight() : kLeastHeight);
    auto* row = static_cast<QBoxLayout*>(m_seatRow->layout());
    row->setDirection(list ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight);
    row->setSpacing(list ? kListGap : m_cardGap);
    // Keep the cards directly in the page layout in card view. Only the
    // vertical list needs its own viewport.
    QLayout* page = m_scroll->widget()->layout();
    if (list)
    {
        row->addStretch(1);
        delete page->replaceWidget(m_seatRow, m_listScroll);
        m_listScroll->setWidget(m_seatRow);
        m_seatRow->setAutoFillBackground(false);
        m_listScroll->show();
        m_scroll->verticalScrollBar()->setValue(0);
    }
    else
    {
        m_listScroll->hide();
        m_listScroll->takeWidget();
        delete page->replaceWidget(m_listScroll, m_seatRow);
        delete row->takeAt(row->count() - 1);
        m_seatRow->show();
    }
    fitSeats();
}

void RoomWindow::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    // The footer under the seats and the chat goes by the room's whole width.
    setLayoutWidth(width());
}

void RoomWindow::setLayoutWidth(int width)
{
    const bool narrow = width < kNarrowWidth;
    if (narrow == m_narrow)
        return;
    m_narrow = narrow;
    emit widthClassChanged();
}

void RoomWindow::placeScrollBar()
{
    if (!m_scroll || !m_scrollBar)
        return;
    const QScrollBar* page = m_scroll->verticalScrollBar();
    m_scrollBar->setPageStep(page->pageStep());
    m_scrollBar->setSingleStep(page->singleStep());
    m_scrollBar->setRange(page->minimum(), page->maximum());
    m_scrollBar->setValue(page->value());
    // Over the body's right edge, wherever the chat puts the body.
    const QRect area(m_scroll->mapTo(m_card, QPoint(0, 0)), m_scroll->size());
    m_scrollBar->setGeometry(area.right() + 1 - kScrollBarWidth, area.top(), kScrollBarWidth, area.height());
    m_scrollBar->setVisible(page->maximum() > page->minimum());
    m_scrollBar->raise();
}

bool RoomWindow::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == m_bodySplit)
    {
        // The chat keeps its width or height; the body has the rest.
        if (event->type() == QEvent::Resize)
            applyChatExtent();
        if (event->type() == QEvent::Resize || event->type() == QEvent::Move)
            placeScrollBar();
        return QWidget::eventFilter(watched, event);
    }
    if (watched == m_scroll)
    {
        if (event->type() == QEvent::Resize || event->type() == QEvent::Move)
            placeScrollBar();
        return QWidget::eventFilter(watched, event);
    }
    // Once the layouts have settled: halfway, the page and the row disagree on
    // how tall the row is.
    if (!m_fitQueued && (event->type() == QEvent::Resize || event->type() == QEvent::LayoutRequest))
    {
        m_fitQueued = true;
        QTimer::singleShot(0, this, [this]() {
            m_fitQueued = false;
            fitSeats();
        });
    }
    return QWidget::eventFilter(watched, event);
}

// The seats go wide once they're wider than tall. Not by the size they are now:
// on a page too tall for the window that depends on the layout they're in, so
// they could never switch back. By the size they'd have with no scrolling. The
// list view's strips go slim by that height too, once they don't all fit.
void RoomWindow::fitSeats()
{
    const QList<PortCard*> cards = m_seatRow->findChildren<PortCard*>(Qt::FindDirectChildrenOnly);
    const int shown = int(std::count_if(cards.begin(), cards.end(), [](PortCard* card) { return !card->isHidden(); }));
    if (shown == 0)
        return;
    const QWidget* page = m_scroll->widget();
    const QSize view = m_scroll->maximumViewportSize();

    const int wrapped = page->heightForWidth(view.width());
    const int pageHeight = wrapped >= 0 ? wrapped : page->sizeHint().height();
    const int height = m_list ? m_listScroll->height()
                              : view.height() - (pageHeight - m_seatRow->sizeHint().height());

    const int gap = m_seatRow->layout()->spacing();
    const int least = m_list ? kLeastWidth : std::max(kLeastWidth, shown * (kLeastCard + gap) - gap + kCardMargins);
    if (least != m_scroll->minimumWidth())
    {
        m_scroll->setMinimumWidth(least);
        // The window can grow for it in the middle of laying the page out,
        // which leaves the title at the width it had.
        QTimer::singleShot(0, m_root, [this]() {
            m_root->activate();
            m_root->invalidate();
        });
    }
    if (m_list)
    {
        int tools = 0;
        for (PortCard* card : cards)
        {
            card->setMode(seatMode(view.width(), height, shown));
            if (!card->isHidden())
                tools = std::max(tools, card->toolsWidth());
        }
        for (PortCard* card : cards)
            card->reserveTools(tools);
        return;
    }

    for (PortCard* card : cards)
        card->setMode(seatMode(view.width(), height, shown));
}

PortCard::Mode RoomWindow::seatMode(int viewWidth, int height, int shown) const
{
    const int gap = m_seatRow->layout()->spacing();
    if (m_list)
    {
        const int needed = shown * (PortCard::stripHeight(PortCard::Mode::Strip) + gap) - gap;
        return needed <= height && viewWidth >= kStripWidth ? PortCard::Mode::Strip : PortCard::Mode::Slim;
    }
    const int width = (viewWidth - kCardMargins + gap) / shown - gap;
    if (width < PortCard::kTightWidth || width < height * 1.1)
        return PortCard::Mode::Tall;
    const int roomy = m_seatRow->findChild<PortCard*>(QString(), Qt::FindDirectChildrenOnly)->wideMinimumWidth();
    return width >= roomy && height >= kWideHeight ? PortCard::Mode::Wide : PortCard::Mode::Tight;
}

int RoomWindow::fitHeight(int width)
{
    setLayoutWidth(width);

    QList<PortCard*> cards = m_seatRow->findChildren<PortCard*>(Qt::FindDirectChildrenOnly);
    cards.removeIf([](PortCard* card) { return card->isHidden(); });
    const int shown = int(cards.size());
    if (shown == 0)
        return 0;

    // The page's height with the seats in each mode they can take. Nothing is
    // laid out for it: every size asked for has to be worked out afresh.
    const QMargins margins = layout()->contentsMargins() + m_root->contentsMargins();
    QWidget* page = m_scroll->widget();
    const auto refresh = [](QWidget* root) {
        // The layouts within it aren't told by the one they're in.
        const std::function<void(QLayout*)> invalidate = [&invalidate](QLayout* layout) {
            for (int i = 0; i < layout->count(); ++i)
            {
                if (QLayout* inner = layout->itemAt(i)->layout())
                    invalidate(inner);
            }
            layout->invalidate();
        };
        QList<QWidget*> widgets = root->findChildren<QWidget*>();
        widgets << root;
        for (QWidget* widget : std::as_const(widgets))
        {
            widget->ensurePolished();
            widget->updateGeometry();
            if (widget->layout() != nullptr)
                invalidate(widget->layout());
        }
    };

    // Around the part that scrolls: the title, the footer and the action bar
    // under it all, and the chat above or below it.
    if (m_footer)
        refresh(m_footer);
    const int across = width - margins.left() - margins.right();
    int around = margins.top() + margins.bottom() + chatAbove();
    for (int i = 0; i < m_root->count(); ++i)
    {
        QLayoutItem* item = m_root->itemAt(i);
        if (item->widget() == m_bodySplit || item->isEmpty())
            continue;
        around += item->hasHeightForWidth() ? item->heightForWidth(across) : item->sizeHint().height();
    }

    const int viewWidth = across - chatBeside();
    const int gap = m_seatRow->layout()->spacing();
    if (m_list)
    {
        // The viewport reserves one slim row. Snap to the smallest height
        // that shows the whole list without changing the cards to measure it.
        refresh(page);
        const int least = std::max(page->heightForWidth(viewWidth), page->minimumSizeHint().height());
        return around + least + (shown - 1) * (m_listScroll->minimumHeight() + gap);
    }
    const int cardWidth = (viewWidth - kCardMargins + gap) / shown - gap;
    struct Need
    {
        int page;   // to not scroll
        int beside; // of what's shown, for what isn't seats (as fitSeats has it)
    };
    QMap<PortCard::Mode, Need> needs;
    const QList modes{ PortCard::Mode::Tall, PortCard::Mode::Wide, PortCard::Mode::Tight };
    const PortCard::Mode before = cards.first()->mode();
    for (const PortCard::Mode mode : modes)
    {
        for (PortCard* card : std::as_const(cards))
        {
            card->setMode(mode);
            // Its name's layout goes by its width, which it has only on screen.
            if (!card->isVisible())
            {
                QResizeEvent resized(QSize(cardWidth, card->height()), card->size());
                card->resize(resized.size());
                QCoreApplication::sendEvent(card, &resized);
            }
        }
        refresh(page);
        const int wrapped = page->heightForWidth(viewWidth);
        const int least = page->minimumSizeHint().height();
        needs[mode] = { std::max(wrapped, least),
                        (wrapped >= 0 ? wrapped : page->sizeHint().height()) - m_seatRow->sizeHint().height() };
    }
    for (PortCard* card : std::as_const(cards))
        card->setMode(before);
    refresh(page);

    int tallest = kLeastHeight;
    for (const Need& need : std::as_const(needs))
        tallest = std::max(tallest, need.page);
    for (int height = kLeastHeight; height <= tallest; ++height)
    {
        // In the mode the seats would be in at this height. One that doesn't
        // hold to it is one the seats wouldn't stay in.
        for (const PortCard::Mode mode : modes)
        {
            if (needs[mode].page <= height && seatMode(viewWidth, height - needs[mode].beside, shown) == mode)
                return around + height;
        }
    }
    return 0;
}

void RoomWindow::setDocked(bool docked)
{
    if (docked == m_docked)
        return;
    m_docked = docked;
    m_card->setDocked(docked);
    updatePageMargins();
    update();
}

void RoomWindow::updatePageMargins()
{
    // In the lobby, PanelLayout supplies the same outer gutters as Players and Chat.
    const int margin = !m_poppedOut || m_docked ? 0 : 8;
    layout()->setContentsMargins(margin, margin, margin, margin);
    const int border = m_docked ? 0 : 1;
    m_root->setContentsMargins(border, 0, border, border);
}

void RoomWindow::paintEvent(QPaintEvent*)
{
    if (m_poppedOut && !m_docked)
        QPainter(this).fillRect(rect(), LobbyTheme::tokens().bg);
}

// ── RoomPopout ───────────────────────────────────────────────────────

RoomPopout::RoomPopout(QWidget* parent)
    : QWidget(parent, Qt::Window)
{
    setObjectName("RoomPopout");
    setWindowIcon(QIcon(":Resource/RMG.png"));
    // It never keeps the app running once its other windows are closed.
    setAttribute(Qt::WA_QuitOnClose, false);
    m_layout = new QVBoxLayout(this);
    m_layout->setContentsMargins(0, 0, 0, 0);
    m_layout->setSpacing(0);
}

void RoomPopout::setRoom(RoomWindow* room)
{
    room->setParent(this);
    m_layout->addWidget(room);
    room->show();
}

void RoomPopout::closeEvent(QCloseEvent* event)
{
    // The room isn't closed by this, only put back; leaving it is Leave Room's.
    event->ignore();
    emit dockRequested();
}

// ── DropPanel ────────────────────────────────────────────────────────

DropPanel::DropPanel(QWidget* parent)
    : QFrame(parent)
{
    setObjectName("DropPanel");
    // Inside the rounded border; the body has its own margins.
    auto* frame = new QVBoxLayout(this);
    frame->setContentsMargins(1, 5, 1, 5);
    frame->setSpacing(0);
    m_scroll = new QScrollArea(this);
    m_scroll->setObjectName("DropPanelScroll");
    m_scroll->setFrameShape(QFrame::NoFrame);
    m_scroll->setWidgetResizable(true);
    m_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_scroll->viewport()->setAutoFillBackground(false);
    m_body = new QWidget(m_scroll);
    m_body->setObjectName("DropPanelBody");
    m_body->setAutoFillBackground(false);
    m_scroll->setWidget(m_body);
    frame->addWidget(m_scroll);
    // What it holds can change while it's open: it fits it again.
    m_body->installEventFilter(this);
    setVisible(false);
}

void DropPanel::addTrigger(QWidget* trigger)
{
    m_triggers.append(trigger);
}

bool DropPanel::isTrigger(QWidget* widget) const
{
    if (m_anchor && (widget == m_anchor || m_anchor->isAncestorOf(widget)))
        return true;
    return std::any_of(m_triggers.begin(), m_triggers.end(), [widget](const QPointer<QWidget>& trigger) {
        return trigger && (widget == trigger || trigger->isAncestorOf(widget));
    });
}

void DropPanel::toggleBelow(QWidget* anchor)
{
    if (isVisible())
    {
        hide();
        return;
    }
    m_anchor = anchor;
    const bool fromKeys = anchor->hasFocus();
    place();
    raise();
    show();
    // Opened from the keyboard: on to its first control.
    if (fromKeys)
    {
        for (QWidget* next = m_body->nextInFocusChain(); next && next != m_body; next = next->nextInFocusChain())
        {
            if (!m_body->isAncestorOf(next))
                break;
            if ((next->focusPolicy() & Qt::TabFocus) && next->isVisibleTo(m_body) && next->isEnabled())
            {
                next->setFocus(Qt::TabFocusReason);
                break;
            }
        }
    }
    emit opened();
}

void DropPanel::place()
{
    QWidget* host = parentWidget();
    if (!host || !m_anchor || m_placing)
        return;
    m_placing = true;
    // Sized before it's first shown, the stylesheet hasn't reached its labels
    // yet and the wrapped ones measure too tall.
    ensurePolished();
    const QList<QWidget*> inside = m_body->findChildren<QWidget*>();
    for (QWidget* widget : inside)
        widget->ensurePolished();
    if (m_body->layout())
        m_body->layout()->activate();
    const QMargins frame = layout()->contentsMargins();
    const int bodyWidth = width() - frame.left() - frame.right();
    const int wrapped = m_body->heightForWidth(bodyWidth);
    const int want = (wrapped >= 0 ? wrapped : m_body->sizeHint().height()) + frame.top() + frame.bottom();
    // Down to the parent's foot; past that, it scrolls.
    const QPoint corner = m_anchor->mapTo(host, QPoint(m_anchor->width(), m_anchor->height() + 4));
    const int room = std::max(80, host->height() - corner.y() - 4);
    resize(width(), std::min(want, room));
    const int x = std::clamp(corner.x() - width(), 4, std::max(4, host->width() - width() - 4));
    const int y = std::clamp(corner.y(), 4, std::max(4, host->height() - height() - 4));
    move(x, y);
    m_placing = false;
}

void DropPanel::showEvent(QShowEvent* event)
{
    QFrame::showEvent(event);
    qApp->installEventFilter(this);
}

void DropPanel::hideEvent(QHideEvent* event)
{
    qApp->removeEventFilter(this);
    // The keyboard goes back to where it came from.
    QWidget* focus = QApplication::focusWidget();
    if (focus && isAncestorOf(focus) && m_anchor && m_anchor->focusPolicy() != Qt::NoFocus)
        m_anchor->setFocus(Qt::OtherFocusReason);
    QFrame::hideEvent(event);
}

bool DropPanel::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == m_body)
    {
        if (event->type() == QEvent::LayoutRequest && isVisible() && !m_placing)
            QTimer::singleShot(0, this, [this]() { place(); });
        return false;
    }
    if (event->type() == QEvent::Resize && watched == parentWidget() && isVisible())
    {
        place();
        return false;
    }
    if (event->type() == QEvent::KeyPress && static_cast<QKeyEvent*>(event)->key() == Qt::Key_Escape)
    {
        // A dialog or a list its controls opened takes its own Escape.
        auto* target = qobject_cast<QWidget*>(watched);
        if (QApplication::activePopupWidget() || (target && target->window() != window()))
            return false;
        hide();
        return true;
    }
    if (event->type() != QEvent::MouseButtonPress)
        return false;
    auto* target = qobject_cast<QWidget*>(watched);
    if (target == nullptr)
        return false;
    // The panel's own popups (a combo box's list) count as inside it, and so
    // do the dialogs its controls open (Customize..., a warning).
    QWidget* top = target->window();
    if (top != window() && ((top->windowFlags() & Qt::Popup) == Qt::Popup || top->isModal()))
        return false;
    if (target == this || isAncestorOf(target))
        return false;
    // The buttons that open it close it themselves.
    if (isTrigger(target))
        return false;
    hide();
    return false;
}

void DropPanel::mousePressEvent(QMouseEvent* event)
{
    event->accept();
}

void DropPanel::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const Tokens& t = LobbyTheme::tokens();
    QPainterPath shape;
    shape.addRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 9, 9);
    painter.fillPath(shape, t.panel2);
    painter.setPen(QPen(t.line2, 1.0));
    painter.drawPath(shape);
}

#endif // NETPLAY
