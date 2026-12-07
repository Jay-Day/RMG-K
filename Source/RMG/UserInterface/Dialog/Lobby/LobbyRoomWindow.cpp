#ifdef NETPLAY

#include "LobbyRoomWindow.hpp"
#include "LobbyTheme.hpp"
#include "LobbyWidgets.hpp"

#include <QApplication>
#include <QCloseEvent>
#include <QHBoxLayout>
#include <QIcon>
#include <QKeyEvent>
#include <QScrollArea>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>

using namespace UserInterface::Dialog;
using LobbyTheme::Tokens;

namespace
{
    constexpr int kTitleHeight = 46;
    constexpr int kStripe = 3;
}

RoomWindow::RoomWindow(QWidget* parent)
    : QWidget(parent)
{
    setObjectName("RoomPage");
    m_root = new QVBoxLayout(this);
    m_root->setContentsMargins(0, 0, 0, 0);
    m_root->setSpacing(0);

    m_header = new QWidget(this);
    m_header->setObjectName("RoomPageHeader");
    m_header->setFixedHeight(kTitleHeight);
    auto* title = new QHBoxLayout(m_header);
    title->setContentsMargins(12, 0, 12, 0);
    title->setSpacing(10);
    m_titleLeft = new QHBoxLayout;
    m_titleLeft->setSpacing(10);
    title->addLayout(m_titleLeft, 1);
    m_titleRight = new QHBoxLayout;
    m_titleRight->setSpacing(6);
    title->addLayout(m_titleRight);

    auto* rule = new QFrame(m_header);
    rule->setObjectName("BrandSeparator");
    rule->setFixedSize(1, 22);
    title->addWidget(rule);

    m_minimize = new IconButton(QStringLiteral("subtract-line"), 28, m_header);
    m_minimize->setObjectName("RoomMinimizeButton");
    m_minimize->setToolTip(tr("Back to lobby"));
    m_minimize->setAccessibleName(m_minimize->toolTip());
    connect(m_minimize, &QToolButton::clicked, this, &RoomWindow::backToLobbyRequested);
    title->addWidget(m_minimize);

    m_popOut = new IconButton(QStringLiteral("external-link-line"), 28, m_header);
    m_popOut->setObjectName("RoomPopOutButton");
    connect(m_popOut, &QToolButton::clicked, this, [this]() { emit popOutRequested(!m_poppedOut); });
    title->addWidget(m_popOut);


    setPoppedOut(false);
}

void RoomWindow::setPoppedOut(bool poppedOut)
{
    m_poppedOut = poppedOut;
    updatePageMargins();
    m_minimize->setVisible(!poppedOut);
    m_popOut->setIconName(poppedOut ? QStringLiteral("arrow-go-back-line") : QStringLiteral("external-link-line"));
    const QString tip = poppedOut ? tr("Put the room back in the lobby window") : tr("Pop the room out into a window of its own");
    m_popOut->setToolTip(tip);
    m_popOut->setAccessibleName(poppedOut ? tr("Put room back") : tr("Pop out room"));
}

void RoomWindow::setBody(QWidget* body, QVBoxLayout* roster, QWidget* seatRow)
{
    m_roster = roster;
    m_roster->insertWidget(0, m_header);
    m_seatRow = seatRow;
    m_scroll = new QScrollArea(this);
    m_scroll->setObjectName("RoomPageScroll");
    m_scroll->setFrameShape(QFrame::NoFrame);
    m_scroll->setWidgetResizable(true);
    m_scroll->setWidget(body);
    body->setAutoFillBackground(false);
    m_scroll->viewport()->setAutoFillBackground(false);
    m_root->addWidget(m_scroll, 1);
    // The room there is, what else is on the page, and how many seats share it.
    m_scroll->viewport()->installEventFilter(this);
    body->installEventFilter(this);
    m_seatRow->installEventFilter(this);
}

bool RoomWindow::eventFilter(QObject* watched, QEvent* event)
{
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
// they could never switch back. By the size they'd have with no scrolling.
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
    const int height = view.height() - (pageHeight - m_seatRow->sizeHint().height());

    const int gap = m_seatRow->layout()->spacing();
    const int pageWidth = std::max(view.width(), page->minimumSizeHint().width());
    const int rowWidth = pageWidth - (page->width() - m_seatRow->width());
    const int width = (rowWidth + gap) / shown - gap;

    const bool wide = width >= cards.first()->wideMinimumWidth() && width >= height * 1.1;
    for (PortCard* card : cards)
        card->setWide(wide);
}

void RoomWindow::setDocked(bool docked)
{
    if (docked == m_docked)
        return;
    m_docked = docked;
    // Cards groups the title and seats. Docked keeps its fixed, edge-to-edge header.
    (docked ? m_root : m_roster)->insertWidget(0, m_header);
    m_root->setSpacing(docked ? kStripe : 0);
    m_header->show();
    updatePageMargins();
    update();
}

void RoomWindow::updatePageMargins()
{
    // In the lobby, PanelLayout supplies the same outer gutters as Players and Chat.
    m_root->setContentsMargins(m_poppedOut && !m_docked ? QMargins(14, 14, 14, 14) : QMargins());
}

void RoomWindow::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    const Tokens& t = LobbyTheme::tokens();
    if (!m_docked)
    {
        if (m_poppedOut)
            painter.fillRect(rect(), t.bg);
        return;
    }
    painter.fillRect(rect(), LobbyTheme::verticalGradientBrush(t.panel, t.panelB, 0, height(), devicePixelRatioF()));
    painter.fillRect(QRect(0, 0, width(), kTitleHeight),
                     LobbyTheme::verticalGradientBrush(t.bandA, t.bandB, 0, kTitleHeight, devicePixelRatioF()));
    const qreal share = width() / qreal(m_seats);
    for (int i = 0; i < m_seats; ++i)
        painter.fillRect(QRectF(i * share, kTitleHeight, share + 1, kStripe), LobbyTheme::portColor(i + 1));
}

void RoomWindow::setSeats(int seats)
{
    seats = qBound(1, seats, 4);
    if (seats == m_seats)
        return;
    m_seats = seats;
    update();
}

// ── RoomPopout ───────────────────────────────────────────────────────

RoomPopout::RoomPopout(QWidget* parent)
    : QWidget(parent, Qt::Window)
{
    setObjectName("RoomPopout");
    setWindowIcon(QIcon(":Resource/RMG.png"));
    setMinimumSize(640, 480);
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
