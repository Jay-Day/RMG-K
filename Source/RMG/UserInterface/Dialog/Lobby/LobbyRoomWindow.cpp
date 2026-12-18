#ifdef NETPLAY

#include "LobbyRoomWindow.hpp"
#include "LobbyTheme.hpp"
#include "LobbyWidgets.hpp"

#include <QApplication>
#include <QCloseEvent>
#include <QHBoxLayout>
#include <QHelpEvent>
#include <QIcon>
#include <QKeyEvent>
#include <QMap>
#include <QScrollArea>
#include <QScrollBar>
#include <QStyle>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QTimer>
#include <QToolTip>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <functional>

using namespace UserInterface::Dialog;
using LobbyTheme::Tokens;

namespace
{
    constexpr int kListGap = 5; // between the list view's strips
    constexpr int kStripWidth = 480; // narrower, they're slim
    constexpr int kScrollBarWidth = 8;
    // Narrower than this, the body's columns go one under the other.
    constexpr int kNarrowWidth = 620;
    constexpr int kWideWidth = 850;
    // The least the page is shown of.
    constexpr int kLeastWidth = 420;
    constexpr int kLeastHeight = 96;
    // A card's least width, and what's beside the row of them.
    constexpr int kLeastCard = 116;
    constexpr int kCardMargins = 16;
    // Shorter than this, a wide card is a tight one.
    constexpr int kWideHeight = 170;
}

RoomToggle::RoomToggle(const QString& title, const QString& icon, const QString& shortTitle, QWidget* parent)
    : ToggleSwitch(title, parent), m_icon(icon), m_shortTitle(shortTitle)
{
    setAccessibleName(title);
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
}

void RoomToggle::setDisplay(Display display)
{
    if (m_display == display)
        return;
    m_display = display;
    updateGeometry();
    update();
}

QSize RoomToggle::sizeHint() const
{
    if (m_display == Display::Switch)
        return ToggleSwitch::sizeHint();
    if (m_display == Display::Icon)
        return QSize(30, 30);
    const QFontMetrics fm(LobbyTheme::uiFont(12, QFont::DemiBold));
    return QSize(18 + (m_icon.isEmpty() ? 0 : 21) + fm.horizontalAdvance(m_shortTitle), 30);
}

bool RoomToggle::event(QEvent* event)
{
    if (event->type() == QEvent::ToolTip && m_display != Display::Switch)
    {
        QString tip = text();
        if (!toolTip().isEmpty())
            tip += QLatin1Char('\n') + toolTip();
        QToolTip::showText(static_cast<QHelpEvent*>(event)->globalPos(), tip, this);
        return true;
    }
    return ToggleSwitch::event(event);
}

void RoomToggle::paintEvent(QPaintEvent* event)
{
    if (m_display == Display::Switch)
    {
        ToggleSwitch::paintEvent(event);
        return;
    }
    const Tokens& t = LobbyTheme::tokens();
    const bool hover = isEnabled() && underMouse();
    const bool on = isChecked();
    const bool label = m_display == Display::Label;
    const QColor ink = on ? t.accentInk : hover ? t.ink : t.muted;
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.setOpacity(isEnabled() ? 1 : 0.55);
    const QRectF box = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    p.setPen(QPen(on ? t.accent : hover ? t.muted : t.line2, 1));
    p.setBrush(on ? (hover ? LobbyTheme::mix(t.accent, t.accentTint, 0.15) : t.accentTint)
                  : (hover ? t.raise : t.well));
    p.drawRoundedRect(box, 7, 7);
    if (hasFocus() && window()->testAttribute(Qt::WA_KeyboardFocusChange))
    {
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(ink, 1, Qt::DotLine));
        p.drawRoundedRect(box.adjusted(3, 3, -3, -3), 4, 4);
    }
    if (isDown())
        p.translate(0, 1);
    if (!m_icon.isEmpty())
    {
        const int side = label ? 16 : 18;
        p.drawPixmap(label ? 9 : (width() - side) / 2, (height() - side) / 2,
                     LobbyTheme::icon(m_icon, ink, side, devicePixelRatioF()));
    }
    if (label)
    {
        p.setFont(LobbyTheme::uiFont(12, QFont::DemiBold));
        p.setPen(ink);
        p.drawText(rect().adjusted(m_icon.isEmpty() ? 0 : 21, 0, 0, 0), Qt::AlignCenter, m_shortTitle);
    }
    // A second cue for the checked state, independent of the color scheme.
    if (on)
    {
        p.setPen(Qt::NoPen);
        p.setBrush(ink);
        p.drawRoundedRect(QRectF(width() / 2.0 - 5, height() - 4, 10, 2), 1, 1);
    }
}

RoomDelayPicker::RoomDelayPicker(QWidget* parent) : QSlider(Qt::Horizontal, parent)
{
    setObjectName("RoomDelayPicker");
    setRange(0, 9);
    setPageStep(1);
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true);
    setCursor(Qt::PointingHandCursor);
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    connect(this, &QSlider::valueChanged, this, [this](int frames) {
        if (!isSliderDown())
            emit picked(frames); // keyboard
    });
}

void RoomDelayPicker::setKeys(bool keys)
{
    m_keys = keys;
    updateGeometry();
    update();
}

QSize RoomDelayPicker::sizeHint() const
{
    return QSize(m_keys ? 300 : 226, 30);
}

QSize RoomDelayPicker::minimumSizeHint() const
{
    return QSize(m_keys ? 220 : 122, 30);
}

namespace
{
    constexpr int kTrackInset = 9;
    constexpr int kReadout = 44;
}

int RoomDelayPicker::frameAt(int x) const
{
    if (m_keys)
        return std::clamp(10 * x / width(), 0, 9);
    const int span = std::max(1, width() - kReadout - 2 * kTrackInset);
    return QStyle::sliderValueFromPosition(0, 9, x - kTrackInset, span);
}

void RoomDelayPicker::mousePressEvent(QMouseEvent* event)
{
    if (event->button() != Qt::LeftButton || (!m_keys && event->position().x() >= width() - kReadout))
    {
        event->ignore();
        return;
    }
    setSliderDown(true);
    setValue(frameAt(event->pos().x()));
}

void RoomDelayPicker::mouseMoveEvent(QMouseEvent* event)
{
    m_hover = frameAt(event->pos().x());
    if (isSliderDown())
        setValue(m_hover);
    update();
}

void RoomDelayPicker::mouseReleaseEvent(QMouseEvent* event)
{
    if (event->button() != Qt::LeftButton || !isSliderDown())
        return;
    setValue(frameAt(event->pos().x()));
    setSliderDown(false);
    // Even the currently suggested frame is a valid explicit manual pick.
    emit picked(value());
}

void RoomDelayPicker::wheelEvent(QWheelEvent* event)
{
    // Scrolling the room past this control should leave the player's delay alone.
    if (hasFocus())
        QSlider::wheelEvent(event);
    else
        event->ignore();
}

void RoomDelayPicker::leaveEvent(QEvent* event)
{
    m_hover = -1;
    update();
    QSlider::leaveEvent(event);
}

void RoomDelayPicker::paintEvent(QPaintEvent*)
{
    const Tokens& t = LobbyTheme::tokens();
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.setOpacity(isEnabled() ? 1 : 0.5);
    if (m_keys)
    {
        p.setFont(LobbyTheme::uiFont(13, QFont::DemiBold));
        for (int i = 0; i <= 9; ++i)
        {
            const int left = i * width() / 10;
            const QRectF key(left + 1.5, 0.5, (i + 1) * width() / 10 - left - 3, height() - 1);
            const bool selected = i == value();
            p.setPen(QPen(selected ? t.accent : i == m_hover ? t.muted : t.line2, 1));
            p.setBrush(selected ? t.primaryFill : i == m_hover ? t.raise : t.well);
            p.drawRoundedRect(key, 6, 6);
            p.setPen(selected ? t.onAccent : t.ink2);
            p.drawText(key, Qt::AlignCenter, QString::number(i));
        }
    }
    else
    {
        const int y = height() / 2;
        const int span = width() - kReadout - 2 * kTrackInset;
        const int x = kTrackInset + QStyle::sliderPositionFromValue(0, 9, value(), span);
        p.setPen(QPen(t.line2, 4, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(kTrackInset, y, kTrackInset + span, y);
        p.setPen(QPen(t.accent, 4, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(kTrackInset, y, x, y);
        p.setPen(Qt::NoPen);
        for (int i = 0; i <= 9; ++i)
        {
            const QPoint tick(kTrackInset + QStyle::sliderPositionFromValue(0, 9, i, span), y);
            p.setBrush(i <= value() ? t.onAccent : t.muted);
            p.drawEllipse(tick, 1, 1);
        }
        p.setBrush(t.well);
        p.setPen(QPen(t.accent, isSliderDown() || underMouse() ? 3 : 2));
        p.drawEllipse(QPoint(x, y), 7, 7);
        p.setPen(t.ink);
        p.setFont(LobbyTheme::pixelFont(16));
        p.drawText(QRect(width() - kReadout, 0, kReadout, height()), Qt::AlignCenter, QString::number(value()) + "F");
    }
    if (hasFocus() && window()->testAttribute(Qt::WA_KeyboardFocusChange))
    {
        p.setPen(QPen(t.ink, 1, Qt::DotLine));
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(rect().adjusted(1, 1, -2, -2), 6, 6);
    }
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

    setPoppedOut(false);
}

void RoomWindow::setPoppedOut(bool poppedOut)
{
    m_poppedOut = poppedOut;
    updatePageMargins();
    m_minimize->setVisible(!poppedOut);
    m_popOut->setIconName(poppedOut ? QStringLiteral("arrow-go-back-line") : QStringLiteral("external-link-line"));
    const QString tip = poppedOut ? tr("Put room back in the lobby window") : tr("Pop out room");
    m_popOut->setToolTip(tip);
    m_popOut->setAccessibleName(poppedOut ? tr("Put room back") : tr("Pop out room"));
}

void RoomWindow::setBody(QWidget* body, QWidget* seatRow, QWidget* actions)
{
    m_seatRow = seatRow;
    m_scroll = new QScrollArea(m_card);
    m_scroll->setObjectName("RoomPageScroll");
    m_scroll->setFrameShape(QFrame::NoFrame);
    m_scroll->setWidgetResizable(true);
    m_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_scroll->setMinimumSize(kLeastWidth, kLeastHeight);
    m_scroll->setWidget(body);
    body->setAutoFillBackground(false);
    m_scroll->viewport()->setAutoFillBackground(false);
    m_root->addWidget(m_scroll, 1);
    // In list view the seats can shrink to one slim player before settings
    // and the rest of the page need to scroll.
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
    m_actions = actions;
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

void RoomWindow::setActionsAtTop(bool atTop)
{
    if (atTop == m_actionsAtTop)
        return;
    m_actionsAtTop = atTop;
    m_root->removeWidget(m_actions);
    m_root->insertWidget(atTop ? 0 : -1, m_actions);
    updatePageMargins();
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
    setLayoutWidth(width());
}

void RoomWindow::setLayoutWidth(int width)
{
    const bool narrow = width < kNarrowWidth;
    const bool wide = width >= kWideWidth;
    if (narrow == m_narrow && wide == m_wide)
        return;
    m_narrow = narrow;
    m_wide = wide;
    emit widthClassChanged();
}

void RoomWindow::placeScrollBar()
{
    const QScrollBar* page = m_scroll->verticalScrollBar();
    m_scrollBar->setPageStep(page->pageStep());
    m_scrollBar->setSingleStep(page->singleStep());
    m_scrollBar->setRange(page->minimum(), page->maximum());
    m_scrollBar->setValue(page->value());
    const QRect area = m_scroll->geometry();
    m_scrollBar->setGeometry(area.right() + 1 - kScrollBarWidth, area.top(), kScrollBarWidth, area.height());
    m_scrollBar->setVisible(page->maximum() > page->minimum());
}

bool RoomWindow::eventFilter(QObject* watched, QEvent* event)
{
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

    // Around the part that scrolls.
    const QMargins margins = layout()->contentsMargins() + m_root->contentsMargins();
    int around = margins.top() + margins.bottom();
    for (int i = 0; i < m_root->count(); ++i)
    {
        QLayoutItem* item = m_root->itemAt(i);
        if (item->widget() != m_scroll && !item->isEmpty())
            around += item->sizeHint().height();
    }

    // The page's height with the seats in each mode they can take. Nothing is
    // laid out for it: every size asked for has to be worked out afresh.
    QWidget* page = m_scroll->widget();
    const int viewWidth = width - margins.left() - margins.right();
    const auto refresh = [page]() {
        // The layouts within it aren't told by the one they're in.
        const std::function<void(QLayout*)> invalidate = [&invalidate](QLayout* layout) {
            for (int i = 0; i < layout->count(); ++i)
            {
                if (QLayout* inner = layout->itemAt(i)->layout())
                    invalidate(inner);
            }
            layout->invalidate();
        };
        QList<QWidget*> widgets = page->findChildren<QWidget*>();
        widgets << page;
        for (QWidget* widget : std::as_const(widgets))
        {
            widget->ensurePolished();
            widget->updateGeometry();
            if (widget->layout() != nullptr)
                invalidate(widget->layout());
        }
    };
    const int gap = m_seatRow->layout()->spacing();
    if (m_list)
    {
        // The viewport reserves one slim row. Snap to the smallest height
        // that shows the whole list without changing the cards to measure it.
        refresh();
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
        refresh();
        const int wrapped = page->heightForWidth(viewWidth);
        const int least = page->minimumSizeHint().height();
        needs[mode] = { std::max(wrapped, least),
                        (wrapped >= 0 ? wrapped : page->sizeHint().height()) - m_seatRow->sizeHint().height() };
    }
    for (PortCard* card : std::as_const(cards))
        card->setMode(before);
    refresh();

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
    m_root->setContentsMargins(border, m_actionsAtTop ? border : 0, border, border);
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
    setVisible(false);
}

void DropPanel::toggleBelow(QWidget* anchor)
{
    if (isVisible())
    {
        hide();
        return;
    }
    m_anchor = anchor;
    // Sized before it's first shown, the stylesheet hasn't reached its labels
    // yet and the wrapped ones measure too tall.
    ensurePolished();
    if (layout())
        layout()->activate();
    adjustSize();
    QWidget* host = parentWidget();
    const QPoint corner = anchor->mapTo(host, QPoint(anchor->width(), anchor->height() + 4));
    const int x = std::clamp(corner.x() - width(), 4, std::max(4, host->width() - width() - 4));
    const int y = std::clamp(corner.y(), 4, std::max(4, host->height() - height() - 4));
    move(x, y);
    raise();
    show();
    emit opened();
}

void DropPanel::showEvent(QShowEvent* event)
{
    QFrame::showEvent(event);
    qApp->installEventFilter(this);
}

void DropPanel::hideEvent(QHideEvent* event)
{
    qApp->removeEventFilter(this);
    QFrame::hideEvent(event);
}

bool DropPanel::eventFilter(QObject* watched, QEvent* event)
{
    if (event->type() == QEvent::KeyPress && static_cast<QKeyEvent*>(event)->key() == Qt::Key_Escape)
    {
        hide();
        return true;
    }
    if (event->type() != QEvent::MouseButtonPress)
        return false;
    auto* target = qobject_cast<QWidget*>(watched);
    if (target == nullptr)
        return false;
    // The panel's own popups (a combo box's list) count as inside it.
    QWidget* top = target->window();
    if (top != window() && (top->windowFlags() & Qt::Popup) == Qt::Popup)
        return false;
    if (target == this || isAncestorOf(target))
        return false;
    // The button that opened it closes it itself.
    if (m_anchor && (target == m_anchor || m_anchor->isAncestorOf(target)))
        return false;
    hide();
    return false;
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
