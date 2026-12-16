#include "AppTheme.hpp"

#include <RMG-Core/Settings.hpp>

#include <QApplication>
#include <QDialog>
#include <QFocusEvent>
#include <QGuiApplication>
#include <QHash>
#include <QIcon>
#include <QIconEngine>
#include <QImage>
#include <QInputDialog>
#include <QLayout>
#include <QMessageBox>
#include <QPainter>
#include <QPainterPath>
#include <QProxyStyle>
#include <QPushButton>
#include <QRegularExpression>
#include <QSettings>
#include <QStyleFactory>
#include <QStyleHints>
#include <QStyleOptionViewItem>
#include <QTabBar>
#include <QTimer>
#include <QToolButton>
#include <QWidget>

#include <algorithm>

using namespace UserInterface;
namespace LobbyTheme = UserInterface::Dialog::LobbyTheme;
using LobbyTheme::Tokens;

namespace
{

// A message box's icon (QMessageBox, and anything else asking the style for
// one) as the lobby draws a state: a glyph on a tint of its color in a
// rounded square, like its IconBadge, rather than the platform's. Question
// and information take the accent, a warning the warn amber, an error red.
// Drawn at whatever size and pixel ratio it's asked for, in the colors of the
// moment.
class MessageBoxIconEngine final : public QIconEngine
{
  public:
    explicit MessageBoxIconEngine(QStyle::StandardPixmap which) : m_which(which)
    {
    }

    void paint(QPainter* painter, const QRect& rect, QIcon::Mode mode, QIcon::State state) override
    {
        Q_UNUSED(mode);
        Q_UNUSED(state);
        const Tokens& t = AppTheme::tokens();
        QColor ink = t.accentInk;
        QColor fill = t.accentTint;
        QString glyph;
        switch (m_which)
        {
        case QStyle::SP_MessageBoxWarning:
            ink = t.warn;
            fill = t.warnTint;
            glyph = QStringLiteral("error-warning-line");
            break;
        case QStyle::SP_MessageBoxCritical:
            ink = t.bad;
            fill = LobbyTheme::mix(t.bad, QColor(Qt::transparent), 0.16);
            glyph = QStringLiteral("close-circle-line");
            break;
        case QStyle::SP_MessageBoxInformation:
            glyph = QStringLiteral("information-line");
            break;
        default: // the question: a question mark in the display face
            break;
        }

        const qreal side = std::min(rect.width(), rect.height());
        const QRectF box(rect.x() + (rect.width() - side) / 2.0, rect.y() + (rect.height() - side) / 2.0, side, side);
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        painter->setRenderHint(QPainter::SmoothPixmapTransform);
        painter->setPen(Qt::NoPen);
        painter->setBrush(fill);
        painter->drawRoundedRect(box, side * 0.28, side * 0.28);
        if (!glyph.isEmpty())
        {
            const int glyphSide = qRound(side * 0.62);
            const qreal ratio = painter->device() != nullptr ? painter->device()->devicePixelRatioF() : 1.0;
            painter->drawPixmap(QPointF(box.center().x() - glyphSide / 2.0, box.center().y() - glyphSide / 2.0),
                                LobbyTheme::icon(glyph, ink, glyphSide, ratio));
        }
        else
        {
            const QFont font = LobbyTheme::pixelFont(std::max(8, qRound(side * 0.62)));
            painter->setFont(font);
            painter->setPen(ink);
            painter->drawText(box.translated(0, LobbyTheme::pixelTextDrop(font)), Qt::AlignCenter, QStringLiteral("?"));
        }
        painter->restore();
    }

    // size is in device pixels (QIcon::pixmap asks for size times the ratio)
    QPixmap pixmap(const QSize& size, QIcon::Mode mode, QIcon::State state) override
    {
        QImage image(size, QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::transparent);
        QPainter painter(&image);
        paint(&painter, QRect(QPoint(0, 0), size), mode, state);
        painter.end();
        return QPixmap::fromImage(image);
    }

    QIconEngine* clone() const override
    {
        return new MessageBoxIconEngine(m_which);
    }

  private:
    QStyle::StandardPixmap m_which;
};

// An item's check box (a cheat, a cheat's option) and its row. The style
// sheet draws the box (QAbstractItemView::indicator: kItemCheckSide inside a
// 1px border), centered in a cell of its own; Fusion lays out the row and
// places the text, for its own 14px box at the font's height. Left alone that
// made 16px rows at 9pt under 17px boxes, so neighboring boxes overlapped and
// lost their edges, with the text 3px off the box. The metrics below (for an
// item with a check box and text) put the box kItemCheckInset in from the
// item's edge and the text kItemCheckGap after it, and every row with a box
// (or in a view with "checkRows" set) is at least kCheckRowHeight tall.
constexpr int kItemCheckSide = 15;
constexpr int kItemCheckBox = kItemCheckSide + 2;
constexpr int kItemCheckInset = 6;
constexpr int kItemCheckGap = 8;
constexpr int kCheckRowHeight = 23;
// Qt draws an item's text this far into its cell, from the focus frame
// margin it reads without an option (so Fusion's 2, plus 1).
constexpr int kItemTextMargin = 3;
// A row of a combo box's list: this much above and below its text, as a
// menu item has (QMenu::item's padding in the style sheet).
constexpr int kComboRowPadding = 5;

// An item view item is painted in two passes under the style sheet (its
// QAbstractItemView::indicator rule makes it so): the sheet's own, which
// paints the background and the check box, then Fusion's, which paints the
// background again and the text, clipped around the box. A row's translucent
// tint (selected, hovered) is those two coats; around the box's rounded
// corners only the first one showed. So for an item with a check box the
// first pass paints both coats in one and the second paints none: these
// remember which item the first pass just painted, and whether Fusion's pass
// is under way. (The painting is all on the GUI thread.)
struct ItemCoat
{
    const QWidget* widget = nullptr;
    QRect rect;
};
ItemCoat s_sheetCoated;
bool s_inItemControl = false;
bool s_skipItemCoat = false;

// A color painted once as two coats of it would be.
QColor twoCoats(QColor color)
{
    const float alpha = color.alphaF();
    color.setAlphaF(alpha * (2.0f - alpha));
    return color;
}

// Push buttons, drawn as the lobby's raised buttons (AppProxyStyle's
// paintPushButton): as tall as the main window's header buttons and the
// lobby's medium ones, the text padded as theirs, the icon this far (ink to
// ink) from the text.
constexpr int kPushButtonHeight = 34;
constexpr int kPushButtonPadding = 14;
constexpr int kPushButtonMinWidth = 80;
constexpr int kPushButtonContentGap = 7;
// set when a style sheet's style asks AppProxyStyle for a push button's
// contents rect (see AppProxyStyle::labelLeftToStyle; GUI thread only)
bool s_labelProbeAnswered = false;

// A button's text without its mnemonic marks ("&Save" is "Save", "&&" is "&").
QString withoutMnemonic(QString text)
{
    text.replace(QStringLiteral("&&"), QStringLiteral("\x01"));
    text.remove(QLatin1Char('&'));
    text.replace(QStringLiteral("\x01"), QStringLiteral("&"));
    return text;
}

// Which push buttons look like their dialog's default (paintPushButton's
// primary). Qt moves a dialog's default around by itself: a push button in a
// QDialog is autoDefault unless its code says otherwise, and an autoDefault
// button becomes the default while it has the focus (the dialog's own default
// stands aside until the focus leaves); a dialog that shows with no default
// makes the first autoDefault button in its tab order the default; and one
// focused in a dialog with no default at all keeps it after. Drawn as
// defaults, those turned a button green when it was clicked, and kept it
// green. So only a default the code chose (setDefault(true), a
// QDialogButtonBox's accept button, a message box's default) is drawn
// primary, and it keeps that look while another button holds the default
// for the focus. What Enter presses is left to Qt (the focused button, else
// the default): DefaultButtonWatcher only marks the buttons, as the focus
// moves and before Qt acts on it.
//   kQtDefaultProperty    on a button Qt made the default (for the focus, or
//                         as its dialog showed without one)
//   kHeldDefaultProperty  on the code's default, standing aside for the focus
//   kPickPendingProperty  on a dialog that showed without a default of the
//                         code's: Qt picks one as it shows, marked once it has
const char* const kQtDefaultProperty = "_appThemeQtDefault";
const char* const kHeldDefaultProperty = "_appThemeHeldDefault";
const char* const kPickPendingProperty = "_appThemePickPending";

bool hasMark(const QObject* object, const char* name)
{
    return object->property(name).toBool();
}

void setMark(QObject* object, const char* name, bool on)
{
    if (hasMark(object, name) != on)
    {
        // (off removes the property)
        object->setProperty(name, on ? QVariant(true) : QVariant());
    }
}

// A window's own push buttons (not those of a window inside it), the ones
// QDialog hands its default among.
QList<QPushButton*> windowButtons(const QWidget* window)
{
    QList<QPushButton*> buttons;
    for (QPushButton* button : window->findChildren<QPushButton*>())
    {
        if (button->window() == window)
        {
            buttons.append(button);
        }
    }
    return buttons;
}

class DefaultButtonWatcher final : public QObject
{
  public:
    using QObject::QObject;

    // Whether paintPushButton draws the button as its dialog's default.
    // isDefault: QPushButton::isDefault (the option's DefaultButton).
    static bool drawnAsDefault(const QPushButton* button, bool isDefault)
    {
        if (isDefault)
        {
            return !hasMark(button, kQtDefaultProperty);
        }
        // the code's default, while a button Qt made the default for the
        // focus stands in for it
        if (!hasMark(button, kHeldDefaultProperty))
        {
            return false;
        }
        for (const QPushButton* other : windowButtons(button->window()))
        {
            if (other != button && other->isDefault() && hasMark(other, kQtDefaultProperty))
            {
                return true;
            }
        }
        return false;
    }

  protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        switch (event->type())
        {
        case QEvent::Show:
            if (!event->spontaneous())
            {
                auto* dialog = qobject_cast<QDialog*>(watched);
                if (dialog != nullptr && dialog->isWindow())
                {
                    noteShow(dialog);
                }
            }
            break;
        case QEvent::FocusIn:
            if (auto* button = qobject_cast<QPushButton*>(watched))
            {
                noteFocusIn(button, static_cast<QFocusEvent*>(event)->reason());
            }
            break;
        case QEvent::FocusOut:
            if (auto* button = qobject_cast<QPushButton*>(watched))
            {
                noteFocusOut(button);
            }
            break;
        default:
            break;
        }
        return false;
    }

  private:
    // A dialog showing with no default of the code's: QDialog makes its first
    // autoDefault button the default once this event is through (in
    // setVisible), before anything else happens.
    static void noteShow(QDialog* dialog)
    {
        for (const QPushButton* button : windowButtons(dialog))
        {
            if (button->isDefault() && !hasMark(button, kQtDefaultProperty))
            {
                return;
            }
        }
        setMark(dialog, kPickPendingProperty, true);
        QTimer::singleShot(0, dialog, [dialog]() { resolvePick(dialog); });
    }

    static void resolvePick(QWidget* window)
    {
        if (!hasMark(window, kPickPendingProperty))
        {
            return;
        }
        setMark(window, kPickPendingProperty, false);
        for (QPushButton* button : windowButtons(window))
        {
            if (button->isDefault() && !hasMark(button, kQtDefaultProperty))
            {
                setMark(button, kQtDefaultProperty, true);
                button->update();
            }
        }
    }

    static void noteFocusIn(QPushButton* button, Qt::FocusReason reason)
    {
        QWidget* window = button->window();
        resolvePick(window);
        // what QPushButton::focusInEvent is about to do: take the default
        if (reason == Qt::PopupFocusReason || !button->autoDefault() || button->isDefault())
        {
            return;
        }
        for (QPushButton* other : windowButtons(window))
        {
            if (other != button)
            {
                setMark(other, kHeldDefaultProperty, other->isDefault() && !hasMark(other, kQtDefaultProperty));
            }
        }
        setMark(button, kHeldDefaultProperty, false);
        setMark(button, kQtDefaultProperty, true);
    }

    static void noteFocusOut(QPushButton* button)
    {
        if (!hasMark(button, kQtDefaultProperty))
        {
            return;
        }
        // QPushButton::focusOutEvent hands the default back to the dialog's
        // own; the mark goes with it. A button that stays the default (Qt's,
        // or one that took it when the dialog had none) keeps the mark, and
        // so does one whose default another button holds for the focus now
        // (it gets it back when that one loses the focus).
        QTimer::singleShot(0, button, [button]() {
            const auto* holder = qobject_cast<const QPushButton*>(button->window()->focusWidget());
            const bool standingAside = holder != nullptr && holder != button && holder->isDefault() &&
                                       hasMark(holder, kQtDefaultProperty);
            if (!button->isDefault() && !standingAside)
            {
                setMark(button, kQtDefaultProperty, false);
            }
        });
    }
};

// The selected tab's accent bar, on every tab bar with its tabs on top: 2px of
// the accent across the tab's top, clipped to its rounded corners and
// antialiased, painted over the tab bar once it has painted itself. A style
// sheet's 2px top border meeting the tab's 1px sides around the corners came
// out as jagged hooks on Linux. The sheets that style tabs (this file's, the
// lobby's chat tabs, Settings' shortcut tabs) give the selected tab no accent
// border, kTabRadius top corners and a kTabMargin right margin, which this
// follows.
constexpr qreal kTabRadius = 7;
constexpr int kTabMargin = 2;
constexpr qreal kTabAccentHeight = 2;

class TabAccentPainter final : public QObject
{
  public:
    using QObject::QObject;

  protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (event->type() != QEvent::Paint || watched == m_painting)
        {
            return false;
        }
        auto* tabs = qobject_cast<QTabBar*>(watched);
        if (tabs == nullptr || (tabs->shape() != QTabBar::RoundedNorth && tabs->shape() != QTabBar::TriangularNorth))
        {
            return false;
        }
        const int current = tabs->currentIndex();
        if (current < 0 || !tabs->isTabVisible(current) || tabs->property("tabAccentElsewhere").toBool())
        {
            return false;
        }

        // the tab bar paints itself (the event sent on, past this filter),
        // then the bar goes on top, still inside the paint event
        QObject* const outer = m_painting;
        m_painting = tabs;
        QCoreApplication::sendEvent(tabs, event);
        m_painting = outer;
        paintAccent(tabs, current);
        return true;
    }

  private:
    static void paintAccent(QTabBar* tabs, int current)
    {
        QPainter painter(tabs);
        // not under the scroll buttons, which Qt keeps the tabs from too
        QRegion clip(tabs->rect());
        for (const QToolButton* button : tabs->findChildren<QToolButton*>(Qt::FindDirectChildrenOnly))
        {
            if (button->isVisible())
            {
                clip -= button->geometry();
            }
        }
        painter.setClipRegion(clip);
        AppTheme::paintTabAccent(painter, QRectF(tabs->tabRect(current)));
    }

    // the tab bar whose paint event this filter is sending on
    QObject* m_painting = nullptr;
};

// Fusion, with the item view and tool button rules the old Modern theme had:
// no dotted focus rectangles (a focused control shows an accent border, from
// the style sheet), and a selected row drawn as a tint of the accent with its
// text left in its own color rather than a solid bar.
class AppProxyStyle final : public QProxyStyle
{
  public:
    using QProxyStyle::QProxyStyle;

    int pixelMetric(PixelMetric metric, const QStyleOption* option, const QWidget* widget) const override
    {
        // Both layouts of a checkable item read the focus frame margin with
        // the item's option, as the space either side of the box: the
        // sheet's centers its box in margin + box + margin, so the margin
        // is the inset. Fusion starts the text after its own box width and
        // the same margins; that width is what puts the text the gap after
        // the sheet's box. (Fusion's box, which the sheet clips out, stays
        // inside the sheet's.)
        if (isLabeledCheckItem(option))
        {
            if (metric == PM_FocusFrameHMargin)
            {
                return kItemCheckInset - 1;
            }
            if (metric == PM_IndicatorWidth)
            {
                return kItemCheckGap + kItemCheckBox - kItemCheckInset - kItemTextMargin;
            }
        }
        return QProxyStyle::pixelMetric(metric, option, widget);
    }

    QSize sizeFromContents(ContentsType type, const QStyleOption* option, const QSize& contentsSize,
                           const QWidget* widget) const override
    {
        // a push button drawn as the lobby's (see paintPushButton): the
        // header's and the lobby's buttons' height, the text padded as theirs
        if (type == CT_PushButton)
        {
            if (const auto* button = qstyleoption_cast<const QStyleOptionButton*>(option))
            {
                const QFontMetrics metrics(widget != nullptr ? widget->font() : QApplication::font());
                int width = contentsSize.width() + 2 * kPushButtonPadding + 2;
                if (!button->icon.isNull())
                {
                    // QPushButton counts 4 between the icon and the text
                    width += kPushButtonContentGap - 4;
                }
                if (!button->text.isEmpty())
                {
                    width = std::max(width, kPushButtonMinWidth);
                }
                const int height = std::max(kPushButtonHeight, std::max(contentsSize.height(), metrics.height()) + 12 +
                                                                   LobbyTheme::buttonLip(kPushButtonHeight));
                return QSize(width, height);
            }
        }

        QSize size = QProxyStyle::sizeFromContents(type, option, contentsSize, widget);
        if (type == CT_ItemViewItem)
        {
            const auto* item = qstyleoption_cast<const QStyleOptionViewItem*>(option);
            // widget is the view; "checkRows" evens out a tree that mixes
            // checkable items with plain sections (the cheats)
            if (item != nullptr && ((item->features & QStyleOptionViewItem::HasCheckIndicator) ||
                                    (widget != nullptr && widget->property("checkRows").toBool())))
            {
                size.setHeight(std::max(size.height(), kCheckRowHeight));
            }
            // a combo box's list: rows as roomy as a menu's
            if (item != nullptr && isComboList(widget))
            {
                size.setHeight(std::max(size.height(), item->fontMetrics.height() + 2 * kComboRowPadding));
            }
        }
        return size;
    }

    void drawPrimitive(PrimitiveElement element, const QStyleOption* option, QPainter* painter,
                       const QWidget* widget) const override
    {
        if (element == PE_FrameFocusRect || element == PE_PanelItemViewRow)
        {
            return;
        }

        if (element == PE_PanelItemViewItem)
        {
            if (const auto* item = qstyleoption_cast<const QStyleOptionViewItem*>(option))
            {
                // see ItemCoat
                const bool checkItem = item->features & QStyleOptionViewItem::HasCheckIndicator;
                if (checkItem && s_inItemControl && s_skipItemCoat)
                {
                    return;
                }
                const bool bothCoats = checkItem && !s_inItemControl;
                if (bothCoats)
                {
                    s_sheetCoated = { widget, item->rect };
                }
                const auto coat = [bothCoats](const QColor& color) { return bothCoats ? twoCoats(color) : color; };

                if (item->features & QStyleOptionViewItem::Alternate)
                {
                    const QBrush alternate = item->palette.brush(QPalette::AlternateBase);
                    painter->fillRect(item->rect, alternate.style() == Qt::SolidPattern ? QBrush(coat(alternate.color())) : alternate);
                }
                if (item->state & State_Selected)
                {
                    const QColor selection = item->palette.color(QPalette::Highlight);
                    painter->fillRect(item->rect, coat(isAppAccent(selection) ? AppTheme::tokens().accentTint : selection));
                }
                else if (item->state & State_MouseOver)
                {
                    painter->fillRect(item->rect, coat(AppTheme::tokens().tint));
                }
                return;
            }
        }

        // a tool button shows no box until it's hovered, pressed or on
        if (element == PE_PanelButtonTool && !(option->state & (State_MouseOver | State_Sunken | State_On)))
        {
            return;
        }

        QProxyStyle::drawPrimitive(element, option, painter, widget);
    }

    void drawControl(ControlElement element, const QStyleOption* option, QPainter* painter,
                     const QWidget* widget) const override
    {
        // A push button no style sheet boxes reaches here whole (CE_PushButton)
        // or, when a sheet gives it a color, as its bevel (the sheet then
        // draws its label into SE_PushButtonContents, which is off the button:
        // the label is drawn here with the bevel).
        if (element == CE_PushButton || element == CE_PushButtonBevel)
        {
            if (const auto* button = qstyleoption_cast<const QStyleOptionButton*>(option))
            {
                // (a sheet rule with padding and no border still has its own
                // label drawn, in its padding: then the label is left to it)
                const bool labelToo = element == CE_PushButton ||
                                      ((widget == nullptr || !widget->inherits("QCommandLinkButton")) &&
                                       labelLeftToStyle(button, widget));
                paintPushButton(button, painter, widget, labelToo);
                return;
            }
        }

        if (element == CE_ItemViewItem)
        {
            if (const auto* item = qstyleoption_cast<const QStyleOptionViewItem*>(option))
            {
                QStyleOptionViewItem copy(*item);
                copy.state &= ~State_HasFocus;
                // the tint is light: the text keeps its own color on it
                if (isAppAccent(copy.palette.color(QPalette::Highlight)))
                {
                    for (const QPalette::ColorGroup group : { QPalette::Active, QPalette::Inactive, QPalette::Disabled })
                    {
                        copy.palette.setBrush(group, QPalette::HighlightedText, copy.palette.brush(group, QPalette::Text));
                    }
                }
                // see ItemCoat: the sheet's pass painted this row's background
                const bool coated = (item->features & QStyleOptionViewItem::HasCheckIndicator) &&
                                    s_sheetCoated.widget == widget && s_sheetCoated.rect == item->rect;
                s_sheetCoated = {};
                const bool wasInItemControl = s_inItemControl;
                const bool wasSkippingCoat = s_skipItemCoat;
                s_inItemControl = true;
                s_skipItemCoat = coated;
                QProxyStyle::drawControl(element, &copy, painter, widget);
                s_inItemControl = wasInItemControl;
                s_skipItemCoat = wasSkippingCoat;
                return;
            }
        }
        QProxyStyle::drawControl(element, option, painter, widget);
    }

    QIcon standardIcon(StandardPixmap standardIcon, const QStyleOption* option, const QWidget* widget) const override
    {
        switch (standardIcon)
        {
        case SP_MessageBoxInformation:
        case SP_MessageBoxWarning:
        case SP_MessageBoxCritical:
        case SP_MessageBoxQuestion:
            return QIcon(new MessageBoxIconEngine(standardIcon));
        default:
            return QProxyStyle::standardIcon(standardIcon, option, widget);
        }
    }

    int styleHint(StyleHint hint, const QStyleOption* option, const QWidget* widget,
                  QStyleHintReturn* returnData) const override
    {
        // no icons on dialog buttons, and no underlined mnemonics (as the
        // native Windows styles show them, until Alt is held; the lobby never does)
        if (hint == SH_DialogButtonBox_ButtonsHaveIcons || hint == SH_UnderlineShortcut)
        {
            return 0;
        }
        // the native Windows styles' 1px under the menu bar, so the main
        // window's header sits where it always has
        if (hint == SH_MainWindow_SpaceBelowMenuBar)
        {
            return 1;
        }
        // A combo box's list drops down below it (above it only where the
        // screen has no room), as the lobby's game picker does. Fusion's
        // menu opens over the box, lined up on the current item, so it went
        // up or down with the selection, and a long one ran off the screen.
        if (hint == SH_ComboBox_Popup)
        {
            return 0;
        }
        // Let Qt position the handle and continue dragging from the click.
        if ((hint == SH_Slider_AbsoluteSetButtons || hint == SH_Slider_PageSetButtons) &&
            widget && hasMark(widget, "clickToSet"))
        {
            const int buttons = QProxyStyle::styleHint(hint, option, widget, returnData);
            return hint == SH_Slider_AbsoluteSetButtons ? buttons | Qt::LeftButton : buttons & ~int(Qt::LeftButton);
        }
        return QProxyStyle::styleHint(hint, option, widget, returnData);
    }

    // A disabled item's icon fades with its text (Fusion's own grey version of
    // a dark line icon stays as dark as an enabled one: in a menu, a disabled
    // Shutdown looked enabled but for its label).
    QPixmap generatedIconPixmap(QIcon::Mode mode, const QPixmap& pixmap, const QStyleOption* option) const override
    {
        if (mode == QIcon::Disabled && !pixmap.isNull())
        {
            QPixmap faded(pixmap.size());
            faded.setDevicePixelRatio(pixmap.devicePixelRatio());
            faded.fill(Qt::transparent);
            QPainter painter(&faded);
            painter.setOpacity(0.38);
            painter.drawPixmap(0, 0, pixmap);
            painter.end();
            return faded;
        }
        return QProxyStyle::generatedIconPixmap(mode, pixmap, option);
    }

    QRect subElementRect(SubElement element, const QStyleOption* option, const QWidget* widget) const override
    {
        // a push button's label is drawn with its bevel (drawControl): the
        // label a style sheet would add goes nowhere
        if (element == SE_PushButtonContents && qstyleoption_cast<const QStyleOptionButton*>(option) != nullptr &&
            (widget == nullptr || !widget->inherits("QCommandLinkButton")))
        {
            s_labelProbeAnswered = true;
            return QRect(-32000, -32000, 1, 1);
        }
        return QProxyStyle::subElementRect(element, option, widget);
    }

  private:
    // Whether the widget's style (a style sheet's, over this one) asks this
    // style where the button's label goes: it does when no rule gives the
    // button a box, and then the label is drawn here with the bevel.
    static bool labelLeftToStyle(const QStyleOptionButton* button, const QWidget* widget)
    {
        if (widget == nullptr)
        {
            return true;
        }
        s_labelProbeAnswered = false;
        widget->style()->subElementRect(SE_PushButtonContents, button, widget);
        const bool answered = s_labelProbeAnswered;
        s_labelProbeAnswered = false;
        return answered;
    }

    // A push button as the lobby's raised button (LobbyTheme::paintButton):
    // kind="primary" and the default the code chose (unless kind="secondary";
    // see DefaultButtonWatcher) are primary, kind="ghost" and a flat button
    // ghost (no box until hovered), kind="danger" danger, the rest secondary.
    // The focus ring and the content are the lobby's
    // (LobbyTheme::paintButtonContent); a theme icon (a line drawing) takes
    // the label's color.
    void paintPushButton(const QStyleOptionButton* button, QPainter* painter, const QWidget* widget, bool label) const
    {
        const Tokens& t = AppTheme::tokens();
        const QString kind = widget != nullptr ? widget->property("kind").toString() : QString();
        const bool enabled = button->state & State_Enabled;
        const bool hover = enabled && (button->state & State_MouseOver);
        const bool down = enabled && (button->state & (State_Sunken | State_On));
        // a ghost (and a flat button) shows no box until it's hovered
        const bool ghost = kind == QLatin1String("ghost") || ((button->features & QStyleOptionButton::Flat) && kind.isEmpty());
        const bool isDefault = button->features & QStyleOptionButton::DefaultButton;
        const auto* pushButton = qobject_cast<const QPushButton*>(widget);
        const bool codeDefault =
            pushButton != nullptr ? DefaultButtonWatcher::drawnAsDefault(pushButton, isDefault) : isDefault;
        LobbyTheme::ButtonKind look = LobbyTheme::ButtonKind::Secondary;
        int lip = LobbyTheme::buttonLip(button->rect.height());
        if (ghost)
        {
            look = LobbyTheme::ButtonKind::Ghost;
            lip = 0;
        }
        else if (kind == QLatin1String("danger"))
        {
            look = LobbyTheme::ButtonKind::Danger;
            lip = 0;
        }
        else if (kind == QLatin1String("primary") || (kind != QLatin1String("secondary") && codeDefault))
        {
            look = LobbyTheme::ButtonKind::Primary;
        }

        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        const QRectF outer = QRectF(button->rect).adjusted(0.5, 0.5, -0.5, -0.5);
        QColor ink;
        QRectF face = outer;
        if (ghost && !hover && !down)
        {
            ink = enabled ? t.ink2 : t.faint;
        }
        else
        {
            face = LobbyTheme::paintButton(*painter, outer, t, look, enabled, hover, down, LobbyTheme::kButtonRadius,
                                           lip, false, &ink);
        }
        if ((button->state & State_HasFocus) && (button->state & State_KeyboardFocusChange))
        {
            // dotted in the label's color, so it shows on a primary's fill too
            painter->setBrush(Qt::NoBrush);
            painter->setPen(QPen(ink, 1.0, Qt::DotLine));
            painter->drawRoundedRect(face.adjusted(2, 2, -2, -2), LobbyTheme::kButtonRadius - 2, LobbyTheme::kButtonRadius - 2);
        }

        if (label)
        {
            QPixmap icon;
            if (!button->icon.isNull())
            {
                const qreal ratio = painter->device() != nullptr ? painter->device()->devicePixelRatioF() : 1.0;
                icon = button->icon.pixmap(button->iconSize, ratio, enabled ? QIcon::Normal : QIcon::Disabled,
                                           (button->state & State_On) ? QIcon::On : QIcon::Off);
                if (!button->icon.name().isEmpty() && !icon.isNull())
                {
                    QImage image = icon.toImage().convertToFormat(QImage::Format_ARGB32_Premultiplied);
                    QPainter tint(&image);
                    tint.setCompositionMode(QPainter::CompositionMode_SourceIn);
                    tint.fillRect(QRect(QPoint(0, 0), image.size()), ink);
                    tint.end();
                    icon = QPixmap::fromImage(image);
                }
            }
            // (a menu's arrow sits at the right: the content keeps clear of it)
            QRectF content = face;
            if (button->features & QStyleOptionButton::HasMenu)
            {
                content.setRight(content.right() - 14);
            }
            LobbyTheme::paintButtonContent(*painter, content, icon, withoutMnemonic(button->text),
                                           widget != nullptr ? widget->font() : painter->font(), ink,
                                           kPushButtonContentGap, 8);
        }
        painter->restore();
    }

    // The application's own selection color (as opposed to one a widget or
    // its style sheet picked), which is drawn as the tint.
    static bool isAppAccent(const QColor& color)
    {
        return color.rgba() == AppTheme::tokens().accent.rgba();
    }

    // The list a combo box drops down (its view, in Qt's popup container).
    static bool isComboList(const QWidget* widget)
    {
        return widget != nullptr && widget->parentWidget() != nullptr &&
               widget->parentWidget()->inherits("QComboBoxPrivateContainer");
    }

    // An item with a check box and text. (One with only a box, like a list
    // row holding a widget of its own, keeps Qt's spacing: the widget sits
    // where the text would.)
    static bool isLabeledCheckItem(const QStyleOption* option)
    {
        const auto* item = qstyleoption_cast<const QStyleOptionViewItem*>(option);
        return item != nullptr && (item->features & QStyleOptionViewItem::HasCheckIndicator) &&
               (item->features & QStyleOptionViewItem::HasDisplay);
    }
};

// Message boxes and input dialogs, fitted as they show to the lobby's
// dialogs: no button narrower than the lobby's (kDialogButtonMinWidth) nor
// than its own label, and an input dialog given the lobby's margins and room
// for its field. (A style sheet's min-width can't do the buttons: it becomes
// the widget's minimum, which lets QMessageBox squeeze a long label below its
// text.) Fixed before the box lays itself out, so its size takes it in.
constexpr int kDialogButtonMinWidth = 80;
constexpr int kInputDialogMinWidth = 340;

class DialogFitter final : public QObject
{
  public:
    using QObject::QObject;

  protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (event->type() != QEvent::Show || !watched->isWidgetType())
        {
            return false;
        }
        auto* box = qobject_cast<QMessageBox*>(watched);
        auto* input = qobject_cast<QInputDialog*>(watched);
        if (box == nullptr && input == nullptr)
        {
            return false;
        }

        for (QPushButton* button : static_cast<QWidget*>(watched)->findChildren<QPushButton*>())
        {
            button->setMinimumWidth(std::max(kDialogButtonMinWidth, button->sizeHint().width()));
        }
        if (input != nullptr)
        {
            if (QLayout* layout = input->layout())
            {
                layout->setContentsMargins(16, 14, 16, 14);
                layout->setSpacing(10);
            }
            input->setMinimumWidth(std::max(input->minimumWidth(), kInputDialogMinWidth));
        }
        return false;
    }
};

QApplication* s_app = nullptr;
bool s_initialized = false;
bool s_applying = false;
AppTheme::Appearance s_appearance = AppTheme::Appearance::System;
bool s_dark = false;
// The platform's palette before ours replaced it: System's light or dark
// where Qt can't name the color scheme (before 6.5).
QPalette s_systemPalette;
QString s_fallbackIconTheme;

// The lobby's own light or dark choice from before the themes were one.
const char* const kOldLobbyThemeSetting = "RollbackLobby/Theme";

bool systemIsDark(void)
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    const Qt::ColorScheme scheme = QGuiApplication::styleHints()->colorScheme();
    if (scheme != Qt::ColorScheme::Unknown)
    {
        return scheme == Qt::ColorScheme::Dark;
    }
#endif
    return s_systemPalette.color(QPalette::Window).value() < 128;
}

// The native title bars (and anything else the platform draws) follow the
// appearance: an explicit Dark or Light, or the system's for System.
void requestColorScheme(AppTheme::Appearance appearance)
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
    QStyleHints* hints = QGuiApplication::styleHints();
    switch (appearance)
    {
    case AppTheme::Appearance::Dark:
        hints->setColorScheme(Qt::ColorScheme::Dark);
        break;
    case AppTheme::Appearance::Light:
        hints->setColorScheme(Qt::ColorScheme::Light);
        break;
    case AppTheme::Appearance::System:
        hints->unsetColorScheme();
        break;
    }
#else
    Q_UNUSED(appearance);
#endif
}

bool resolveDark(AppTheme::Appearance appearance)
{
    switch (appearance)
    {
    case AppTheme::Appearance::Dark:
        return true;
    case AppTheme::Appearance::Light:
        return false;
    case AppTheme::Appearance::System:
        break;
    }
    return systemIsDark();
}

QPalette buildPalette(const Tokens& t)
{
    QPalette palette;
    const auto all = [&palette](QPalette::ColorRole role, const QColor& color) {
        for (const QPalette::ColorGroup group : { QPalette::Active, QPalette::Inactive, QPalette::Disabled })
        {
            palette.setColor(group, role, color);
        }
    };

    all(QPalette::Window, t.bg);
    all(QPalette::WindowText, t.ink);
    all(QPalette::Base, t.well);
    all(QPalette::AlternateBase, t.panelB);
    all(QPalette::ToolTipBase, t.panel2);
    all(QPalette::ToolTipText, t.ink);
    all(QPalette::PlaceholderText, t.muted);
    all(QPalette::Text, t.ink);
    all(QPalette::Button, t.panel2);
    all(QPalette::ButtonText, t.ink);
    all(QPalette::BrightText, QColor(Qt::white));
    all(QPalette::Light, t.dark ? t.raise.lighter(125) : QColor(Qt::white));
    all(QPalette::Midlight, t.raise);
    all(QPalette::Mid, t.line2);
    all(QPalette::Dark, t.dark ? t.well : t.line2.darker(115));
    all(QPalette::Shadow, t.dark ? QColor(Qt::black) : t.faint);
    all(QPalette::Highlight, t.accent);
    all(QPalette::HighlightedText, t.onAccent);
    all(QPalette::Link, t.accentInk);
    all(QPalette::LinkVisited, t.accentInk);
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
    all(QPalette::Accent, t.accent);
#endif

    palette.setColor(QPalette::Disabled, QPalette::WindowText, t.faint);
    palette.setColor(QPalette::Disabled, QPalette::Text, t.faint);
    palette.setColor(QPalette::Disabled, QPalette::ButtonText, t.faint);
    palette.setColor(QPalette::Disabled, QPalette::PlaceholderText, t.faint);
    palette.setColor(QPalette::Disabled, QPalette::Highlight, t.line2);
    palette.setColor(QPalette::Disabled, QPalette::HighlightedText, t.muted);
    return palette;
}

QString displayFamily(void)
{
    // registers the bundled face on first use
    const QString family = LobbyTheme::pixelFont(14).families().value(0);
    return family.isEmpty() ? QString() : QStringLiteral("\"%1\", ").arg(family);
}

QString buildStyleSheet(const Tokens& t)
{
    // Every value comes from the tokens. A window with a style sheet of its
    // own (the lobby, Settings, Replays, the main window's chrome) overrides
    // whatever it sets itself, whatever the selectors here: a widget's own
    // and its parents' sheets always outrank the application's. So a rule
    // here reaches into those windows only through properties they never
    // set, and such rules are kept to what can't change their layout.
    QString qss = QStringLiteral(R"(
        QToolTip { background-color: @panel2; color: @ink; border: 1px solid @line2; padding: 3px 6px; }

        /* ---- menus: the lobby's ---- */
        QMenu { background-color: @panel2; border: 1px solid @line2; padding: 4px 0; }
        QMenu::item { padding: 6px 22px 6px 22px; color: @ink2; background: transparent; }
        QMenu::item:selected { background-color: @raise; color: @ink; }
        QMenu::item:disabled { color: @faint; }
        QMenu::separator { height: 1px; background: @line; margin: 3px 0; }
        QMenu::indicator { width: 12px; height: 12px; left: 6px; }
        /* off the menu's edge; a checked item that has an icon: the icon boxed in the accent */
        QMenu::icon { left: 6px; }
        QMenu::icon:checked { background: @accentTint; border: 1px solid @accent; border-radius: 4px; }
        /* the old native menu bar's metrics, so the window below it doesn't move */
        QMenuBar { background-color: @bg; color: @ink; padding: 0; spacing: 0; }
        QMenuBar::item { background: transparent; padding: 8px 17px; border-radius: 5px; }
        QMenuBar::item:selected { background-color: @tint; color: @ink; }
        QMenuBar::item:pressed { background-color: @raise; color: @ink; }

        /* ---- text roles ---- */
        QLabel[role="ink2"] { color: @ink2; }
        QLabel[role="heading"] { color: @heading; }
        QLabel[role="muted"] { color: @muted; }
        QLabel[role="faint"] { color: @faint; }
        QLabel[role="ok"] { color: @ok; }
        QLabel[role="warn"] { color: @warn; }
        QLabel[role="bad"] { color: @bad; }
        QLabel[role="accent"] { color: @accentInk; }
        QLabel[role="title"] { color: @ink; font-family: @display; font-size: 20px; font-weight: bold; }
        QLabel[role="section"] { color: @heading; font-family: @display; font-size: 14px; font-weight: bold; }

        /* ---- panels ---- */
        QFrame[card="true"] { background-color: @panel; border: 1px solid @line; border-radius: 10px; }
        QFrame[card="warn"] { background-color: @warnTint; border: 1px solid @warnEdge; border-radius: 8px; }
        QScrollArea { background: transparent; border: none; }
        QSplitter::handle { background: transparent; }
        QSplitter::handle:hover { background: @tint; border-radius: 3px; }
        QStatusBar { background-color: @panelB; border-top: 1px solid @line; color: @muted; }
        QStatusBar::item { border: none; }
        QToolBar { background: @bg; border: none; spacing: 2px; padding: 2px; }

        /* ---- scroll bars ---- */
        QScrollBar:vertical { background: transparent; width: 10px; margin: 2px 1px; }
        QScrollBar:horizontal { background: transparent; height: 10px; margin: 1px 2px; }
        QScrollBar::handle:vertical { background: @line2; border-radius: 4px; min-height: 24px; }
        QScrollBar::handle:horizontal { background: @line2; border-radius: 4px; min-width: 24px; }
        QScrollBar::handle:hover { background: @faint; }
        QScrollBar::add-line, QScrollBar::sub-line { width: 0; height: 0; }
        QScrollBar::add-page, QScrollBar::sub-page { background: transparent; }
        /* where two scroll bars meet: nothing, as the bars have no track */
        QAbstractScrollArea::corner { background: transparent; border: none; }

        /* ---- push buttons: none here. AppProxyStyle draws every push button
           no sheet gives a box of its own as the lobby's raised button
           (LobbyTheme::paintButton): primary for the default the code chose
           and kind="primary", secondary, kind="ghost" and kind="danger", flat as
           ghost. A rule giving them a border or background would take that
           back. ---- */
        QPushButton::menu-indicator {
            image: url(@chevron); width: 10px; height: 10px;
            subcontrol-origin: padding; subcontrol-position: center right; right: 4px;
        }

        /* the lobby's chips and segmented controls */
        QPushButton[chip="true"] {
            min-height: 22px; max-height: 22px; padding: 0 9px; border-radius: 6px;
            border: 1px solid @line2; background: transparent; color: @muted;
        }
        QPushButton[chip="true"]:hover { color: @ink; }
        QPushButton[chip="true"]:checked { background-color: @raise; color: @ink; }
        QPushButton[chip="true"]:disabled { color: @faint; }
        QFrame[seg="true"] { background-color: @well; border: 1px solid @line2; border-radius: 9px; }
        QPushButton[seg="true"] {
            min-height: 26px; padding: 0 11px; border: 1px solid transparent; border-radius: 6px;
            background: transparent; color: @muted;
        }
        QPushButton[seg="true"]:hover { color: @ink; }
        QPushButton[seg="true"]:disabled { color: @faint; }
        /* last: one that can't be changed still shows which is picked */
        QPushButton[seg="true"]:checked { background-color: @accentTint; color: @ink; border-color: @accent; }
        QPushButton[seg="true"]:checked:disabled { color: @muted; border-color: @line2; }

        /* a value set by clicking (a key or button binding): an input's well,
           the way Settings shows shortcuts; listed after :default and kind so
           a focused binding doesn't take the primary look */
        QPushButton[kind="field"], QPushButton[kind="field"]:default, QPushButton[kind="field"]:pressed,
        QPushButton[kind="field"]:checked {
            color: @ink; background: @well; border: 1px solid @line2; border-radius: 6px; padding: 4px 10px;
        }
        QPushButton[kind="field"]:hover, QPushButton[kind="field"]:default:hover { background: @well; border-color: @faint; }
        QPushButton[kind="field"]:focus, QPushButton[kind="field"]:checked { border-color: @accent; }
        QPushButton[kind="field"]:pressed, QPushButton[kind="field"]:default:pressed { background: @tint; }
        QPushButton[kind="field"]:disabled { color: @faint; background: @panel2; border-color: @line; }

        /* a message box's detail under its message, quieter; its buttons' widths: DialogFitter */
        QMessageBox QLabel#qt_msgbox_informativelabel { color: @muted; }

        /* ---- tool buttons: no box until hovered ---- */
        QToolButton {
            color: @ink; background-color: transparent; border: 1px solid transparent;
            border-radius: 6px; padding: 3px;
        }
        QToolButton:hover { background-color: @tint; border-color: @line2; }
        QToolButton:pressed { background-color: @raise; border-color: @line2; }
        QToolButton:checked { background-color: @accentTint; border-color: @accent; }
        QToolButton:focus { border-color: @accent; }
        QToolButton:disabled { color: @faint; }
        QToolButton[popupMode="1"] { padding-right: 16px; }
        QToolButton::menu-button { border: none; width: 14px; }
        QToolButton::menu-arrow, QToolButton::menu-indicator { image: url(@chevron); width: 10px; height: 10px; }
        QToolButton::menu-indicator { subcontrol-origin: padding; subcontrol-position: bottom right; }
        QToolButton[kind="primary"] { color: @onAccent; background-color: @primaryFill; border-color: @accentLo; }
        QToolButton[kind="primary"]:hover { background-color: @accentHi; }
        QToolButton[kind="secondary"] { background-color: @chromeB; border-color: @chromeBorder; }
        QToolButton[kind="secondary"]:hover { background-color: @chromeHover; }
        QToolButton[kind="danger"] { color: @bad; border-color: @badEdge; }
        QToolButton[kind="danger"]:hover { background-color: @badTint; border-color: @bad; }
        QTabBar QToolButton { background-color: @panel2; border: 1px solid @line; border-radius: 5px; }

        /* ---- inputs: wells ---- */
        QLineEdit {
            background-color: @well; color: @ink; border: 1px solid @line2; border-radius: 6px;
            padding: 4px 8px; selection-background-color: @accent; selection-color: @onAccent;
        }
        QLineEdit:focus { border-color: @accent; }
        QLineEdit:read-only { background-color: @panel2; }
        QLineEdit:disabled { color: @faint; background-color: @panel2; border-color: @line; }

        QAbstractSpinBox {
            background-color: @well; color: @ink; border: 1px solid @line2; border-radius: 6px;
            padding: 3px 22px 3px 8px; selection-background-color: @accent; selection-color: @onAccent;
        }
        QAbstractSpinBox:focus { border-color: @accent; }
        QAbstractSpinBox:disabled { color: @faint; background-color: @panel2; border-color: @line; }
        QAbstractSpinBox::up-button, QAbstractSpinBox::down-button {
            subcontrol-origin: border; width: 20px; border: none; background: transparent;
        }
        QAbstractSpinBox::up-button { subcontrol-position: top right; border-top-right-radius: 6px; }
        QAbstractSpinBox::down-button { subcontrol-position: bottom right; border-bottom-right-radius: 6px; }
        QAbstractSpinBox::up-button:hover, QAbstractSpinBox::down-button:hover { background: @tint; }
        QAbstractSpinBox::up-button:pressed, QAbstractSpinBox::down-button:pressed { background: @raise; }
        QAbstractSpinBox::up-arrow { image: url(@chevronUp); width: 10px; height: 10px; }
        QAbstractSpinBox::down-arrow { image: url(@chevron); width: 10px; height: 10px; }

        QComboBox {
            background-color: @well; color: @ink; border: 1px solid @line2; border-radius: 6px;
            padding: 3px 8px 3px 9px;
        }
        QComboBox:focus, QComboBox:on { border-color: @accent; }
        QComboBox:disabled { color: @faint; background-color: @panel2; border-color: @line; }
        QComboBox::drop-down { border: none; width: 20px; }
        QComboBox::down-arrow { image: url(@chevron); width: 12px; height: 12px; }
        QComboBox QAbstractItemView, QListView#qt_completer_popup, QCompleter QAbstractItemView {
            background-color: @panel2; color: @ink; border: 1px solid @line2; border-radius: 0; outline: 0;
            selection-background-color: @accentTint; selection-color: @ink;
        }
        /* the list a combo box drops down (AppProxyStyle: below the box, menu-high rows) */
        QComboBox QAbstractItemView { padding: 3px; }
        QFrame#EditableComboPopup { border: none; padding: 0; }
        QFrame#EditableComboPopup QLineEdit { padding: 1px 6px; }
        QLabel#EditableComboError {
            background-color: @panel2; color: @bad; border: 1px solid @line2; border-top: none; padding: 5px 8px;
        }

        QTextEdit, QPlainTextEdit {
            background-color: @well; color: @ink; border: 1px solid @line2; border-radius: 6px;
            selection-background-color: @accent; selection-color: @onAccent;
        }
        QTextEdit:focus, QPlainTextEdit:focus { border-color: @accent; }

        QLineEdit[state="error"], QAbstractSpinBox[state="error"], QComboBox[state="error"],
        QTextEdit[state="error"], QPlainTextEdit[state="error"] { border-color: @bad; }

        /* ---- check boxes, radio buttons, group boxes ---- */
        QCheckBox, QRadioButton { spacing: 8px; }
        QCheckBox::indicator, QGroupBox::indicator {
            width: 16px; height: 16px; border: 1px solid @line2; border-radius: 4px; background: @well;
        }
        QRadioButton::indicator { width: 16px; height: 16px; border: 1px solid @line2; border-radius: 8px; background: @well; }
        QCheckBox::indicator:hover, QGroupBox::indicator:hover, QRadioButton::indicator:hover,
        QCheckBox::indicator:focus, QRadioButton::indicator:focus { border-color: @accent; }
        QCheckBox::indicator:checked, QGroupBox::indicator:checked {
            background: @accent; border-color: @accent; image: url(@check);
        }
        QCheckBox::indicator:indeterminate { background: @accent; border-color: @accent; image: url(@dash); }
        QRadioButton::indicator:checked {
            border-color: @accent;
            background: qradialgradient(cx:0.5, cy:0.5, radius:0.5, fx:0.5, fy:0.5,
                stop:0 @onAccent, stop:0.34 @onAccent, stop:0.42 @accent, stop:1 @accent);
        }
        QCheckBox::indicator:disabled, QGroupBox::indicator:disabled, QRadioButton::indicator:disabled {
            background: @panel2; border-color: @line;
        }
        QCheckBox::indicator:checked:disabled, QGroupBox::indicator:checked:disabled,
        QCheckBox::indicator:indeterminate:disabled { background: @line2; border-color: @line2; }
        QRadioButton::indicator:checked:disabled {
            border-color: @line2;
            background: qradialgradient(cx:0.5, cy:0.5, radius:0.5, fx:0.5, fy:0.5,
                stop:0 @panel2, stop:0.34 @panel2, stop:0.42 @line2, stop:1 @line2);
        }

        /* the title on the frame's top line, centered on it like a fieldset's
           legend: the top margin is half the title's 20px box, and a title
           without a background has the line broken behind it (one with
           "background: transparent" doesn't). Its text starts 13px in, where
           the rows of a layout with 8px margins start. */
        QGroupBox {
            border: 1px solid @line; border-radius: 9px; margin-top: 10px; padding: 6px 4px 4px 4px;
        }
        QGroupBox::title {
            subcontrol-origin: margin; subcontrol-position: top left; left: 9px; padding: 0 2px;
            color: @heading;
        }

        /* ---- tabs: the lobby chat's ---- */
        /* square under the first tab, so a selected first tab and the pane read
           as one surface (a rounded corner there left a notch beside the tab);
           square with another tab current too, where the row of tabs starts,
           so the pane keeps one shape */
        QTabWidget::pane {
            border: 1px solid @line; border-radius: 9px; border-top-left-radius: 0; background-color: @panel; top: -1px;
        }
        QTabBar::tab {
            color: @muted; background: transparent; border: 1px solid transparent; border-bottom: none;
            border-top-left-radius: 7px; border-top-right-radius: 7px; padding: 6px 12px; margin-right: 2px;
        }
        QTabBar::tab:hover { color: @ink; background: @tint; }
        /* (its fill inside the borders: at 125% the fill's last partial row
           covered the pane's left edge beside the tab, a notch in the line;
           the accent bar across its top is TabAccentPainter's, which a sheet
           styling tabs of its own leaves to it too) */
        QTabBar::tab:selected { color: @ink; background: @panel; border-color: @line; background-clip: padding; }
        QTabBar::tab:disabled { color: @faint; }

        /* ---- item views: wells, headers in panel2 ---- */
        QAbstractItemView {
            background-color: @well; color: @ink; border: 1px solid @line2; border-radius: 6px;
            alternate-background-color: @panelB; outline: 0;
        }
        QAbstractItemView:disabled { color: @faint; }
        /* an item's check box (a cheat, a cheat's option): the check boxes' look;
           AppProxyStyle sizes and spaces its row (kItemCheck*) */
        QAbstractItemView::indicator {
            width: @itemCheck; height: @itemCheck; border: 1px solid @line2; border-radius: 4px; background: @well;
        }
        QAbstractItemView::indicator:hover { border-color: @accent; }
        QAbstractItemView::indicator:checked { background: @accent; border-color: @accent; image: url(@check); }
        QAbstractItemView::indicator:indeterminate { background: @accent; border-color: @accent; image: url(@dash); }
        QAbstractItemView::indicator:disabled { background: @panel2; border-color: @line; }
        QAbstractItemView::indicator:checked:disabled { background: @line2; border-color: @line2; }
        QTableView { gridline-color: @line; }
        QHeaderView { background-color: @panel2; border: none; }
        QHeaderView::section {
            background-color: @panel2; color: @muted; border: none;
            border-bottom: 1px solid @line; border-right: 1px solid @line; padding: 4px 8px;
        }
        QHeaderView::section:hover { color: @ink2; }
        QHeaderView::down-arrow, QHeaderView::up-arrow {
            width: 12px; height: 12px; subcontrol-origin: padding; subcontrol-position: center right; right: 2px;
        }
        QHeaderView::down-arrow { image: url(@chevron); }
        QHeaderView::up-arrow { image: url(@chevronUp); }
        QTableCornerButton::section { background-color: @panel2; border: none; border-bottom: 1px solid @line; }

        /* ---- sliders and progress ---- */
        /* room for the handle, which stands 6px past the 4px groove either side:
           at Fusion's 15px a slider laid out at its own height lost the handle's top row */
        QSlider:horizontal { min-height: 20px; }
        QSlider:vertical { min-width: 20px; }
        QSlider::groove:horizontal { height: 4px; background: @line2; border-radius: 2px; }
        QSlider::groove:vertical { width: 4px; background: @line2; border-radius: 2px; }
        QSlider::sub-page:horizontal, QSlider::add-page:vertical { background: @accent; border-radius: 2px; }
        QSlider::handle:horizontal, QSlider::handle:vertical {
            width: 14px; height: 14px; border-radius: 8px; background: @knob; border: 1px solid @knobEdge;
        }
        QSlider::handle:horizontal { margin: -6px 0; }
        QSlider::handle:vertical { margin: 0 -6px; }
        QSlider::handle:hover, QSlider::handle:focus { border-color: @accent; }
        QSlider::sub-page:horizontal:disabled, QSlider::add-page:vertical:disabled { background: @faint; }
        QSlider::handle:disabled { background: @panel2; border-color: @line2; }

        QProgressBar {
            background-color: @well; color: @ink; border: 1px solid @line2; border-radius: 6px; text-align: center;
        }
        /* a softer accent, so the percentage in ink reads over it in every scheme */
        QProgressBar::chunk { background-color: @chunk; border-radius: 5px; }
    )");

    const QString icons = t.dark ? QStringLiteral(":/icons/white/svg/") : QStringLiteral(":/icons/black/svg/");
    // the check on an accent box: dark where the scheme's text on the accent is
    const QString onAccentIcons = t.onAccent.lightness() < 128 ? QStringLiteral(":/icons/black/svg/")
                                                               : QStringLiteral(":/icons/white/svg/");
    const QColor knob = t.switchKnob;
    const QHash<QString, QString> values = {
        { QStringLiteral("bg"), LobbyTheme::css(t.bg) },
        { QStringLiteral("panel"), LobbyTheme::css(t.panel) },
        { QStringLiteral("panelB"), LobbyTheme::css(t.panelB) },
        { QStringLiteral("panel2"), LobbyTheme::css(t.panel2) },
        { QStringLiteral("raise"), LobbyTheme::css(t.raise) },
        { QStringLiteral("well"), LobbyTheme::css(t.well) },
        { QStringLiteral("tint"), LobbyTheme::css(t.tint) },
        { QStringLiteral("line"), LobbyTheme::css(t.line) },
        { QStringLiteral("line2"), LobbyTheme::css(t.line2) },
        { QStringLiteral("ink"), LobbyTheme::css(t.ink) },
        { QStringLiteral("ink2"), LobbyTheme::css(t.ink2) },
        { QStringLiteral("muted"), LobbyTheme::css(t.muted) },
        { QStringLiteral("faint"), LobbyTheme::css(t.faint) },
        // small display-font labels: dark-on-light makes thin strokes look
        // lighter than the same contrast on dark, so light uses full ink
        { QStringLiteral("heading"), LobbyTheme::css(t.dark ? t.ink2 : t.ink) },
        { QStringLiteral("accent"), LobbyTheme::css(t.accent) },
        { QStringLiteral("accentHi"), LobbyTheme::css(t.accentHi) },
        { QStringLiteral("accentLo"), LobbyTheme::css(t.accentLo) },
        { QStringLiteral("accentLip"), LobbyTheme::css(t.accentLip) },
        { QStringLiteral("accentTint"), LobbyTheme::css(t.accentTint) },
        { QStringLiteral("accentInk"), LobbyTheme::css(t.accentInk) },
        { QStringLiteral("primaryFill"), LobbyTheme::css(t.primaryFill) },
        { QStringLiteral("onAccent"), LobbyTheme::css(t.onAccent) },
        { QStringLiteral("secondaryLip"), LobbyTheme::css(t.secondaryLip) },
        { QStringLiteral("chromeA"), LobbyTheme::css(t.chromeA) },
        { QStringLiteral("chromeB"), LobbyTheme::css(t.chromeB) },
        { QStringLiteral("chromeBorder"), LobbyTheme::css(t.chromeBorder) },
        // LobbyTheme::paintButton's hover: the face a step lighter
        { QStringLiteral("chromeHover"), LobbyTheme::css(t.chromeA.lighter(t.dark ? 118 : 102)) },
        { QStringLiteral("ok"), LobbyTheme::css(t.ok) },
        { QStringLiteral("warn"), LobbyTheme::css(t.warn) },
        { QStringLiteral("warnTint"), LobbyTheme::css(t.warnTint) },
        { QStringLiteral("warnEdge"), LobbyTheme::css(LobbyTheme::mix(t.warn, t.line, 0.35)) },
        { QStringLiteral("bad"), LobbyTheme::css(t.bad) },
        { QStringLiteral("badEdge"), LobbyTheme::css(LobbyTheme::mix(t.bad, QColor(Qt::transparent), 0.55)) },
        { QStringLiteral("badTint"), LobbyTheme::css(LobbyTheme::mix(t.bad, QColor(Qt::transparent), 0.12)) },
        { QStringLiteral("chunk"), LobbyTheme::css(LobbyTheme::mix(t.accent, t.well, 0.4)) },
        { QStringLiteral("knob"), LobbyTheme::css(knob) },
        { QStringLiteral("knobEdge"), LobbyTheme::css(t.switchKnobEdge.alpha() > 0 ? t.switchKnobEdge : t.line2) },
        { QStringLiteral("chevron"), icons + QStringLiteral("arrow-down-s-line.svg") },
        { QStringLiteral("chevronUp"), icons + QStringLiteral("arrow-up-s-line.svg") },
        { QStringLiteral("check"), onAccentIcons + QStringLiteral("check-line.svg") },
        { QStringLiteral("dash"), onAccentIcons + QStringLiteral("subtract-line.svg") },
        { QStringLiteral("display"), displayFamily() + QStringLiteral("\"Yu Gothic UI\", sans-serif") },
        { QStringLiteral("itemCheck"), QStringLiteral("%1px").arg(kItemCheckSide) },
    };

    // @name, replaced as a whole word: no name can eat the start of a longer one
    static const QRegularExpression placeholder(QStringLiteral("@([A-Za-z][A-Za-z0-9]*)"));
    QString sheet;
    sheet.reserve(qss.size() + qss.size() / 2);
    qsizetype last = 0;
    QRegularExpressionMatchIterator it = placeholder.globalMatch(qss);
    while (it.hasNext())
    {
        const QRegularExpressionMatch match = it.next();
        sheet += QStringView(qss).mid(last, match.capturedStart() - last);
        const auto value = values.constFind(match.captured(1));
        sheet += value != values.constEnd() ? *value : match.captured(0);
        last = match.capturedEnd();
    }
    sheet += QStringView(qss).mid(last);
    return sheet;
}

void notifyWindows(void)
{
    // Every window restyles as it does when the palette changes (the ones that
    // remember what they styled compare LobbyTheme::styleKey), then repaints.
    // A sent PaletteChange reaches changeEvent(); a sent
    // ApplicationPaletteChange never does (QWidget::event only resolves the
    // palette for it).
    for (QWidget* window : QApplication::topLevelWidgets())
    {
        QEvent changed(QEvent::PaletteChange);
        QCoreApplication::sendEvent(window, &changed);
        window->update();
    }
}

void apply(void)
{
    if (s_app == nullptr || s_applying)
    {
        return;
    }
    s_applying = true;

    requestColorScheme(s_appearance);
    s_dark = resolveDark(s_appearance);

    const Tokens& t = AppTheme::tokens();
    s_app->setPalette(buildPalette(t));
    s_app->setStyleSheet(buildStyleSheet(t));

    // The icon theme is the one that reads on the background; icons Qt
    // doesn't find there (standard ones) come from the platform's.
    QIcon::setThemeName(t.dark ? QStringLiteral("white") : QStringLiteral("black"));
    QIcon::setFallbackThemeName(s_fallbackIconTheme);

    notifyWindows();
    s_applying = false;
}

void migrate(bool store)
{
    const QString stored = QString::fromStdString(CoreSettingsGetStringValue(SettingsID::GUI_Theme));
    bool recognized = false;
    s_appearance = AppTheme::fromSettingValue(stored, &recognized);
    if (recognized)
    {
        return;
    }

    // An old theme name (Modern, Native, Fusion, Fusion Warm, Fusion Dark,
    // Windows Vista, a .qss file). The lobby's own dark or light, if the
    // player picked one, was the theme they saw most; otherwise Fusion Dark
    // is Dark and every other one follows the system.
    const QString lobby = QSettings("RMG-K", "n02").value(kOldLobbyThemeSetting).toString();
    if (lobby == QLatin1String("dark"))
    {
        s_appearance = AppTheme::Appearance::Dark;
    }
    else if (lobby == QLatin1String("light"))
    {
        s_appearance = AppTheme::Appearance::Light;
    }
    else
    {
        s_appearance = stored == QLatin1String("Fusion Dark") ? AppTheme::Appearance::Dark : AppTheme::Appearance::System;
    }

    CoreSettingsSetValue(SettingsID::GUI_Theme, AppTheme::settingValue(s_appearance).toStdString());
    if (store)
    {
        CoreSettingsSave();
    }
}

} // namespace

QString AppTheme::settingValue(Appearance appearance)
{
    switch (appearance)
    {
    case Appearance::Dark:
        return QStringLiteral("Dark");
    case Appearance::Light:
        return QStringLiteral("Light");
    case Appearance::System:
        break;
    }
    return QStringLiteral("System");
}

AppTheme::Appearance AppTheme::fromSettingValue(const QString& value, bool* recognized)
{
    Appearance appearance = Appearance::System;
    bool known = true;
    if (value.compare(QLatin1String("Dark"), Qt::CaseInsensitive) == 0)
    {
        appearance = Appearance::Dark;
    }
    else if (value.compare(QLatin1String("Light"), Qt::CaseInsensitive) == 0)
    {
        appearance = Appearance::Light;
    }
    else if (value.compare(QLatin1String("System"), Qt::CaseInsensitive) != 0)
    {
        known = false;
    }

    if (recognized != nullptr)
    {
        *recognized = known;
    }
    return appearance;
}

void AppTheme::initialize(QApplication* app, bool storeMigration)
{
    if (app == nullptr)
    {
        return;
    }

    if (!s_initialized)
    {
        s_app = app;
        s_systemPalette = app->palette();
        s_fallbackIconTheme = QIcon::themeName();
        if (QStyle* fusion = QStyleFactory::create(QStringLiteral("Fusion")))
        {
            app->setStyle(new AppProxyStyle(fusion));
        }
        app->installEventFilter(new DialogFitter(app));
        app->installEventFilter(new DefaultButtonWatcher(app));
        app->installEventFilter(new TabAccentPainter(app));
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
        // System follows the operating system while the app runs.
        QObject::connect(QGuiApplication::styleHints(), &QStyleHints::colorSchemeChanged, app, [](Qt::ColorScheme) {
            if (s_appearance == Appearance::System && !s_applying && resolveDark(Appearance::System) != s_dark)
            {
                apply();
            }
        });
#endif
        s_initialized = true;
    }

    migrate(storeMigration);
    apply();
}

AppTheme::Appearance AppTheme::appearance()
{
    return s_appearance;
}

bool AppTheme::isDark()
{
    if (!s_initialized)
    {
        // before initialize(): what the platform shows
        return QGuiApplication::palette().color(QPalette::Window).value() < 128;
    }
    return s_dark;
}

const Tokens& AppTheme::tokens()
{
    return LobbyTheme::tokensFor(isDark());
}

void AppTheme::setAppearance(Appearance appearance, bool store)
{
    if (store)
    {
        CoreSettingsSetValue(SettingsID::GUI_Theme, settingValue(appearance).toStdString());
        CoreSettingsSave();
    }
    if (appearance == s_appearance && s_initialized)
    {
        return;
    }
    s_appearance = appearance;
    apply();
}

void AppTheme::refresh()
{
    if (!s_initialized)
    {
        notifyWindows();
        return;
    }
    apply();
}

QPalette AppTheme::palette()
{
    return buildPalette(tokens());
}

QString AppTheme::styleSheet()
{
    return buildStyleSheet(tokens());
}

void AppTheme::paintTabAccent(QPainter& painter, const QRectF& tab)
{
    // the tab's border box: its rect but the right margin
    const QRectF box = tab.adjusted(0, 0, -kTabMargin, 0);
    QPainterPath shape; // square at the bottom: those corners fall below the tab
    shape.addRoundedRect(box.adjusted(0, 0, 0, kTabRadius), kTabRadius, kTabRadius);
    QPainterPath band;
    band.addRoundedRect(box.adjusted(0, kTabAccentHeight, 0, kTabRadius + kTabAccentHeight), kTabRadius, kTabRadius);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.fillPath(shape.subtracted(band), tokens().accent);
}
