#include "LobbyWidgets.hpp"

#include <QAbstractItemView>
#include <QGuiApplication>
#include <QCoreApplication>
#include <QScreen>
#include <QEvent>
#include <QFontMetrics>
#include <QGraphicsOpacityEffect>
#include <QFocusEvent>
#include <QHBoxLayout>
#include <QHelpEvent>
#include <QKeyEvent>
#include <QLabel>
#include <QLinearGradient>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QSignalBlocker>
#include <QSvgRenderer>
#include <QTextLayout>
#include <QTimer>
#include <QToolTip>
#include <QVariantAnimation>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

#ifdef _WIN32
// Lean: the full header's rpcndr.h defines `small`, a name used below.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

using namespace UserInterface::Dialog;
using LobbyTheme::Role;
using LobbyTheme::Tokens;

QRect UserInterface::Dialog::lobbyPopupBounds(const QWidget* owner)
{
    const QScreen* screen = owner ? owner->screen() : QGuiApplication::primaryScreen();
    const QRect available = screen->availableGeometry();
    const QWidget* window = owner ? owner->window() : nullptr;
    while (window && window->windowType() == Qt::Popup)
        window = window->parentWidget() ? window->parentWidget()->window() : nullptr;
    if (!window)
        return available;
    const QRect inside = available.intersected(QRect(window->mapToGlobal(QPoint()), window->size()));
    return inside.isEmpty() ? available : inside;
}

QRect UserInterface::Dialog::fitLobbyPopup(const QRect& desired, const QRect& bounds)
{
    const QSize size = desired.size().boundedTo(bounds.size());
    const int x = std::clamp(desired.x(), bounds.left(), bounds.right() + 1 - size.width());
    const int y = std::clamp(desired.y(), bounds.top(), bounds.bottom() + 1 - size.height());
    return QRect(QPoint(x, y), size);
}

void UserInterface::Dialog::fitLobbyPopup(QComboBox* combo)
{
    QWidget* popup = combo->view()->window();
    if (popup->windowType() == Qt::Popup && popup->isVisible())
        popup->setGeometry(fitLobbyPopup(popup->geometry(), lobbyPopupBounds(combo)));
}

void LobbyComboBox::showPopup()
{
    QComboBox::showPopup();
    fitLobbyPopup(this);
}

namespace
{
    QPainterPath roundedPath(const QRectF& rect, qreal radius)
    {
        QPainterPath path;
        path.addRoundedRect(rect, radius, radius);
        return path;
    }

    // The top of an N64 Game Pak seen from the front: rounded shoulders, then a
    // crown that bows up to r.top(). It runs left to right, from where one
    // straight side ends to where the other begins.
    QPainterPath n64CrownPath(const QRectF& r)
    {
        const qreal w = r.width();
        const qreal h = r.height();
        const qreal shoulder = r.top() + 0.27 * h;
        const QPointF crownL(r.left() + 0.16 * w, r.top() + 0.08 * h);
        const QPointF crownR(r.right() - 0.16 * w, crownL.y());
        const QPointF bow(r.center().x(), r.top() - 0.08 * h);
        QPainterPath path;
        path.moveTo(r.left(), shoulder);
        path.cubicTo(QPointF(r.left(), r.top() + 0.12 * h), crownL - (bow - crownL) * 0.22, crownL);
        path.quadTo(bow, crownR);
        path.cubicTo(crownR - (bow - crownR) * 0.22, QPointF(r.right(), r.top() + 0.12 * h), QPointF(r.right(), shoulder));
        return path;
    }

    // The whole Game Pak: the crown, straight sides, and the small steps at
    // the foot where it narrows to fit the slot.
    QPainterPath n64CartridgePath(const QRectF& r)
    {
        const qreal stepW = std::max(1.0, 0.02 * r.width());
        const qreal stepH = 0.16 * r.height();
        const qreal foot = std::min(2.0, 0.05 * r.height());
        QPainterPath path = n64CrownPath(r);
        path.lineTo(r.right(), r.bottom() - stepH);
        path.lineTo(r.right() - stepW, r.bottom() - stepH);
        path.lineTo(r.right() - stepW, r.bottom() - foot);
        path.quadTo(QPointF(r.right() - stepW, r.bottom()), QPointF(r.right() - stepW - foot, r.bottom()));
        path.lineTo(r.left() + stepW + foot, r.bottom());
        path.quadTo(QPointF(r.left() + stepW, r.bottom()), QPointF(r.left() + stepW, r.bottom() - foot));
        path.lineTo(r.left() + stepW, r.bottom() - stepH);
        path.lineTo(r.left(), r.bottom() - stepH);
        path.closeSubpath();
        return path;
    }

    // Dark ink on the yellow and green ports in the dark theme, which are too
    // bright for white. The light theme's are deep enough to take it.
    QColor inkOnPort(int slot)
    {
        if (!LobbyTheme::tokens().dark || slot == 1 || slot == 2)
            return Qt::white;
        return slot == 3 ? QColor("#2a1a00") : QColor("#062a10");
    }
} // namespace

// ── Tooltips while cut off ───────────────────────────────────────────

namespace
{
    // Shows its widget's tooltip, or the full text, only while elided() says
    // the text is cut off.
    class ElidedToolTip : public QObject
    {
    public:
        ElidedToolTip(QWidget* widget, std::function<bool()> elided, const QString& fullText)
            : QObject(widget), m_widget(widget), m_elided(std::move(elided)), m_fullText(fullText)
        {
            setObjectName(QStringLiteral("ElidedToolTipFilter"));
        }

        void set(std::function<bool()> elided, const QString& fullText)
        {
            m_elided = std::move(elided);
            m_fullText = fullText;
        }

    protected:
        bool eventFilter(QObject* watched, QEvent* event) override
        {
            if (watched != m_widget || event->type() != QEvent::ToolTip)
                return false;
            auto* help = static_cast<QHelpEvent*>(event);
            const QString tip = m_widget->toolTip().isEmpty() ? m_fullText : m_widget->toolTip();
            if (!tip.isEmpty() && m_elided && m_elided())
                QToolTip::showText(help->globalPos(), tip, m_widget);
            else
                QToolTip::hideText();
            return true;
        }

    private:
        QWidget* m_widget;
        std::function<bool()> m_elided;
        QString m_fullText;
    };
} // namespace

bool UserInterface::Dialog::textElided(const QFont& font, const QString& text, int width)
{
    return QFontMetrics(font).horizontalAdvance(text) > width;
}

void UserInterface::Dialog::setToolTipWhenElided(QWidget* widget, std::function<bool()> elided, const QString& fullText)
{
    if (auto* existing = widget->findChild<QObject*>(QStringLiteral("ElidedToolTipFilter"), Qt::FindDirectChildrenOnly))
    {
        static_cast<ElidedToolTip*>(existing)->set(std::move(elided), fullText);
        return;
    }
    widget->installEventFilter(new ElidedToolTip(widget, std::move(elided), fullText));
}

bool UserInterface::Dialog::showToolTipWhenElided(QHelpEvent* event, QWidget* widget, const QString& text,
                                                  const QFont& font, int width)
{
    if (!text.isEmpty() && textElided(font, text, width))
        QToolTip::showText(event->globalPos(), text, widget);
    else
        QToolTip::hideText();
    return true;
}

// ── ElidedLabel ──────────────────────────────────────────────────────

ElidedLabel::ElidedLabel(Role role, QWidget* parent)
    : QWidget(parent), m_role(role)
{
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
}

void ElidedLabel::setText(const QString& text)
{
    if (m_text == text)
        return;
    m_text = text;
    updateGeometry();
    update();
}

void ElidedLabel::setLead(const QString& lead)
{
    if (m_lead == lead)
        return;
    m_lead = lead;
    updateGeometry();
    update();
}

void ElidedLabel::setRole(Role role)
{
    m_role = role;
    update();
}

void ElidedLabel::setAlignment(Qt::Alignment alignment)
{
    m_alignment = alignment;
    update();
}

QSize ElidedLabel::sizeHint() const
{
    const QFontMetrics fm(font());
    QFont leadFont = font();
    leadFont.setWeight(QFont::DemiBold);
    const int width = QFontMetrics(leadFont).horizontalAdvance(m_lead) + fm.horizontalAdvance(m_text);
    return QSize(width + 1, fm.height());
}

QSize ElidedLabel::minimumSizeHint() const
{
    return QSize(std::min(sizeHint().width(), 24), QFontMetrics(font()).height());
}

bool ElidedLabel::isElided() const
{
    return sizeHint().width() - 1 > width();
}

bool ElidedLabel::event(QEvent* event)
{
    // No tooltip of its own: the whole text, while it's cut off. Otherwise a
    // tooltip on something under it (the row) still shows.
    if (event->type() == QEvent::ToolTip && toolTip().isEmpty())
    {
        if (isVisible() && isElided())
        {
            QToolTip::showText(static_cast<QHelpEvent*>(event)->globalPos(), m_lead + m_text, this);
            return true;
        }
        event->ignore();
        return false;
    }
    return QWidget::event(event);
}

void ElidedLabel::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    painter.translate(0, LobbyTheme::pixelTextDrop(font()));
    QRect area = rect();

    if (!m_lead.isEmpty())
    {
        QFont leadFont = font();
        leadFont.setWeight(QFont::DemiBold);
        const QFontMetrics fm(leadFont);
        const QString lead = fm.elidedText(m_lead, Qt::ElideRight, area.width());
        painter.setFont(leadFont);
        painter.setPen(LobbyTheme::tokens().ink2);
        painter.drawText(area, Qt::AlignLeft | Qt::AlignVCenter, lead);
        area.setLeft(area.left() + fm.horizontalAdvance(lead));
        painter.setFont(font());
    }

    const QString text = QFontMetrics(font()).elidedText(m_text, Qt::ElideRight, area.width());
    painter.setPen(LobbyTheme::roleColor(m_role));
    painter.drawText(area, static_cast<int>(m_alignment), text);
}

// ── LobbyButton ──────────────────────────────────────────────────────

LobbyButton::LobbyButton(const QString& text, Kind kind, QWidget* parent)
    : QPushButton(text, parent), m_kind(kind)
{
    setAutoDefault(false);
    setDefault(false);
    setCursor(Qt::PointingHandCursor);
    setAttribute(Qt::WA_Hover);
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
}

void LobbyButton::setKind(Kind kind)
{
    m_kind = kind;
    update();
}

void LobbyButton::setIconName(const QString& name)
{
    m_iconName = name;
    updateGeometry();
    update();
}

void LobbyButton::setSubText(const QString& text)
{
    m_subText = text;
    updateGeometry();
    update();
}

void LobbyButton::setPixelLabel(bool pixel)
{
    m_pixelLabel = pixel;
    updateGeometry();
    update();
}

void LobbyButton::setButtonSize(Size size)
{
    m_size = size;
    updateGeometry();
    update();
}

void LobbyButton::setSidePadding(int padding)
{
    m_sidePadding = padding;
    updateGeometry();
    update();
}

void LobbyButton::setDashed(bool dashed)
{
    m_dashed = dashed;
    update();
}

void LobbyButton::setAppChrome(bool appChrome)
{
    m_appChrome = appChrome;
    update();
}

QFont LobbyButton::labelFont() const
{
    if (m_pixelLabel)
        return LobbyTheme::pixelFont(m_size <= Size::Small ? 11 : 13, 0.5);
    return LobbyTheme::uiFont(m_size <= Size::Small ? 11 : 12, QFont::Bold);
}

QString LobbyButton::labelText() const
{
    return m_pixelLabel ? text().toUpper() : text();
}

int LobbyButton::lipHeight() const
{
    // In app chrome a disabled button keeps its lip, so it stays the size of
    // the buttons beside it (as in the main window's header).
    if ((!isEnabled() && !m_appChrome) || m_kind == Kind::Ghost || m_kind == Kind::Danger)
        return 0;
    return m_size <= Size::Small ? 2 : 3;
}

QSize LobbyButton::sizeHint() const
{
    const bool small = m_size <= Size::Small;
    const int height = m_size == Size::Compact ? 24 : small ? 28 : m_size == Size::Medium ? 34 : 44;
    const int padding = m_sidePadding >= 0 ? m_sidePadding
                      : m_size == Size::Compact ? 6 : small ? 8 : m_size == Size::Medium ? 12 : 16;
    const int iconSide = small ? 14 : 16;

    int width = QFontMetrics(labelFont()).horizontalAdvance(labelText());
    if (!m_subText.isEmpty())
        width = std::max(width, QFontMetrics(LobbyTheme::uiFont(10, QFont::DemiBold)).horizontalAdvance(m_subText));
    if (!m_iconName.isEmpty())
        width += iconSide + (text().isEmpty() ? 0 : (small ? 5 : 8));
    return QSize(width + padding * 2 + 2, height);
}

QSize LobbyButton::minimumSizeHint() const
{
    return sizeHint();
}

void LobbyButton::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const Tokens& t = m_appChrome ? LobbyTheme::appTokens() : LobbyTheme::tokens();
    const bool enabled = isEnabled();
    const bool hover = enabled && underMouse();
    const bool down = isDown() || isChecked();
    const int lip = lipHeight();
    const qreal radius = m_size == Size::Compact ? 4.0 : m_size == Size::Small ? 7.0 : m_size == Size::Medium ? 8.0 : 10.0;

    const QRectF outer = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    // In app chrome a secondary button takes the app windows' darker shade.
    const LobbyTheme::ButtonKind kind = m_kind == Kind::Primary  ? LobbyTheme::ButtonKind::Primary
                                      : m_kind == Kind::Ghost    ? LobbyTheme::ButtonKind::Ghost
                                      : m_kind == Kind::Danger   ? LobbyTheme::ButtonKind::Danger
                                      : m_appChrome              ? LobbyTheme::ButtonKind::Chrome
                                                                 : LobbyTheme::ButtonKind::Secondary;
    QColor ink;
    const QRectF face = LobbyTheme::paintButton(painter, outer, t, kind, enabled, hover, down,
                                                radius, lip, m_dashed, &ink);

    if (hasFocus() && window()->testAttribute(Qt::WA_KeyboardFocusChange))
    {
        // dotted in the label's color, as every push button's (AppTheme)
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(ink, 1.0, Qt::DotLine));
        painter.drawRoundedRect(face.adjusted(2, 2, -2, -2), radius - 2, radius - 2);
    }

    // Content is centred on the face, so it travels with a press.
    const bool small = m_size <= Size::Small;
    const int iconSide = small ? 14 : 16;
    const int gap = text().isEmpty() ? 0 : (small ? 5 : 8);
    const QFont font = labelFont();
    const QFont subFont = LobbyTheme::uiFont(10, QFont::DemiBold);
    const int padding = m_sidePadding >= 0 ? std::max(0, m_sidePadding - 2) : small ? 6 : 10;
    if (m_subText.isEmpty())
    {
        // The icon and the label as one block centered on the face by their
        // ink, the capitals' middle on the face's middle line (the rule every
        // button follows: LobbyTheme::paintButtonContent).
        const QPixmap pixmap = m_iconName.isEmpty() ? QPixmap() : LobbyTheme::icon(m_iconName, ink, iconSide, devicePixelRatioF());
        LobbyTheme::paintButtonContent(painter, face, pixmap, labelText(), font, ink, small ? 5 : 7, padding);
        return;
    }
    const int iconWidth = m_iconName.isEmpty() ? 0 : iconSide + gap;
    int textWidth = std::max(QFontMetrics(font).horizontalAdvance(labelText()), QFontMetrics(subFont).horizontalAdvance(m_subText));
    textWidth = std::min(textWidth, std::max(0, static_cast<int>(face.width()) - padding * 2 - iconWidth));

    const qreal x = face.left() + (face.width() - iconWidth - textWidth) / 2.0;
    if (!m_iconName.isEmpty())
    {
        const QPixmap pixmap = LobbyTheme::icon(m_iconName, ink, iconSide, devicePixelRatioF());
        painter.drawPixmap(QPointF(x, face.center().y() - iconSide / 2.0), pixmap);
    }

    // Display-font caps are centered on the letters, not on the font's line box.
    const qreal drop = m_pixelLabel ? LobbyTheme::pixelTextDrop(font) : 0.0;
    const QRectF textArea(x + iconWidth, face.top(), textWidth + 1, face.height());
    painter.setPen(ink);
    painter.setFont(font);
    const int labelHeight = QFontMetrics(font).height();
    const int subHeight = QFontMetrics(subFont).height();
    const qreal y = face.top() + (face.height() - labelHeight - subHeight) / 2.0;
    painter.drawText(QRectF(textArea.left(), y + drop, textArea.width(), labelHeight),
                     Qt::AlignLeft | Qt::AlignVCenter, labelText());
    painter.setFont(subFont);
    QColor subInk = ink;
    subInk.setAlphaF(0.85);
    painter.setPen(subInk);
    painter.drawText(QRectF(textArea.left(), y + labelHeight, textArea.width(), subHeight),
                     Qt::AlignLeft | Qt::AlignVCenter, m_subText);
}

QSize LayoutButton::sizeHint() const
{
    return layout() ? layout()->totalSizeHint() : QPushButton::sizeHint();
}

QSize LayoutButton::minimumSizeHint() const
{
    return sizeHint();
}

// ── IconButton ───────────────────────────────────────────────────────

IconButton::IconButton(const QString& iconName, int side, QWidget* parent)
    : QToolButton(parent), m_iconName(iconName)
{
    setFixedSize(side, side);
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::NoFocus);
    setAttribute(Qt::WA_Hover);
}

void IconButton::setIconName(const QString& name)
{
    m_iconName = name;
    update();
}

void IconButton::setIconColorOverride(const QColor& color)
{
    m_override = color;
    update();
}

void IconButton::setBoxed(bool boxed)
{
    m_boxed = boxed;
    update();
}

void IconButton::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const Tokens& t = LobbyTheme::tokens();
    const bool hover = isEnabled() && underMouse();

    if (m_boxed)
    {
        painter.setPen(QPen(t.line2, 1.0));
        painter.setBrush(hover ? t.raise : t.panel2);
        painter.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 7, 7);
    }
    else if (isChecked() || hover || isDown())
    {
        painter.setPen(Qt::NoPen);
        painter.setBrush(isChecked() ? t.accentTint : t.raise);
        painter.drawRoundedRect(QRectF(rect()), 6, 6);
    }
    if (hasFocus() && window()->testAttribute(Qt::WA_KeyboardFocusChange))
    {
        painter.setPen(QPen(t.accent, 1.0));
        painter.setBrush(Qt::NoBrush);
        painter.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 6, 6);
    }

    QColor color = m_override.isValid() ? m_override
        : !isEnabled() ? t.faint
        : isChecked() ? t.accentInk
        : hover ? t.ink : t.muted;
    const int side = m_boxed ? 15 : std::max(10, width() - 10);
    const QPixmap pixmap = LobbyTheme::icon(m_iconName, color, side, devicePixelRatioF());
    painter.drawPixmap(QPointF((width() - side) / 2.0, (height() - side) / 2.0), pixmap);
}

// ── IconLabel ────────────────────────────────────────────────────────

IconLabel::IconLabel(const QString& iconName, Role role, int side, QWidget* parent)
    : QWidget(parent), m_iconName(iconName), m_role(role)
{
    setFixedSize(side, side);
}

void IconLabel::setIconName(const QString& name)
{
    m_iconName = name;
    update();
}

void IconLabel::setRole(Role role)
{
    m_role = role;
    m_override = QColor();
    update();
}

void IconLabel::setColorOverride(const QColor& color)
{
    m_override = color;
    update();
}

void IconLabel::paintEvent(QPaintEvent*)
{
    if (m_iconName.isEmpty())
        return;
    QPainter painter(this);
    const QColor color = m_override.isValid() ? m_override : LobbyTheme::roleColor(m_role);
    painter.drawPixmap(0, 0, LobbyTheme::icon(m_iconName, color, width(), devicePixelRatioF()));
}

// ── Backgrounds ──────────────────────────────────────────────────────

void LobbyBackdrop::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    painter.fillRect(rect(), LobbyTheme::tokens().bg);
}

LobbyCard::LobbyCard(QWidget* parent, bool scanlines)
    : QFrame(parent), m_scanlines(scanlines)
{
}

void LobbyCard::setBorderColor(const QColor& color)
{
    m_borderColor = color;
    update();
}

void LobbyCard::setFillTint(const QColor& color)
{
    m_fillTint = color;
    update();
}

void LobbyCard::setDocked(bool docked, Qt::Edges rules)
{
    if (docked == m_docked && rules == m_rules)
        return;
    m_docked = docked;
    m_rules = rules;
    update();
}

void LobbyCard::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    const Tokens& t = LobbyTheme::tokens();
    if (m_docked)
    {
        // Square and flat: the same fill, edge to edge.
        const QRectF all(rect());
        painter.fillRect(all, LobbyTheme::verticalGradientBrush(t.panel, t.panelB, 0, height(), devicePixelRatioF()));
        if (m_fillTint.isValid())
            painter.fillRect(all, m_fillTint);
        if (m_scanlines)
            LobbyTheme::paintScanlines(painter, all, t.scan);
        const QColor rule = m_borderColor.isValid() ? m_borderColor : t.line;
        if (m_rules & Qt::TopEdge)
            painter.fillRect(QRect(0, 0, width(), 1), rule);
        if (m_rules & Qt::BottomEdge)
            painter.fillRect(QRect(0, height() - 1, width(), 1), rule);
        if (m_rules & Qt::LeftEdge)
            painter.fillRect(QRect(0, 0, 1, height()), rule);
        if (m_rules & Qt::RightEdge)
            painter.fillRect(QRect(width() - 1, 0, 1, height()), rule);
        return;
    }

    painter.setRenderHint(QPainter::Antialiasing);
    const QRectF box = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    const QPainterPath path = roundedPath(box, 12);

    // panel to panelB is a few color steps down a whole card: dithered, not banded
    painter.fillPath(path, LobbyTheme::verticalGradientBrush(t.panel, t.panelB, box.top(), box.height(), devicePixelRatioF()));
    if (m_fillTint.isValid())
        painter.fillPath(path, m_fillTint);

    if (m_scanlines)
    {
        painter.save();
        painter.setClipPath(path);
        LobbyTheme::paintScanlines(painter, box, t.scan);
        painter.restore();
    }

    painter.setPen(QPen(m_borderColor.isValid() ? m_borderColor : t.line, 1.0));
    painter.setBrush(Qt::NoBrush);
    painter.drawPath(path);
}

void LobbyBand::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    const Tokens& t = LobbyTheme::tokens();
    painter.fillRect(rect(), LobbyTheme::verticalGradientBrush(t.bandA, t.bandB, 0, height(), devicePixelRatioF()));
    LobbyTheme::paintScanlines(painter, QRectF(rect()), t.scan);
}

PortStripe::PortStripe(QWidget* parent)
    : QWidget(parent)
{
    setFixedHeight(2);
}

void PortStripe::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    const qreal w = width() / 4.0;
    for (int i = 0; i < 4; ++i)
        painter.fillRect(QRectF(i * w, 0, w + 1, height()), LobbyTheme::portColor(i + 1));
}

namespace
{
    // The mark is 30 px tall and sits 2 px low in its box, so beside the
    // wordmark it centers on the letters rather than on the label's line box,
    // whose tall ascent leaves room above the caps.
    constexpr int kBrandMarkHeight = 30;
    constexpr int kBrandMarkDrop = 2;

    qreal brandMarkWidth(const QSvgRenderer& renderer)
    {
        const QRectF box = renderer.viewBoxF();
        return box.height() > 0 ? kBrandMarkHeight * box.width() / box.height() : kBrandMarkHeight;
    }
} // namespace

BrandMark::BrandMark(QWidget* parent)
    : QWidget(parent)
    , m_renderer(new QSvgRenderer(QStringLiteral(":/lobby/brand-mark.svg"), this))
    , m_darkRenderer(new QSvgRenderer(QStringLiteral(":/lobby/brand-mark-dark.svg"), this))
{
    setFixedSize(static_cast<int>(std::ceil(brandMarkWidth(*m_renderer))), kBrandMarkHeight + kBrandMarkDrop);
}

void BrandMark::paintEvent(QPaintEvent*)
{
    // Rendered straight onto the widget, so it is drawn at the screen's
    // pixel ratio instead of scaled from a pixmap.
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const qreal w = brandMarkWidth(*m_renderer);
    QSvgRenderer* renderer = LobbyTheme::isDark() ? m_darkRenderer : m_renderer;
    renderer->render(&painter, QRectF((width() - w) / 2.0, kBrandMarkDrop, w, kBrandMarkHeight));
}

// ── Small status pieces ──────────────────────────────────────────────

LedDot::LedDot(QWidget* parent)
    : QWidget(parent)
{
    setFixedSize(16, 16);
}

void LedDot::setColor(const QColor& color)
{
    m_color = color;
    update();
}

void LedDot::setCenterY(std::function<qreal()> centerY)
{
    m_centerY = std::move(centerY);
    update();
}

namespace
{
    // One breath of a pulsing LedDot: 20 steps of 80 ms. Like the Spinner, a
    // slow timer instead of a frame-rate animation, since it can sit in the
    // lobby for a whole match while the game runs in the other window.
    constexpr int kLedPulseSteps = 20;
    constexpr int kLedPulseStepMs = 80;
} // namespace

void LedDot::setPulsing(bool pulsing)
{
    if (pulsing == (m_pulse != nullptr))
        return;
    if (!pulsing)
    {
        delete m_pulse;
        m_pulse = nullptr;
        m_pulseStep = 0;
        update();
        return;
    }
    m_pulse = new QTimer(this);
    m_pulse->setInterval(kLedPulseStepMs);
    connect(m_pulse, &QTimer::timeout, this, [this]() {
        m_pulseStep = (m_pulseStep + 1) % kLedPulseSteps;
        update();
    });
    if (isVisible() && !window()->isMinimized())
        m_pulse->start();
}

void LedDot::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    if (m_pulse)
        m_pulse->start();
}

// Also sent, spontaneously, when the window is minimized.
void LedDot::hideEvent(QHideEvent* event)
{
    QWidget::hideEvent(event);
    if (m_pulse)
        m_pulse->stop();
}

void LedDot::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(Qt::NoPen);
    const QPointF center(width() / 2.0, m_centerY ? m_centerY() : height() / 2.0);
    const QColor color = m_color.isValid() ? m_color : LobbyTheme::tokens().muted;
    if (!m_pulse)
    {
        QColor halo = color;
        halo.setAlphaF(0.2);
        painter.setBrush(halo);
        painter.drawEllipse(center, 7.0, 7.0);
        painter.setBrush(color);
        painter.drawEllipse(center, 4.0, 4.0);
        return;
    }

    // glow runs 1 (lit) down to 0 and back over one breath: the halo swells
    // as the dot brightens, and both ease off between beats.
    constexpr qreal kTau = 6.283185307179586;
    const qreal glow = 0.5 + 0.5 * std::cos(kTau * m_pulseStep / kLedPulseSteps);
    QColor halo = color;
    halo.setAlphaF(0.08 + 0.22 * glow);
    painter.setBrush(halo);
    const qreal haloRadius = 5.0 + 2.0 * glow;
    painter.drawEllipse(center, haloRadius, haloRadius);
    QColor core = color;
    core.setAlphaF(color.alphaF() * (0.55 + 0.45 * glow));
    painter.setBrush(core);
    painter.drawEllipse(center, 4.0, 4.0);
}

Spinner::Spinner(int side, QWidget* parent)
    : QWidget(parent), m_timer(new QTimer(this))
{
    setFixedSize(side, side);
    m_timer->setInterval(70);
    connect(m_timer, &QTimer::timeout, this, [this]() {
        m_angle = (m_angle + 40) % 360;
        update();
    });
}

void Spinner::setColors(const QColor& track, const QColor& head)
{
    m_track = track;
    m_head = head;
    update();
}

void Spinner::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    m_timer->start();
}

void Spinner::hideEvent(QHideEvent* event)
{
    QWidget::hideEvent(event);
    m_timer->stop();
}

void Spinner::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const Tokens& t = LobbyTheme::tokens();
    const qreal stroke = std::max(2.5, width() / 8.0);
    const QRectF ring = QRectF(rect()).adjusted(stroke, stroke, -stroke, -stroke);
    painter.setPen(QPen(m_track.isValid() ? m_track : t.warnTint, stroke));
    painter.drawEllipse(ring);
    painter.setPen(QPen(m_head.isValid() ? m_head : t.warn, stroke, Qt::SolidLine, Qt::RoundCap));
    painter.drawArc(ring, -m_angle * 16, 90 * 16);
}

UserAvatar::UserAvatar(QWidget* parent)
    : QWidget(parent)
{
    setFixedSize(28, 28);
    setAttribute(Qt::WA_TransparentForMouseEvents);
}

void UserAvatar::setInitial(const QString& initial)
{
    m_initial = initial;
    update();
}

void UserAvatar::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const Tokens& t = LobbyTheme::tokens();
    QLinearGradient fill(0, 0, width(), height());
    fill.setColorAt(0, t.accentHi);
    fill.setColorAt(1, t.accentLo);
    painter.setPen(Qt::NoPen);
    painter.setBrush(fill);
    painter.drawRoundedRect(QRectF(rect()), 7, 7);
    painter.setFont(LobbyTheme::pixelFont(13));
    painter.setPen(t.onAccent);
    painter.drawText(QRectF(rect()).translated(0, LobbyTheme::pixelTextDrop(painter.font())), Qt::AlignCenter, m_initial);
}

IconBadge::IconBadge(int side, qreal radius, int iconSide, QWidget* parent)
    : QWidget(parent), m_radius(radius), m_iconSide(iconSide)
{
    setFixedSize(side, side);
}

void IconBadge::setIconAndColors(const QString& icon, const QColor& ink, const QColor& fill)
{
    m_icon = icon;
    m_ink = ink;
    m_fill = fill;
    update();
}

void IconBadge::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(Qt::NoPen);
    painter.setBrush(m_fill);
    painter.drawRoundedRect(QRectF(rect()), m_radius, m_radius);
    if (!m_icon.isEmpty())
        painter.drawPixmap(QPointF((width() - m_iconSide) / 2.0, (height() - m_iconSide) / 2.0),
                           LobbyTheme::icon(m_icon, m_ink, m_iconSide, devicePixelRatioF()));
}

SectionMarker::SectionMarker(Kind kind, QWidget* parent)
    : QWidget(parent), m_kind(kind)
{
    setFixedSize(10, 10);
}

void SectionMarker::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(Qt::NoPen);
    const Tokens& t = LobbyTheme::tokens();
    if (m_kind == Kind::OnAir)
    {
        QColor halo = t.live;
        halo.setAlphaF(0.25);
        painter.setBrush(halo);
        painter.drawEllipse(QRectF(0, 0, 10, 10));
        painter.setBrush(t.live);
        painter.drawEllipse(QRectF(2, 2, 6, 6));
    }
    else
    {
        painter.setBrush(t.accent);
        painter.drawRoundedRect(QRectF(2, 2, 6, 6), 1, 1);
    }
}

QLabel* UserInterface::Dialog::makeSectionLabel(const QString& text, QWidget* parent)
{
    auto* label = new QLabel(text.toUpper(), parent);
    label->setFont(LobbyTheme::pixelFont(11, 1.0));
    label->setProperty("role", "heading");
    centerDisplayCaps(label);
    return label;
}

void UserInterface::Dialog::centerDisplayCaps(QLabel* label)
{
    // In at the top and out at the bottom: the text moves, the label's height doesn't.
    const int drop = qRound(LobbyTheme::pixelTextDrop(label->font()));
    label->setContentsMargins(0, drop, 0, -drop);
}

StatusTag::StatusTag(Kind kind, QWidget* parent)
    : QWidget(parent), m_kind(kind)
{
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
}

void StatusTag::setTag(Kind kind, const QString& text)
{
    m_kind = kind;
    m_text = text;
    updateGeometry();
    update();
}

QFont StatusTag::tagFont() const
{
    QFont font = LobbyTheme::uiFont(9, QFont::Bold);
    font.setLetterSpacing(QFont::AbsoluteSpacing, 0.5);
    return font;
}

QSize StatusTag::sizeHint() const
{
    const QFontMetrics fm(tagFont());
    const int dot = m_kind == Kind::Live ? 7 : 0;
    return QSize(fm.horizontalAdvance(m_text.toUpper()) + 10 + dot, fm.height() + 3);
}

void StatusTag::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const Tokens& t = LobbyTheme::tokens();

    QColor fill, ink;
    switch (m_kind)
    {
        case Kind::Neutral: fill = t.raise;      ink = t.muted;      break;
        case Kind::Red:     fill = t.liveTint;   ink = t.live;       break;
        case Kind::Green:   fill = t.okTint;     ink = t.ok;         break;
        case Kind::Amber:   fill = t.warnTint;   ink = t.warn;       break;
        case Kind::Purple:  fill = t.watchTint;  ink = t.stateWatch; break;
        case Kind::Live:    fill = t.liveBg;     ink = Qt::white;    break;
        case Kind::Accent:  fill = t.accentTint; ink = t.accentInk;  break;
    }
    painter.setPen(Qt::NoPen);
    painter.setBrush(fill);
    painter.drawRoundedRect(QRectF(rect()), 4, 4);

    int x = 5;
    if (m_kind == Kind::Live)
    {
        painter.setBrush(Qt::white);
        painter.drawEllipse(QPointF(x + 2, height() / 2.0), 2, 2);
        x += 7;
    }
    painter.setFont(tagFont());
    painter.setPen(ink);
    painter.drawText(QRect(x, 0, width() - x, height()), Qt::AlignLeft | Qt::AlignVCenter, m_text.toUpper());
}

PortChip::PortChip(int slot, QWidget* parent)
    : QWidget(parent), m_slot(slot)
{
    setFixedSize(19, 15);
}

void PortChip::setSlot(int slot)
{
    m_slot = slot;
    update();
}

void PortChip::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(Qt::NoPen);
    painter.setBrush(LobbyTheme::portColor(m_slot));
    painter.drawRoundedRect(QRectF(rect()), 3, 3);
    painter.setFont(LobbyTheme::uiFont(9, QFont::Black));
    painter.setPen(inkOnPort(m_slot));
    painter.drawText(rect(), Qt::AlignCenter, QString("P%1").arg(m_slot));
}

SignalBars::SignalBars(QWidget* parent)
    : QWidget(parent)
{
    setFixedSize(13, 12);
}

void SignalBars::setPing(int ms, bool estimate)
{
    m_ms = ms;
    m_estimate = estimate;
    update();
}

void SignalBars::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    LobbyTheme::paintPingBars(painter, QPointF(0, height()), m_ms, m_estimate);
}

SeatPips::SeatPips(QWidget* parent)
    : QWidget(parent)
{
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
}

void SeatPips::setSeats(int filled, int total)
{
    m_filled = filled;
    m_total = total;
    // The last pip's outline reaches 10 px past its left: 12 a pip, less 2.
    setFixedSize(std::max(0, total * 12 - 2), 10);
    update();
}

void SeatPips::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    for (int i = 0; i < m_total; ++i)
    {
        const QRectF pip(i * 12 + 0.75, 0.75, 8.5, 8.5);
        if (i < m_filled)
        {
            painter.setPen(Qt::NoPen);
            painter.setBrush(LobbyTheme::portColor(i + 1));
        }
        else
        {
            painter.setPen(QPen(LobbyTheme::tokens().line2, 1.5));
            painter.setBrush(Qt::NoBrush);
        }
        painter.drawRoundedRect(pip, 2, 2);
    }
}

CountryFlag::CountryFlag(QWidget* parent)
    : QWidget(parent)
{
    setFixedSize(15, 10);
    setVisible(false);
}

void CountryFlag::setCountry(const QString& country)
{
    m_country = country;
    setVisible(!LobbyTheme::flag(country, devicePixelRatioF()).isNull());
    update();
}

void CountryFlag::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    painter.drawPixmap(0, 0, LobbyTheme::flag(m_country, devicePixelRatioF()));
}

ConnectionGlyph::ConnectionGlyph(QWidget* parent)
    : QWidget(parent)
{
    setFixedSize(16, 14);
}

void ConnectionGlyph::setConnection(const QString& connection)
{
    m_connection = connection;
    update();
}

QString ConnectionGlyph::displayName(const QString& connection)
{
    if (connection == QLatin1String("wifi"))      return QCoreApplication::translate("RollbackLobbyDialog", "Wi-Fi");
    if (connection == QLatin1String("lan"))       return QCoreApplication::translate("RollbackLobbyDialog", "Ethernet");
    if (connection == QLatin1String("cellular"))  return QCoreApplication::translate("RollbackLobbyDialog", "Cellular");
    if (connection == QLatin1String("bluetooth")) return QCoreApplication::translate("RollbackLobbyDialog", "Bluetooth");
    return QString();
}

QString ConnectionGlyph::iconName(const QString& connection)
{
    if (connection == QLatin1String("wifi"))
        return QStringLiteral("wifi-line");
    if (connection == QLatin1String("lan"))
        return QStringLiteral("ethernet-line");
    return QString();
}

void ConnectionGlyph::paintSymbol(QPainter& painter, const QRectF& rect, const QString& connection, const QColor& color)
{
    const QPointF center = rect.center();
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setPen(QPen(color, 1.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.setBrush(Qt::NoBrush);

    // Wired: an Ethernet port. Wi-Fi: the usual arcs. Unknown: nothing.
    const QString icon = iconName(connection);
    if (!icon.isEmpty())
    {
        const int side = std::clamp(int(std::min(rect.width(), rect.height())), 10, 14);
        const qreal ratio = painter.device() ? painter.device()->devicePixelRatioF() : 1.0;
        painter.drawPixmap(QPointF(std::round(center.x() - side / 2.0), std::round(center.y() - side / 2.0)),
                           LobbyTheme::icon(icon, color, side, ratio));
    }
    else if (!connection.isEmpty())
    {
        painter.setFont(LobbyTheme::uiFont(9, QFont::DemiBold));
        painter.setPen(color);
        painter.drawText(rect, Qt::AlignCenter,
            connection == QLatin1String("cellular") ? QStringLiteral("Cell")
            : connection == QLatin1String("bluetooth") ? QStringLiteral("BT")
            : QStringLiteral("?"));
    }
    painter.restore();
}

void ConnectionGlyph::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    paintSymbol(painter, QRectF(rect()), m_connection, LobbyTheme::tokens().muted);
}

// ── CartridgeTile ────────────────────────────────────────────────────

CartridgeTile::CartridgeTile(Size size, QWidget* parent)
    : QWidget(parent), m_size(Size::Small)
{
    setTileSize(size);
}

void CartridgeTile::setGame(const QString& gameName, const QString& coverPath)
{
    if (m_game == gameName && m_coverPath == coverPath)
        return;
    m_game = gameName;
    m_coverPath = coverPath;
    update();
}

void CartridgeTile::setTileSize(Size size)
{
    m_size = size;
    switch (size)
    {
        case Size::Small:  setFixedSize(42, 29); break;
        case Size::Normal: setFixedSize(64, 44); break;
        case Size::Large:  setFixedSize(84, 56); break;
    }
    update();
}

void CartridgeTile::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    const Tokens& t = LobbyTheme::tokens();
    const bool small = m_size == Size::Small;

    const QRectF body = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -1.5);
    const QPainterPath shell = n64CartridgePath(body);
    QLinearGradient plastic(body.topLeft(), body.bottomLeft());
    plastic.setColorAt(0, t.cartA);
    plastic.setColorAt(1, t.cartB);
    painter.fillPath(shell, plastic);

    // Two creases run down the front, framing the nearly square label.
    const qreal creaseL = std::round(body.left() + 0.195 * body.width()) + 0.5;
    const qreal creaseR = std::round(body.right() - 0.195 * body.width()) - 0.5;
    painter.save();
    painter.setClipPath(shell);
    painter.strokePath(n64CrownPath(body).translated(0, 1), QPen(QColor(255, 255, 255, 40), 1.0));
    painter.fillRect(QRectF(body.left(), body.bottom() - 3, body.width(), 3), QColor(0, 0, 0, 60));
    for (const qreal x : {creaseL, creaseR})
    {
        painter.fillRect(QRectF(x - 0.5, body.top(), 1, body.height()), QColor(0, 0, 0, 70));
        painter.fillRect(QRectF(x + 0.5, body.top(), 1, body.height()), QColor(255, 255, 255, 26));
    }
    painter.restore();

    const qreal inset = small ? 2 : 3;
    const QRectF label(QPointF(creaseL + inset, body.top() + std::round(0.14 * body.height())),
                       QPointF(creaseR - inset, body.bottom() - (small ? 3 : 5)));
    const qreal radius = small ? 1.5 : 2.5;
    QPainterPath labelPath;
    labelPath.addRoundedRect(label, radius, radius);

    const QPixmap cover = m_coverPath.isEmpty() ? QPixmap() : QPixmap(m_coverPath);
    if (!cover.isNull())
    {
        // The art is the label, cropped to fill it.
        painter.save();
        painter.setClipPath(labelPath);
        const QSizeF scaled = QSizeF(cover.size()).scaled(label.size(), Qt::KeepAspectRatioByExpanding);
        const QRectF target(label.center().x() - scaled.width() / 2, label.center().y() - scaled.height() / 2,
                            scaled.width(), scaled.height());
        painter.drawPixmap(target, cover, QRectF(cover.rect()));
        painter.restore();
    }
    else
    {
        const QColor hue = LobbyTheme::gameHue(m_game);
        QLinearGradient labelFill(label.topLeft(), label.bottomRight());
        labelFill.setColorAt(0, LobbyTheme::mix(hue, Qt::white, 0.88));
        labelFill.setColorAt(1, LobbyTheme::mix(hue, Qt::black, 0.72));
        painter.fillPath(labelPath, labelFill);

        const QString initials = LobbyTheme::gameInitials(m_game);
        int px = small ? 10 : m_size == Size::Normal ? 14 : 18;
        if (initials.size() > 2)
            px -= small ? 2 : 4;
        painter.setFont(LobbyTheme::pixelFont(px));
        painter.setPen(Qt::white);
        painter.drawText(QRectF(label).translated(0, LobbyTheme::pixelTextDrop(painter.font())), Qt::AlignCenter, initials);
    }
    painter.strokePath(labelPath, QPen(QColor(0, 0, 0, 70), 1.0));
    painter.strokePath(shell, QPen(QColor(0, 0, 0, t.dark ? 110 : 70), 1.0));
}

// ── GameBadge ────────────────────────────────────────────────────────

GameBadge::GameBadge(int side, QWidget* parent)
    : QWidget(parent)
{
    setFixedSize(side, side);
}

void GameBadge::setGame(const QString& gameName, const QString& coverPath)
{
    if (m_game == gameName && m_coverPath == coverPath)
        return;
    m_game = gameName;
    m_coverPath = coverPath;
    update();
}

void GameBadge::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    const Tokens& t = LobbyTheme::tokens();

    const QRectF box = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    const qreal radius = std::round(width() * 0.22);
    const QPainterPath shape = roundedPath(box, radius);

    const QPixmap cover = m_coverPath.isEmpty() ? QPixmap() : QPixmap(m_coverPath);
    if (!cover.isNull())
    {
        painter.save();
        painter.setClipPath(shape);
        const QSizeF scaled = QSizeF(cover.size()).scaled(box.size(), Qt::KeepAspectRatioByExpanding);
        const QRectF target(box.center().x() - scaled.width() / 2, box.center().y() - scaled.height() / 2,
                            scaled.width(), scaled.height());
        painter.drawPixmap(target, cover, QRectF(cover.rect()));
        painter.restore();
    }
    else
    {
        // The game's colour, softened toward the panel so a column of them
        // doesn't shout.
        const QColor hue = LobbyTheme::gameHue(m_game);
        QLinearGradient fill(box.topLeft(), box.bottomLeft());
        fill.setColorAt(0, LobbyTheme::mix(hue, t.panel2, t.dark ? 0.72 : 0.86));
        fill.setColorAt(1, LobbyTheme::mix(hue, t.panel2, t.dark ? 0.56 : 0.74));
        painter.fillPath(shape, fill);

        const QString initials = LobbyTheme::gameInitials(m_game);
        const int px = std::max(9, static_cast<int>(width() * (initials.size() > 2 ? 0.28 : 0.36)));
        painter.setFont(LobbyTheme::pixelFont(px));
        painter.setPen(QColor(255, 255, 255, 235));
        painter.drawText(box.translated(0, LobbyTheme::pixelTextDrop(painter.font())), Qt::AlignCenter, initials);
    }
    painter.strokePath(shape, QPen(t.dark ? QColor(255, 255, 255, 22) : QColor(0, 0, 0, 30), 1.0));
}

// ── FrameStepper ─────────────────────────────────────────────────────

FrameStepper::FrameStepper(int minimum, int maximum, QWidget* parent)
    : QWidget(parent), m_minimum(minimum), m_maximum(maximum), m_value(minimum)
{
    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(7);

    m_minus = new IconButton(QStringLiteral("subtract-line"), 28, this);
    m_minus->setObjectName("StepperMinus");
    m_plus = new IconButton(QStringLiteral("add-line"), 28, this);
    m_plus->setObjectName("StepperPlus");
    m_minus->setAccessibleName(QStringLiteral("-"));
    m_plus->setAccessibleName(QStringLiteral("+"));
    m_minus->setBoxed(true);
    m_plus->setBoxed(true);

    m_valueLabel = new QLabel(this);
    m_valueLabel->setFont(LobbyTheme::pixelFont(20));
    m_valueLabel->setAlignment(Qt::AlignCenter);
    m_valueLabel->setMinimumWidth(42);
    m_valueLabel->setTextFormat(Qt::RichText);

    m_chip = new QPushButton(this);
    m_chip->setObjectName("StepperChip");
    m_chip->setCursor(Qt::PointingHandCursor);
    m_chip->setFocusPolicy(Qt::NoFocus);
    m_chip->setAutoDefault(false);
    m_chip->setFont(LobbyTheme::uiFont(10, QFont::Bold));
    m_chip->hide();

    layout->addWidget(m_minus);
    layout->addWidget(m_valueLabel);
    layout->addWidget(m_plus);
    layout->addSpacing(2);
    layout->addWidget(m_chip);
    layout->addStretch(1);

    connect(m_minus, &QToolButton::clicked, this, [this]() { step(-1); });
    connect(m_plus, &QToolButton::clicked, this, [this]() { step(1); });
    connect(m_chip, &QPushButton::clicked, this, [this]() {
        if (m_automatic)
            return;
        m_automatic = true;
        refresh();
        emit edited();
    });
    refresh();
}

void FrameStepper::step(int delta)
{
    const int next = std::clamp(m_value + delta, m_minimum, m_maximum);
    if (next == m_value && !m_automatic)
        return;
    m_value = next;
    m_automatic = false;
    refresh();
    emit edited();
}

void FrameStepper::setValue(int value)
{
    m_value = std::clamp(value, m_minimum, m_maximum);
    refresh();
}

void FrameStepper::setAutomatic(bool automatic)
{
    m_automatic = automatic;
    refresh();
}

void FrameStepper::setChipLabels(const QString& automaticLabel, const QString& manualLabel)
{
    m_automaticLabel = automaticLabel;
    m_manualLabel = manualLabel;
    m_chip->show();
    refresh();
}

void FrameStepper::changeEvent(QEvent* event)
{
    QWidget::changeEvent(event);
    if (event->type() == QEvent::EnabledChange || event->type() == QEvent::ApplicationPaletteChange)
        refresh();
}

void FrameStepper::refresh()
{
    const Tokens& t = LobbyTheme::tokens();
    const QColor ink = isEnabled() ? t.ink : t.faint;
    const QColor unit = isEnabled() ? t.muted : t.faint;
    m_valueLabel->setText(QString("<span style='color:%1;'>%2</span>"
                                  "<span style='font-size:12px; color:%3;'>F</span>")
                              .arg(ink.name()).arg(m_value).arg(unit.name()));
    m_chip->setText((m_automatic ? m_automaticLabel : m_manualLabel).toUpper());
    m_chip->setStyleSheet(QString(
        "QPushButton#StepperChip { min-height: 20px; max-height: 20px; padding: 0 7px; border-radius: 5px;"
        " background-color: transparent; color: %1; border: 1px solid %2; }")
        .arg(LobbyTheme::css(isEnabled() ? t.muted : t.faint), LobbyTheme::css(t.line2)));
}

// ── ToggleSwitch ─────────────────────────────────────────────────────

static constexpr int kToggleTrackHeight = 18;
// A lobby menu's columns (LobbyMenu): the icon's left and size, the words' left,
// and an item's height.
static constexpr int kMenuRowIconLeft = 11;
static constexpr int kMenuRowIconSize = 15;
static constexpr int kMenuRowTextLeft = 36;
static constexpr int kMenuRowHeight = 28;

namespace
{
    // Windows' "Animation effects" setting (Accessibility > Visual effects).
    bool systemAnimationsOn()
    {
#ifdef _WIN32
        BOOL on = TRUE;
        if (SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &on, 0))
            return on != FALSE;
#endif
        return true;
    }

    constexpr int kToggleSlideMs = 150;
}

ToggleSwitch::ToggleSwitch(const QString& title, QWidget* parent)
    : QCheckBox(title, parent)
{
    setCursor(Qt::PointingHandCursor);
    setAttribute(Qt::WA_Hover);
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);

    m_slide = new QVariantAnimation(this);
    m_slide->setEasingCurve(QEasingCurve::OutCubic);
    connect(m_slide, &QVariantAnimation::valueChanged, this, [this](const QVariant& value) {
        m_knob = value.toReal();
        update();
    });
}

void ToggleSwitch::checkStateSet()
{
    QCheckBox::checkStateSet();
    slideKnob();
}

void ToggleSwitch::nextCheckState()
{
    QCheckBox::nextCheckState();
    slideKnob();
}

void ToggleSwitch::slideKnob()
{
    const qreal target = isChecked() ? 1.0 : 0.0;
    const bool sliding = m_slide->state() == QAbstractAnimation::Running;
    if (sliding && m_slide->endValue().toReal() == target)
        return;
    m_slide->stop();
    if (!isVisible() || !systemAnimationsOn() || m_knob == target)
    {
        m_knob = target;
        update();
        return;
    }
    // Setting the values emits valueChanged for the old run's elapsed time,
    // which would move the knob before the new run starts.
    const QSignalBlocker quiet(m_slide);
    // Turned back mid-slide: the way home is shorter, so it takes less time.
    m_slide->setDuration(std::max(1, qRound(kToggleSlideMs * std::abs(target - m_knob))));
    m_slide->setStartValue(m_knob);
    m_slide->setEndValue(target);
    m_slide->start();
}

void ToggleSwitch::setSubText(const QString& text)
{
    if (m_subText == text)
        return;
    m_subText = text;
    updateGeometry();
    update();
}

void ToggleSwitch::setMenuRow(const QString& iconName)
{
    m_menuIcon = iconName;
    updateGeometry();
    update();
}

QSize ToggleSwitch::sizeHint() const
{
    const QFontMetrics title(LobbyTheme::uiFont(12));
    const QFontMetrics sub(LobbyTheme::uiFont(11));
    const int width = std::max(title.horizontalAdvance(text()), sub.horizontalAdvance(m_subText));
    if (!m_menuIcon.isEmpty())
        return QSize(kMenuRowTextLeft + width + 18 + 32 + kMenuRowIconLeft, kMenuRowHeight);
    const int textHeight = title.height() + (m_subText.isEmpty() ? 0 : sub.height());
    return QSize(32 + 9 + width + 1, std::max(kToggleTrackHeight, textHeight));
}

QSize ToggleSwitch::minimumSizeHint() const
{
    return QSize(100, sizeHint().height());
}

void ToggleSwitch::focusInEvent(QFocusEvent* event)
{
    QCheckBox::focusInEvent(event);
    // A menu hands its rows focus as the arrow keys reach them.
    m_keyFocus = event->reason() == Qt::TabFocusReason || event->reason() == Qt::BacktabFocusReason;
    update();
}

void ToggleSwitch::focusOutEvent(QFocusEvent* event)
{
    QCheckBox::focusOutEvent(event);
    m_keyFocus = false;
    update();
}

void ToggleSwitch::keyPressEvent(QKeyEvent* event)
{
    if (!m_menuIcon.isEmpty() && (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter))
    {
        if (isEnabled())
            click();
        event->accept();
        return;
    }
    QCheckBox::keyPressEvent(event);
}

// The lobby menu's columns: the icon at 11, the words at 36; the switch at the right.
void ToggleSwitch::paintMenuRow(QPainter& painter)
{
    const Tokens& t = LobbyTheme::tokens();
    const bool enabled = isEnabled();
    const bool lit = enabled && (underMouse() || (hasFocus() && m_keyFocus));
    if (lit)
        painter.fillRect(rect().adjusted(1, 0, -1, 0), t.raise);

    const QColor iconColor = !enabled ? t.faint : lit ? t.ink2 : t.muted;
    painter.drawPixmap(kMenuRowIconLeft, (height() - kMenuRowIconSize) / 2,
                       LobbyTheme::icon(m_menuIcon, iconColor, kMenuRowIconSize, devicePixelRatioF()));

    const QRectF track(width() - kMenuRowIconLeft - 32, (height() - kToggleTrackHeight) / 2.0, 32, kToggleTrackHeight);
    const QFont font = LobbyTheme::uiFont(12);
    painter.setFont(font);
    painter.setPen(!enabled ? t.faint : lit ? t.ink : t.ink2);
    const QRect textArea(kMenuRowTextLeft, 0, int(track.left()) - 12 - kMenuRowTextLeft, height());
    painter.drawText(textArea, Qt::AlignLeft | Qt::AlignVCenter | Qt::TextHideMnemonic,
                     QFontMetrics(font).elidedText(text(), Qt::ElideRight, textArea.width()));

    const qreal on = m_knob;
    painter.save();
    painter.setOpacity(enabled ? 1.0 : 0.45);
    painter.setPen(Qt::NoPen);
    painter.setBrush(LobbyTheme::mix(t.switchOn, t.switchOff, on));
    painter.drawRoundedRect(track, kToggleTrackHeight / 2.0, kToggleTrackHeight / 2.0);
    painter.setBrush(LobbyTheme::mix(t.switchKnob, t.panel, on));
    const QPointF knob(track.left() + 9 + 14 * on, track.center().y());
    if (t.switchKnobEdge.alpha() > 0)
    {
        painter.setPen(QPen(t.switchKnobEdge, 1.0));
        painter.drawEllipse(knob, 5.5, 5.5);
    }
    else
    {
        painter.drawEllipse(knob, 6, 6);
    }
    painter.restore();
}

bool ToggleSwitch::hitButton(const QPoint& pos) const
{
    return rect().contains(pos);
}

void ToggleSwitch::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const Tokens& t = LobbyTheme::tokens();

    // A state change that skipped checkStateSet (setCheckState) shows at once.
    if (m_slide->state() != QAbstractAnimation::Running)
        m_knob = isChecked() ? 1.0 : 0.0;
    if (!m_menuIcon.isEmpty())
    {
        paintMenuRow(painter);
        return;
    }
    const qreal on = m_knob;
    const qreal opacity = isEnabled() ? 1.0 : 0.45;
    const QRectF track(0, (height() - kToggleTrackHeight) / 2.0, 32, kToggleTrackHeight);
    painter.save();
    painter.setOpacity(opacity);
    painter.setPen(Qt::NoPen);
    painter.setBrush(LobbyTheme::mix(t.switchOn, t.switchOff, on));
    painter.drawRoundedRect(track, kToggleTrackHeight / 2.0, kToggleTrackHeight / 2.0);
    painter.setBrush(LobbyTheme::mix(t.switchKnob, t.panel, on));
    const QPointF knob(track.left() + 9 + 14 * on, track.center().y());
    if (t.switchKnobEdge.alpha() > 0)
    {
        // The edge inside the knob's size, so it's no bigger with one.
        painter.setPen(QPen(t.switchKnobEdge, 1.0));
        painter.drawEllipse(knob, 5.5, 5.5);
    }
    else
    {
        painter.drawEllipse(knob, 6, 6);
    }
    painter.restore();

    const int x = 41;
    const QFont titleFont = LobbyTheme::uiFont(12);
    const QFont subFont = LobbyTheme::uiFont(11);
    const QFontMetrics title(titleFont);
    const QFontMetrics sub(subFont);
    const int blockHeight = title.height() + (m_subText.isEmpty() ? 0 : sub.height());
    int y = (height() - blockHeight) / 2;
    painter.setFont(titleFont);
    painter.setPen(isEnabled() ? t.ink2 : t.muted);
    painter.drawText(QRect(x, y, width() - x, title.height()), Qt::AlignLeft | Qt::AlignVCenter,
                     title.elidedText(text(), Qt::ElideRight, width() - x));
    if (!m_subText.isEmpty())
    {
        y += title.height();
        painter.setFont(subFont);
        painter.setPen(t.muted);
        painter.drawText(QRect(x, y, width() - x, sub.height()), Qt::AlignLeft | Qt::AlignVCenter,
                         sub.elidedText(m_subText, Qt::ElideRight, width() - x));
    }
}

// ── SegmentedChoice ──────────────────────────────────────────────────

namespace
{
    constexpr int kSegmentFrameHeight = 30;
    constexpr int kSegmentInset = 3;
    constexpr int kSegmentIconSize = 14;
    constexpr int kSegmentRowMargin = 3; // above and below, in the menu
} // namespace

SegmentedChoice::SegmentedChoice(QWidget* parent)
    : QWidget(parent)
{
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true);
    setAttribute(Qt::WA_Hover);
    setCursor(Qt::PointingHandCursor);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
}

void SegmentedChoice::addChoice(const QString& key, const QString& iconName, const QString& text)
{
    m_choices.append({ key, iconName, text });
    if (m_current < 0)
        m_current = 0;
    setAccessibleName(text);
    updateGeometry();
    update();
}

void SegmentedChoice::setCurrent(const QString& key)
{
    for (int i = 0; i < m_choices.size(); ++i)
    {
        if (m_choices.at(i).key == key)
        {
            m_current = i;
            setAccessibleName(m_choices.at(i).text);
            update();
            return;
        }
    }
}

QString SegmentedChoice::current() const
{
    return m_current >= 0 && m_current < m_choices.size() ? m_choices.at(m_current).key : QString();
}

QSize SegmentedChoice::sizeHint() const
{
    const QFontMetrics fm(LobbyTheme::uiFont(12));
    int widest = 0;
    for (const Choice& choice : m_choices)
        widest = std::max(widest, kSegmentIconSize + 6 + fm.horizontalAdvance(choice.text));
    const int segments = int(m_choices.size());
    return QSize(kMenuRowIconLeft * 2 + 2 * kSegmentInset + segments * (widest + 20), kSegmentFrameHeight + 2 * kSegmentRowMargin);
}

QSize SegmentedChoice::minimumSizeHint() const
{
    return QSize(int(m_choices.size()) * 40 + 2 * kMenuRowIconLeft, sizeHint().height());
}

QRect SegmentedChoice::segmentRect(int index) const
{
    const QRect frame(kMenuRowIconLeft, kSegmentRowMargin, width() - 2 * kMenuRowIconLeft, kSegmentFrameHeight);
    const QRect inner = frame.adjusted(kSegmentInset, kSegmentInset, -kSegmentInset, -kSegmentInset);
    const int count = std::max(1, int(m_choices.size()));
    const int left = inner.left() + inner.width() * index / count;
    const int right = inner.left() + inner.width() * (index + 1) / count;
    return QRect(left, inner.top(), right - left, inner.height());
}

int SegmentedChoice::segmentAt(const QPoint& pos) const
{
    for (int i = 0; i < m_choices.size(); ++i)
    {
        if (segmentRect(i).adjusted(0, -kSegmentInset, 0, kSegmentInset).contains(pos))
            return i;
    }
    return -1;
}

void SegmentedChoice::pick(int index)
{
    if (index < 0 || index >= m_choices.size() || index == m_current)
        return;
    m_current = index;
    setAccessibleName(m_choices.at(index).text);
    update();
    emit picked(m_choices.at(index).key);
}

void SegmentedChoice::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const Tokens& t = LobbyTheme::tokens();
    const QRectF frame = QRectF(kMenuRowIconLeft, kSegmentRowMargin, width() - 2 * kMenuRowIconLeft, kSegmentFrameHeight)
                             .adjusted(0.5, 0.5, -0.5, -0.5);
    painter.setPen(QPen(t.line2, 1.0));
    painter.setBrush(t.well);
    painter.drawRoundedRect(frame, 8, 8);

    const QFont font = LobbyTheme::uiFont(12);
    const QFontMetrics fm(font);
    painter.setFont(font);
    for (int i = 0; i < m_choices.size(); ++i)
    {
        const Choice& choice = m_choices.at(i);
        const QRect segment = segmentRect(i);
        const bool current = i == m_current;
        if (current)
        {
            painter.setPen(Qt::NoPen);
            painter.setBrush(t.accentTint);
            painter.drawRoundedRect(QRectF(segment), 6, 6);
            if (hasFocus() && m_keyFocus)
            {
                painter.setPen(QPen(t.accent, 1.5));
                painter.setBrush(Qt::NoBrush);
                painter.drawRoundedRect(QRectF(segment).adjusted(0.75, 0.75, -0.75, -0.75), 6, 6);
            }
        }
        const QColor ink = current ? t.accentInk : !isEnabled() ? t.faint : i == m_hover ? t.ink : t.muted;
        const QString text = fm.elidedText(choice.text, Qt::ElideRight, segment.width() - kSegmentIconSize - 14);
        const int contentWidth = kSegmentIconSize + 5 + fm.horizontalAdvance(text);
        const int x = segment.left() + std::max(4, (segment.width() - contentWidth) / 2);
        painter.drawPixmap(x, segment.center().y() - kSegmentIconSize / 2 + 1,
                           LobbyTheme::icon(choice.icon, ink, kSegmentIconSize, devicePixelRatioF()));
        painter.setPen(ink);
        painter.drawText(QRect(x + kSegmentIconSize + 5, segment.top(), segment.right() - x - kSegmentIconSize - 4, segment.height()),
                         Qt::AlignLeft | Qt::AlignVCenter, text);
    }
}

void SegmentedChoice::mousePressEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton)
        pick(segmentAt(event->position().toPoint()));
    event->accept();
}

void SegmentedChoice::mouseReleaseEvent(QMouseEvent* event)
{
    // Left to the menu, it would count as choosing this row, and close the menu.
    event->accept();
}

void SegmentedChoice::mouseMoveEvent(QMouseEvent* event)
{
    const int hover = segmentAt(event->position().toPoint());
    if (hover != m_hover)
    {
        m_hover = hover;
        update();
    }
    QWidget::mouseMoveEvent(event);
}

void SegmentedChoice::leaveEvent(QEvent* event)
{
    m_hover = -1;
    update();
    QWidget::leaveEvent(event);
}

void SegmentedChoice::keyPressEvent(QKeyEvent* event)
{
    const bool rtl = layoutDirection() == Qt::RightToLeft;
    switch (event->key())
    {
    case Qt::Key_Left:
        pick(m_current + (rtl ? 1 : -1));
        return;
    case Qt::Key_Right:
        pick(m_current + (rtl ? -1 : 1));
        return;
    case Qt::Key_Home:
        pick(0);
        return;
    case Qt::Key_End:
        pick(int(m_choices.size()) - 1);
        return;
    default:
        // Up, Down, Escape and the rest are the menu's.
        event->ignore();
        return;
    }
}

void SegmentedChoice::focusInEvent(QFocusEvent* event)
{
    QWidget::focusInEvent(event);
    m_keyFocus = event->reason() == Qt::TabFocusReason || event->reason() == Qt::BacktabFocusReason;
    update();
}

void SegmentedChoice::focusOutEvent(QFocusEvent* event)
{
    QWidget::focusOutEvent(event);
    m_keyFocus = false;
    update();
}

// ── PortCard ─────────────────────────────────────────────────────────

// The player's initial on a tile in the port's colour.
class PortCard::Portrait : public QWidget
{
public:
    explicit Portrait(int slot, QWidget* parent)
        : QWidget(parent), m_slot(slot)
    {
        setFixedSize(56, 56);
        m_spinner = new Spinner(26, this);
        m_spinner->move(15, 15);
        m_spinner->setColors(QColor(0, 0, 0, 62), Qt::white);
        m_spinner->setVisible(false);
    }

    void setInitial(const QString& initial)
    {
        m_initial = initial;
        update();
    }

    void setBusy(bool busy, bool muted)
    {
        m_spinner->setVisible(busy);
        m_muted = muted;
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        QColor base = LobbyTheme::portColor(m_slot);
        if (m_muted)
            base = LobbyTheme::mix(base, LobbyTheme::tokens().portDim, 0.3);
        const QRectF box = QRectF(rect());
        const QPainterPath path = roundedPath(box, 12);
        QLinearGradient fill(box.topLeft(), box.bottomRight());
        fill.setColorAt(0, LobbyTheme::mix(base, Qt::white, 0.85));
        fill.setColorAt(1, LobbyTheme::mix(base, Qt::black, 0.55));
        painter.fillPath(path, fill);

        painter.save();
        painter.setClipPath(path);
        LobbyTheme::paintScanlines(painter, box, QColor(0, 0, 0, 28));
        painter.fillRect(QRectF(box.left(), box.bottom() - 4, box.width(), 4), QColor(0, 0, 0, 56));
        painter.restore();

        if (m_spinner->isVisible())
            return;
        painter.setFont(LobbyTheme::pixelFont(26));
        painter.setPen(m_muted ? QColor(Qt::white) : inkOnPort(m_slot));
        painter.drawText(QRectF(rect()).translated(0, LobbyTheme::pixelTextDrop(painter.font())), Qt::AlignCenter, m_initial);
    }

private:
    int m_slot;
    bool m_muted = false;
    QString m_initial;
    Spinner* m_spinner;
};

// A small labelled number at the bottom of a port card.
class PortCard::StatBox : public QWidget
{
public:
    explicit StatBox(const QString& title, QWidget* parent)
        : QWidget(parent), m_title(title)
    {
        setFixedHeight(44);
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    }

    // Numbers and short codes use the display font; words don't, so they fit.
    void setValue(const QString& value, const QString& unit, Role role, bool pixel = true)
    {
        m_value = value;
        m_unit = unit;
        m_role = role;
        m_pixel = pixel;
        m_ping = -2;
        update();
    }

    void setPing(int ms)
    {
        m_value = QString::number(ms);
        m_unit = QStringLiteral("ms");
        m_role = ms <= 60 ? Role::Ok : ms <= 120 ? Role::Warn : Role::Bad;
        m_pixel = true;
        m_ping = ms;
        update();
    }

    void setCentered(bool centered)
    {
        m_centered = centered;
    }

    // A value with no unit that's wider than the box: drawn elided.
    bool valueElided() const
    {
        if (!m_centered && !m_unit.isEmpty())
            return false;
        const QFont valueFont = m_pixel ? LobbyTheme::pixelFont(16) : LobbyTheme::uiFont(11, QFont::Bold);
        return textElided(valueFont, m_value, width() - 14);
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const Tokens& t = LobbyTheme::tokens();
        const QRectF box = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
        painter.setPen(QPen(t.tint, 1.0));
        painter.setBrush(t.stat);
        painter.drawRoundedRect(box, 7, 7);

        const Qt::Alignment horizontal = m_centered ? Qt::AlignHCenter : Qt::AlignLeft;
        QFont titleFont = LobbyTheme::uiFont(9, QFont::DemiBold);
        titleFont.setLetterSpacing(QFont::AbsoluteSpacing, 0.8);
        painter.setFont(titleFont);
        painter.setPen(t.muted);
        painter.drawText(QRect(7, 5, width() - 14, 13), horizontal | Qt::AlignVCenter, m_title.toUpper());
        if (m_ping >= -1)
            LobbyTheme::paintPingBars(painter, QPointF(width() - 20, 17), m_ping, false);

        const QFont valueFont = m_pixel ? LobbyTheme::pixelFont(16) : LobbyTheme::uiFont(11, QFont::Bold);
        painter.setFont(valueFont);
        painter.setPen(LobbyTheme::roleColor(m_role));
        const QFontMetrics fm(valueFont);
        const QRect valueArea(7, 19, width() - 14, 21);
        if (m_centered || m_unit.isEmpty())
        {
            painter.drawText(QRectF(valueArea).translated(0, LobbyTheme::pixelTextDrop(painter.font())), horizontal | Qt::AlignVCenter,
                             fm.elidedText(m_value, Qt::ElideRight, valueArea.width()));
            return;
        }
        painter.drawText(QRectF(valueArea).translated(0, LobbyTheme::pixelTextDrop(painter.font())), Qt::AlignLeft | Qt::AlignVCenter, m_value);
        painter.setFont(LobbyTheme::uiFont(10, QFont::DemiBold));
        painter.setPen(t.muted);
        painter.drawText(valueArea.adjusted(fm.horizontalAdvance(m_value) + 2, 0, 0, 0),
                         Qt::AlignLeft | Qt::AlignVCenter, m_unit);
    }

private:
    QString m_title;
    QString m_value;
    QString m_unit;
    Role m_role = Role::Ink;
    bool m_pixel = true;
    bool m_centered = false;
    int m_ping = -2; // -2: no bars
};

// The player's name, kept whole: on one line while it fits, else wrapped onto
// more, at spaces or between CJK characters first and inside a word only when
// one word is wider than the card. Past three lines the last one ends in "…".
class PortCard::NameLabel : public QWidget
{
public:
    explicit NameLabel(QWidget* parent)
        : QWidget(parent)
    {
    }

    void setText(const QString& text)
    {
        m_text = text;
        relayout();
    }

    // How wide it may get; 0 for as wide as it is.
    void setLineWidth(int width)
    {
        m_width = width;
        relayout();
    }

    int naturalWidth() const { return qCeil(QFontMetricsF(font()).horizontalAdvance(m_text)); }

protected:
    void changeEvent(QEvent* event) override
    {
        QWidget::changeEvent(event);
        if (event->type() == QEvent::FontChange)
            relayout();
    }

    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.setPen(LobbyTheme::roleColor(LobbyTheme::Role::Ink));
        const QFontMetricsF fm(font());
        for (int i = 0; i < m_lines.size(); ++i)
            painter.drawText(QRectF(0, i * fm.height(), width(), fm.height()), Qt::AlignCenter, m_lines.at(i));
    }

private:
    static constexpr int kMaxLines = 3;

    void relayout()
    {
        const QFontMetricsF fm(font());
        m_lines.clear();
        if (m_width <= 0 || fm.horizontalAdvance(m_text) <= m_width)
        {
            m_lines << m_text;
        }
        else
        {
            QTextLayout layout(m_text, font());
            QTextOption option;
            option.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
            layout.setTextOption(option);
            layout.beginLayout();
            for (QTextLine line = layout.createLine(); line.isValid(); line = layout.createLine())
            {
                line.setLineWidth(m_width);
                if (m_lines.size() == kMaxLines - 1)
                {
                    // The last line takes the rest, cut short if it must be.
                    m_lines << fm.elidedText(m_text.mid(line.textStart()).trimmed(), Qt::ElideRight, m_width);
                    break;
                }
                m_lines << m_text.mid(line.textStart(), line.textLength()).trimmed();
            }
            layout.endLayout();
        }
        qreal widest = 0;
        for (const QString& line : std::as_const(m_lines))
            widest = std::max(widest, fm.horizontalAdvance(line));
        setFixedSize(qCeil(widest), qCeil(fm.height() * m_lines.size()));
        update();
    }

    QString m_text;
    QStringList m_lines;
    int m_width = 0;
};

// Between a filled seat's rows, or its columns when it's wide.
static constexpr int kSeatRowGap = 3;
static constexpr int kSeatColumnGap = 10;

PortCard::PortCard(int slot, QWidget* parent)
    : QFrame(parent), m_slot(slot)
{
    setObjectName("SeatCard");
    setMinimumWidth(116);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    // The coloured cap: port number, host badge, and the host's tools.
    m_cap = new QWidget(this);
    m_cap->setFixedHeight(30);
    auto* capLay = new QHBoxLayout(m_cap);
    capLay->setContentsMargins(10, 0, 6, 0);
    capLay->setSpacing(6);
    m_capLabel = new QLabel(QString("P%1").arg(slot), m_cap);
    m_capLabel->setFont(LobbyTheme::pixelFont(13, 0.4));
    centerDisplayCaps(m_capLabel);
    capLay->addWidget(m_capLabel);

    m_hostBadge = new QWidget(m_cap);
    auto* badgeLay = new QHBoxLayout(m_hostBadge);
    badgeLay->setContentsMargins(5, 2, 5, 2);
    badgeLay->setSpacing(3);
    auto* crown = new IconLabel(QStringLiteral("vip-crown-fill"), Role::Ink, 11, m_hostBadge);
    crown->setColorOverride(inkOnPort(slot));
    auto* hostText = new QLabel(tr("HOST"), m_hostBadge);
    QFont hostFont = LobbyTheme::uiFont(9, QFont::Bold);
    hostFont.setLetterSpacing(QFont::AbsoluteSpacing, 0.7);
    hostText->setFont(hostFont);
    badgeLay->addWidget(crown);
    badgeLay->addWidget(hostText);
    m_hostBadge->setObjectName("HostBadge");
    m_hostBadge->setAttribute(Qt::WA_StyledBackground, true);
    m_hostBadge->setVisible(false);
    capLay->addWidget(m_hostBadge, 0, Qt::AlignVCenter);
    capLay->addStretch(1);

    m_dragHandle = new IconLabel(QStringLiteral("draggable"), Role::Ink, 14, m_cap);
    m_dragHandle->setColorOverride(inkOnPort(slot));
    m_dragHandle->setCursor(Qt::OpenHandCursor);
    m_dragHandle->setToolTip(tr("Drag onto another seat to swap players"));
    m_dragHandle->setVisible(false);
    capLay->addWidget(m_dragHandle);

    m_kick = new IconButton(QStringLiteral("close-line"), 22, m_cap);
    m_kick->setObjectName("SeatKickButton");
    m_kick->setIconColorOverride(inkOnPort(slot));
    m_kick->setToolTip(tr("Remove this player from the match"));
    m_kick->setAccessibleName(tr("Remove player"));
    m_kick->setVisible(false);
    capLay->addWidget(m_kick);
    root->addWidget(m_cap);

    // Open seat.
    m_openPage = new QWidget(this);
    auto* openLay = new QVBoxLayout(m_openPage);
    openLay->setContentsMargins(10, 10, 10, 10);
    openLay->setSpacing(6);
    openLay->addStretch(1);
    m_openSlot = new QLabel(QString("P%1").arg(slot), m_openPage);
    m_openSlot->setFont(LobbyTheme::pixelFont(18));
    m_openSlot->setAlignment(Qt::AlignCenter);
    m_openSlot->setProperty("role", "faint");
    openLay->addWidget(m_openSlot);
    auto* openWord = new QLabel(tr("OPEN"), m_openPage);
    openWord->setFont(LobbyTheme::pixelFont(10, 0.8));
    openWord->setAlignment(Qt::AlignCenter);
    openWord->setProperty("role", "faint");
    openLay->addWidget(openWord);
    m_openHint = new QLabel(m_openPage);
    m_openHint->setFont(LobbyTheme::uiFont(11));
    m_openHint->setAlignment(Qt::AlignCenter);
    m_openHint->setWordWrap(true);
    m_openHint->setProperty("role", "muted");
    openLay->addWidget(m_openHint);
    openLay->addStretch(1);
    root->addWidget(m_openPage, 1);

    // Filled seat.
    m_playerPage = new QWidget(this);
    m_playerLayout = new QBoxLayout(QBoxLayout::TopToBottom, m_playerPage);
    m_playerLayout->setContentsMargins(10, 10, 10, 10);
    m_playerLayout->setSpacing(kSeatRowGap);
    auto* identityLay = new QVBoxLayout;
    identityLay->setSpacing(kSeatRowGap);
    m_playerLayout->addLayout(identityLay, 1);
    identityLay->addStretch(1);
    m_youTag = new StatusTag(StatusTag::Kind::Neutral, m_playerPage);
    identityLay->addWidget(m_youTag, 0, Qt::AlignHCenter);
    m_portrait = new Portrait(slot, m_playerPage);
    identityLay->addWidget(m_portrait, 0, Qt::AlignHCenter);
    identityLay->addSpacing(5);

    m_nameRow = new QHBoxLayout;
    m_nameRow->setSpacing(6);
    m_nameRow->addStretch(1);
    m_name = new NameLabel(m_playerPage);
    m_name->setObjectName("SeatName");
    m_name->setFont(LobbyTheme::uiFont(14, QFont::Bold));
    m_nameRow->addWidget(m_name);
    m_flag = new CountryFlag(m_playerPage);
    m_nameRow->addWidget(m_flag);
    // How they're connected, named in its tooltip: no line of its own.
    m_connectionIcon = new ConnectionGlyph(m_playerPage);
    m_nameRow->addWidget(m_connectionIcon);
    m_nameRow->addStretch(1);
    identityLay->addLayout(m_nameRow);
    // Where the badges go when they'd squeeze the name (refreshNameLayout).
    m_badgeRow = new QHBoxLayout;
    m_badgeRow->setSpacing(6);
    m_badgeRow->addStretch(1);
    m_badgeRow->addStretch(1);
    identityLay->addLayout(m_badgeRow);

    // How far a connection has got, while it isn't up yet.
    m_progress = new QWidget(m_playerPage);
    m_progress->setFixedHeight(4);
    m_progress->setObjectName("SeatProgress");
    m_progress->setAttribute(Qt::WA_StyledBackground, true);
    m_progress->setVisible(false);
    identityLay->addSpacing(2);
    identityLay->addWidget(m_progress);
    m_progressHint = new QLabel(m_playerPage);
    m_progressHint->setFont(LobbyTheme::uiFont(11));
    m_progressHint->setAlignment(Qt::AlignCenter);
    m_progressHint->setProperty("role", "muted");
    m_progressHint->setVisible(false);
    identityLay->addWidget(m_progressHint);

    m_waitingTag = new StatusTag(StatusTag::Kind::Amber, m_playerPage);
    m_waitingTag->setTag(StatusTag::Kind::Amber, tr("Waiting to join"));
    m_waitingTag->setVisible(false);
    identityLay->addWidget(m_waitingTag, 0, Qt::AlignHCenter);
    identityLay->addStretch(1);

    auto* sideLay = new QVBoxLayout;
    sideLay->setSpacing(kSeatRowGap);
    m_playerLayout->addLayout(sideLay);
    m_playerLayout->setAlignment(sideLay, Qt::AlignVCenter);
    m_stats = new QWidget(m_playerPage);
    // No taller than its boxes, so they stay together when they're stacked.
    m_stats->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    m_statsLayout = new QBoxLayout(QBoxLayout::LeftToRight, m_stats);
    m_statsLayout->setContentsMargins(0, 0, 0, 0);
    m_statsLayout->setSpacing(6);
    m_linkStat = new StatBox(tr("Link"), m_stats);
    // A status word (setLinkStatus) as its tooltip, while the box cuts it off.
    setToolTipWhenElided(m_linkStat, [box = m_linkStat]() { return box->valueElided(); });
    m_delayStat = new StatBox(tr("Delay"), m_stats);
    m_waitingStat = new StatBox(tr("Status"), m_stats);
    m_waitingStat->setCentered(true);
    m_waitingStat->setValue(tr("WAITING"), QString(), Role::Warn, false);
    m_waitingStat->setVisible(false);
    m_statsLayout->addWidget(m_linkStat, 1);
    m_statsLayout->addWidget(m_delayStat, 1);
    m_statsLayout->addWidget(m_waitingStat, 1);
    sideLay->addWidget(m_stats);

    m_admit = new LobbyButton(tr("Add to Game"), LobbyButton::Kind::Primary, m_playerPage);
    m_admit->setObjectName("SeatAdmitButton");
    m_admit->setIconName(QStringLiteral("add-line"));
    m_admit->setButtonSize(LobbyButton::Size::Medium);
    m_admit->setFocusPolicy(Qt::NoFocus);
    m_admit->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_admit->setVisible(false);
    sideLay->addWidget(m_admit);
    root->addWidget(m_playerPage, 1);

    showOpen(QString());
}

void PortCard::showOpen(const QString& hint)
{
    m_open = true;
    m_self = false;
    m_connecting = false;
    m_waiting = false;
    m_admitVisible = false;
    m_cap->setVisible(false);
    m_playerPage->setVisible(false);
    m_openPage->setVisible(true);
    m_openHint->setText(hint);
    m_openHint->setVisible(!hint.isEmpty());
    m_hostBadge->setVisible(false);
    m_dragHandle->setVisible(false);
    m_kick->setVisible(false);
    m_admit->setVisible(false);
    update();
}

void PortCard::showPlayer(const QString& name, bool isSelf, bool isHost, const QString& selfTag)
{
    m_open = false;
    m_self = isSelf;
    m_cap->setVisible(true);
    m_openPage->setVisible(false);
    m_playerPage->setVisible(true);
    m_name->setText(name);
    m_youTag->setTag(StatusTag::Kind::Neutral, selfTag.isEmpty() ? tr("You") : selfTag);
    m_youTag->setVisible(isSelf);
    m_hostBadge->setVisible(isHost);
    m_portrait->setInitial(LobbyTheme::nameInitial(name));
    refreshNameLayout();

    const QColor capInk = inkOnPort(m_slot);
    m_capLabel->setStyleSheet(QString("color: %1;").arg(capInk.name()));
    m_hostBadge->setStyleSheet(QString(
        "QWidget#HostBadge { background-color: rgba(0,0,0,0.24); border-radius: 4px; }"
        " QLabel { color: %1; }").arg(capInk.name()));
    update();
}

void PortCard::setCountry(const QString& country, const QString& tooltip)
{
    m_flag->setCountry(country);
    m_flag->setToolTip(tooltip);
    refreshNameLayout();
}

void PortCard::setConnection(const QString& connection)
{
    m_connectionIcon->setConnection(connection);
    m_connectionIcon->setToolTip(ConnectionGlyph::displayName(connection));
    m_connectionIcon->setVisible(!connection.isEmpty());
    refreshNameLayout();
}

void PortCard::resizeEvent(QResizeEvent* event)
{
    QFrame::resizeEvent(event);
    refreshNameLayout();
}

int PortCard::wideMinimumWidth() const
{
    // The left column fits the waiting tag and most names, the right one the
    // Add to Game button.
    const QMargins margins = m_playerLayout->contentsMargins();
    return margins.left() + std::max(104, m_waitingTag->sizeHint().width()) + kSeatColumnGap
         + m_admit->sizeHint().width() + margins.right();
}

void PortCard::setWide(bool wide)
{
    if (wide == m_wide)
        return;
    m_wide = wide;
    m_playerLayout->setDirection(wide ? QBoxLayout::LeftToRight : QBoxLayout::TopToBottom);
    m_playerLayout->setSpacing(wide ? kSeatColumnGap : kSeatRowGap);
    m_statsLayout->setDirection(wide ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight);
    // Wide, refreshNameLayout sets the columns' shares.
    m_playerLayout->setStretch(0, 1);
    m_playerLayout->setStretch(1, 0);
    refreshNameLayout();
}

void PortCard::refreshNameLayout()
{
    const QMargins margins = m_playerLayout->contentsMargins();
    int width = std::max(1, this->width() - margins.left() - margins.right());
    if (m_wide)
    {
        // The name has the left column. The right one fits the Add to Game
        // button even without it, so every seat is split the same.
        width -= kSeatColumnGap;
        const int side = std::max(m_admit->sizeHint().width(), width * 2 / 5);
        width = std::max(1, width - side);
        m_playerLayout->setStretch(0, width);
        m_playerLayout->setStretch(1, side);
    }
    int badges = 0;
    QWidget* const nameBadges[] = {m_flag, m_connectionIcon};
    for (QWidget* badge : nameBadges)
    {
        if (!badge->isHidden())
            badges += badge->sizeHint().width() + m_nameRow->spacing();
    }
    const bool besideName = m_name->naturalWidth() + badges <= width;
    QHBoxLayout* row = besideName ? m_nameRow : m_badgeRow;
    if (row->indexOf(m_flag) < 0)
    {
        int at = besideName ? m_nameRow->indexOf(m_name) + 1 : 1;
        for (QWidget* badge : nameBadges)
        {
            (besideName ? m_badgeRow : m_nameRow)->removeWidget(badge);
            row->insertWidget(at++, badge);
        }
    }
    m_name->setLineWidth(besideName ? 0 : width);
}

void PortCard::setDelay(int frames)
{
    if (frames >= 0)
        m_delayStat->setValue(QString::number(frames), QStringLiteral("F"), Role::Ink);
    else
        m_delayStat->setValue(QStringLiteral("—"), QString(), Role::Faint);
}

void PortCard::refreshConnecting()
{
    const bool connecting = m_connecting && !m_waiting;
    m_progress->setVisible(connecting);
    m_progressHint->setVisible(connecting);
    m_portrait->setBusy(connecting, connecting || m_waiting);
}

void PortCard::setLinkLocal()
{
    m_connecting = false;
    m_linkStat->setValue(tr("LOCAL"), QString(), Role::Faint);
    refreshConnecting();
}

void PortCard::setLinkPing(int ms)
{
    m_connecting = false;
    if (ms >= 0)
        m_linkStat->setPing(ms);
    else
        m_linkStat->setValue(QStringLiteral("—"), QString(), Role::Faint);
    refreshConnecting();
}

void PortCard::setLinkConnecting(int attempt, int maxAttempts)
{
    m_connecting = true;
    const qreal share = maxAttempts > 0 ? std::clamp(attempt / qreal(maxAttempts), 0.05, 1.0) : 0.05;
    const Tokens& t = LobbyTheme::tokens();
    m_progress->setStyleSheet(QString(
        "QWidget#SeatProgress { border-radius: 2px; background: qlineargradient(x1:0, y1:0, x2:1, y2:0,"
        " stop:0 %1, stop:%2 %1, stop:%3 %4, stop:1 %4); }")
        .arg(t.warn.name()).arg(share, 0, 'f', 3).arg(std::min(share + 0.001, 1.0), 0, 'f', 3)
        .arg(LobbyTheme::css(t.tint)));
    m_progressHint->setText(attempt > 1 ? tr("Retrying…") : tr("Connecting…"));
    m_linkStat->setValue(QString("%1/%2").arg(attempt).arg(maxAttempts), QString(), Role::Warn);
    refreshConnecting();
}

void PortCard::setLinkStatus(const QString& text, Role role)
{
    m_connecting = false;
    m_linkStat->setValue(text, QString(), role, false);
    m_linkStat->setToolTip(text);
    refreshConnecting();
}

void PortCard::setWaitingToJoin(bool waiting)
{
    m_waiting = waiting;
    m_waitingTag->setVisible(waiting);
    refreshConnecting();
    refreshBottom();
}

void PortCard::setAdmitVisible(bool visible)
{
    m_admitVisible = visible;
    refreshBottom();
}

void PortCard::refreshBottom()
{
    const bool add = m_waiting && m_admitVisible;
    m_admit->setVisible(add);
    m_stats->setVisible(!add);
    m_linkStat->setVisible(!m_waiting);
    m_delayStat->setVisible(!m_waiting);
    m_waitingStat->setVisible(m_waiting);
}

void PortCard::setHostTools(bool dragHandle, bool kick)
{
    m_dragHandle->setVisible(dragHandle);
    m_kick->setVisible(kick);
    // The whole cap drags, so it says so anywhere on it; the kick button keeps its own.
    if (dragHandle)
    {
        m_cap->setCursor(Qt::OpenHandCursor);
        m_cap->setToolTip(m_dragHandle->toolTip());
    }
    else
    {
        m_cap->unsetCursor();
        m_cap->setToolTip(QString());
    }
}

void PortCard::setLifted(bool lifted)
{
    if (!lifted)
    {
        setGraphicsEffect(nullptr);
        return;
    }
    auto* fade = new QGraphicsOpacityEffect(this);
    fade->setOpacity(0.3);
    setGraphicsEffect(fade);
}

void PortCard::setDropTarget(bool target)
{
    if (m_dropTarget == target)
        return;
    m_dropTarget = target;
    update();
}

void PortCard::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const Tokens& t = LobbyTheme::tokens();
    const QRectF box = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    const QRectF ring = QRectF(rect()).adjusted(1, 1, -1, -1);

    if (m_open)
    {
        if (m_dropTarget)
        {
            painter.setPen(QPen(t.ink, 2.0));
            painter.setBrush(t.tint);
            painter.drawRoundedRect(ring, 12, 12);
            return;
        }
        painter.setPen(QPen(t.line2, 1.5, Qt::DashLine));
        painter.setBrush(Qt::NoBrush);
        painter.drawRoundedRect(box, 12, 12);
        return;
    }

    const QColor port = LobbyTheme::portColor(m_slot);
    const QPainterPath path = roundedPath(box, 12);
    QLinearGradient fill(box.topLeft(), box.bottomLeft());
    fill.setColorAt(0, LobbyTheme::mix(port, t.panel, 0.09));
    fill.setColorAt(1, t.panel);
    painter.fillPath(path, fill);

    // The cap, inside the rounded outline.
    painter.save();
    painter.setClipPath(path);
    const QRectF cap(box.left(), box.top(), box.width(), m_cap->height());
    QLinearGradient capFill(cap.topLeft(), cap.bottomLeft());
    capFill.setColorAt(0, LobbyTheme::mix(port, Qt::white, 0.92));
    capFill.setColorAt(1, LobbyTheme::mix(port, Qt::black, 0.78));
    painter.fillRect(cap, capFill);
    LobbyTheme::paintScanlines(painter, cap, QColor(0, 0, 0, 18));
    painter.fillRect(QRectF(cap.left(), cap.bottom() - 2, cap.width(), 2), QColor(0, 0, 0, 56));
    painter.restore();

    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(m_self ? port : LobbyTheme::mix(port, t.line, 0.35), 1.0));
    painter.drawPath(path);
    if (m_dropTarget)
    {
        painter.setPen(QPen(t.ink, 2.0));
        painter.drawRoundedRect(ring, 12, 12);
    }
}
