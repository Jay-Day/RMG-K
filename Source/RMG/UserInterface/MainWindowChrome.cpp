#include "MainWindowChrome.hpp"

#include "Dialog/Lobby/LobbyTheme.hpp"

#include <QAction>
#include <QEnterEvent>
#include <QFile>
#include <QFileInfo>
#include <QFontMetrics>
#include <QHelpEvent>
#include <QKeyEvent>
#include <QLineEdit>
#include <QLinearGradient>
#include <QMenu>
#include <QPainter>
#include <QPainterPath>
#include <QRegularExpression>
#include <QSignalBlocker>
#include <QStyle>
#include <QStyleOptionFrame>
#include <QTimer>
#include <QToolTip>
#include <QtMath>

#include <algorithm>
#include <cmath>

using namespace UserInterface;
namespace LobbyTheme = UserInterface::Dialog::LobbyTheme;
using LobbyTheme::Tokens;

namespace
{
// The band is no taller than the old toolbar was (see BandHeight).
constexpr int kBandHeight = 42;
constexpr int kButtonHeight = 34;
// the lip and radius every button has (LobbyTheme::paintButton)
constexpr int kLip = 3;
constexpr qreal kRadius = LobbyTheme::kButtonRadius;
constexpr int kPadX = 12;
constexpr int kGap = 6;
// A divider: a 1px rule with this much room either side of it.
constexpr int kDividerMargin = 6;
// Room between the left group and the right one.
constexpr int kMinSpacer = 12;
constexpr int kIconSide = 16;
// A labeled button is spaced as the lobby's small button is: its width has
// this between the icon's box and the label; drawn, the icon's ink and the
// label's are kContentGap apart, as on every push button.
constexpr int kLabelGap = 6;
constexpr int kContentGap = 7;
constexpr int kRaisedPadding = 11;
// The buttons at the right. Without room for its label one is a box a little
// wider than tall, with an icon larger than a labeled button's, as it has no
// label to carry it; with its label it's spaced as a raised button is.
constexpr int kFlatLabelPadding = 9;
constexpr int kFlatWidth = 36;
constexpr int kFlatIconSide = 20;
constexpr int kFlatSpacing = 2;
constexpr int kSearchIconSide = 16;
// The search field's narrowest still shows "Search games" whole (it elides
// below 114).
constexpr int kSearchMax = 180;
constexpr int kSearchMin = 116;
// The search field's own row under the buttons, when the top row has no
// room for it beside every label: the field and the gap under it.
constexpr int kSearchRowHeight = kButtonHeight + (kBandHeight - kButtonHeight) / 2;
constexpr int kSegmentPadding = 11;

QFont labelFont(void)
{
    return LobbyTheme::pixelFont(12, 0.8);
}

// The slot picker's "Slot 6": semibold in the ink, so it reads as part of the
// group beside Save and Load rather than as a disabled label.
QFont pickerFont(void)
{
    return LobbyTheme::uiFont(12, QFont::DemiBold);
}

// Every control in the band is a box this tall at the same y, enabled or not:
// a face, then a lip under it (the lobby's raised look; a flat button shows
// its box only when hovered). Icons and labels center on the face.
constexpr int kTop = (kBandHeight - kButtonHeight) / 2;
constexpr int kFaceHeight = kButtonHeight - kLip;
// the face's middle, in band coordinates
constexpr qreal kContentCenter = kTop + 0.5 + (kFaceHeight - 1) / 2.0;

QRectF boxOuter(const QRectF& rect)
{
    return rect.adjusted(0.5, 0.5, -0.5, -0.5);
}

QRectF faceOf(const QRectF& outer)
{
    QRectF face(outer);
    face.setBottom(outer.bottom() - kLip);
    return face;
}

// On the device's pixel grid, counting the widget's offset in the window
// (rounding in the widget's own coordinates would land between pixels).
using LobbyTheme::snapToDevice;
// Labels center their capitals, not their line box (see capBaseline).
using LobbyTheme::capBaseline;

// The theme icon an action shows in the menus (QIcon::fromTheme, from
// MainWindow.ui), as a resource path for LobbyTheme::icon; empty when it has
// none. The white and black icon themes draw the same shapes, and the header
// tints them anyway.
QString menuIconPath(const QAction* action)
{
    if (action == nullptr)
    {
        return QString();
    }
    const QString name = action->icon().name();
    if (name.isEmpty())
    {
        return QString();
    }
    const QString path = QStringLiteral(":/icons/white/svg/%1.svg").arg(name);
    return QFile::exists(path) ? path : QString();
}

// The lip alone: the box less the face.
void paintLip(QPainter& painter, const QRectF& outer, const QColor& color)
{
    QPainterPath box;
    box.addRoundedRect(outer, kRadius, kRadius);
    QPainterPath face;
    face.addRoundedRect(faceOf(outer), kRadius, kRadius);
    painter.fillPath(box.subtracted(face), color);
}


// The save state group's box: one face for the slot picker and the Save and
// Load segments, ruled apart, and one lip. The face is a raised button's
// (the lobby's secondary), so the group matches the buttons beside it; a
// disabled segment takes a disabled button's flat fill.
class SaveGroupFrame : public QWidget
{
  public:
    using QWidget::QWidget;

  protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const Tokens& t = LobbyTheme::appTokens();
        const QRectF outer = boxOuter(QRectF(this->rect()));
        const QRectF face = faceOf(outer);
        paintLip(painter, outer, t.secondaryLip);

        QPainterPath path;
        path.addRoundedRect(face, kRadius, kRadius);
        QLinearGradient fill(face.topLeft(), face.bottomLeft());
        fill.setColorAt(0, t.secondaryA);
        fill.setColorAt(1, t.secondaryB);
        painter.fillPath(path, fill);

        QList<HeaderButton*> segments;
        for (HeaderButton* button : this->findChildren<HeaderButton*>(Qt::FindDirectChildrenOnly))
        {
            if (button->isVisible())
            {
                segments << button;
            }
        }
        std::sort(segments.begin(), segments.end(), [](HeaderButton* a, HeaderButton* b)
        {
            return a->x() < b->x();
        });

        painter.save();
        painter.setClipPath(path);
        for (HeaderButton* button : segments)
        {
            if (!button->isEnabled())
            {
                const QRect r = button->geometry();
                painter.fillRect(QRectF(r.left(), face.top(), r.width(), face.height()), t.panel2);
            }
        }
        // the raised button's shine along the top
        painter.setPen(QPen(QColor(255, 255, 255, 14), 1.0));
        painter.drawLine(QPointF(face.left() + kRadius, face.top() + 1.0), QPointF(face.right() - kRadius, face.top() + 1.0));
        painter.restore();

        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(t.secondaryBorder, 1.0));
        painter.drawPath(path);
        for (int i = 0; i + 1 < segments.size(); i++)
        {
            painter.fillRect(QRect(segments[i]->geometry().right() + 1, 1, 1, kFaceHeight - 1), t.secondaryBorder);
        }
    }
};

// The search field's box: the field is the face, and this draws the lip
// under it, so it lines up with the buttons beside it.
class SearchBox : public QWidget
{
  public:
    using QWidget::QWidget;

  protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        paintLip(painter, boxOuter(QRectF(this->rect())), LobbyTheme::appTokens().secondaryLip);
    }
};
} // namespace

//
// HeaderButton
//

HeaderButton::HeaderButton(QAction* action, const QString& iconName, Kind kind, QWidget* parent)
    : QToolButton(parent), kind(kind), iconName(iconName)
{
    // a flat button is its icon alone until the header gives it room
    this->labelShown = kind != Kind::Flat;
    if (action != nullptr)
    {
        this->setDefaultAction(action);
    }
    this->setFocusPolicy(Qt::TabFocus);
    this->setCursor(Qt::PointingHandCursor);
    this->setAttribute(Qt::WA_Hover);
    this->setAutoRaise(false);
    this->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
}

void HeaderButton::SetLabel(const QString& label)
{
    this->label = label;
    this->updateGeometry();
    this->update();
}

void HeaderButton::SetHint(const QString& hint)
{
    this->hint = hint;
}

void HeaderButton::SetIconName(const QString& iconName)
{
    if (this->iconName == iconName)
    {
        return;
    }
    this->iconName = iconName;
    this->update();
}

void HeaderButton::SetMenuIcon(bool menuIcon)
{
    this->menuIcon = menuIcon;
    this->update();
}

void HeaderButton::SetCheckedLook(const QString& label, const QString& iconName)
{
    this->checkedLabel = label;
    this->checkedIconName = iconName;
    this->update();
}

void HeaderButton::SetIconTint(IconTint tint)
{
    this->iconTint = tint;
    this->update();
}

void HeaderButton::SetCompactIcon(const QString& iconName)
{
    this->compactIconName = iconName;
    this->update();
}

void HeaderButton::SetCompactLabel(const QString& label)
{
    this->compactLabel = label;
    this->updateGeometry();
    this->update();
}

void HeaderButton::SetLabelShown(bool shown)
{
    if (this->labelShown == shown)
    {
        return;
    }
    this->labelShown = shown;
    this->updateGeometry();
    this->update();
}

QString HeaderButton::Label(void) const
{
    QAction* action = this->defaultAction();
    if (action != nullptr && action->isCheckable() && action->isChecked() && !this->checkedLabel.isEmpty())
    {
        return this->checkedLabel;
    }
    if (!this->label.isEmpty())
    {
        return this->label;
    }
    if (action == nullptr)
    {
        return QString();
    }

    // the menu text without its mnemonic: "&Open ROM...", or the Japanese
    // style "ROM(&O)", where QAction::iconText() would leave "(O)"; an
    // ellipsis stays, as one character (OPEN ROM…: it opens a file dialog)
    QString text = action->text();
    text.remove(QRegularExpression(QStringLiteral("\\(&[^)]\\)")));
    text.replace(QStringLiteral("..."), QString(QChar(0x2026)));
    text.replace(QStringLiteral("&&"), QStringLiteral("\x01"));
    text.remove(QLatin1Char('&'));
    text.replace(QStringLiteral("\x01"), QStringLiteral("&"));
    return text.trimmed();
}

QString HeaderButton::currentIconName(void) const
{
    QAction* action = this->defaultAction();
    if (action != nullptr && action->isCheckable() && action->isChecked() && !this->checkedIconName.isEmpty())
    {
        return this->checkedIconName;
    }
    if (this->menuIcon)
    {
        const QString path = menuIconPath(action);
        if (!path.isEmpty())
        {
            return path;
        }
    }
    return this->iconName;
}

bool HeaderButton::hasIcon(void) const
{
    return !this->currentIconName().isEmpty();
}

int HeaderButton::WidthFor(bool labelShown) const
{
    switch (this->kind)
    {
        case Kind::Flat:
            if (!labelShown)
            {
                return kFlatWidth;
            }
            return kFlatLabelPadding * 2 + kIconSide + kLabelGap +
                   QFontMetrics(labelFont()).horizontalAdvance(this->Label().toUpper()) + 1;
        case Kind::Segment:
        {
            QAction* action = this->defaultAction();
            const bool picker = action != nullptr && action->menu() != nullptr;
            if (picker)
            {
                // "Slot 0" and a chevron; compact, just the number
                const QString text = labelShown ? this->Label() : this->compactLabel;
                return kSegmentPadding * 2 + QFontMetrics(pickerFont()).horizontalAdvance(text) + 4 + 10;
            }
            if (!labelShown)
            {
                return kButtonHeight - 2;
            }
            return kSegmentPadding * 2 + QFontMetrics(labelFont()).horizontalAdvance(this->Label().toUpper()) + 1;
        }
        case Kind::Raised:
        case Kind::Primary:
        case Kind::Alert:
        default:
        {
            if (!labelShown)
            {
                return kButtonHeight;
            }
            const int text = QFontMetrics(labelFont()).horizontalAdvance(this->Label().toUpper());
            return kRaisedPadding * 2 + (this->hasIcon() ? kIconSide + kLabelGap : 0) + text + 1;
        }
    }
}

QSize HeaderButton::sizeHint(void) const
{
    // a segment sits inside its group's face, between the border lines
    const int height = this->kind == Kind::Segment ? kFaceHeight - 2 : kButtonHeight;
    return QSize(this->WidthFor(this->labelShown), height);
}

QSize HeaderButton::minimumSizeHint(void) const
{
    return this->sizeHint();
}

void HeaderButton::enterEvent(QEnterEvent* event)
{
    QToolButton::enterEvent(event);
    this->update();
}

void HeaderButton::leaveEvent(QEvent* event)
{
    QToolButton::leaveEvent(event);
    this->update();
}

QString HeaderButton::toolTipText(void) const
{
    // Nothing that only repeats the label: what the button does when its
    // label doesn't say it all, its name when it shows only its icon, and
    // its shortcut as it's set now (Settings > Shortcuts can change it).
    QString text = this->hint;
    if (text.isEmpty() && !this->labelShown)
    {
        text = this->Label();
    }

    QAction* action = this->defaultAction();
    const QKeySequence shortcut = action != nullptr ? action->shortcut() : QKeySequence();
    if (!shortcut.isEmpty())
    {
        if (text.isEmpty())
        {
            text = this->Label();
        }
        text = tr("%1 (%2)").arg(text, shortcut.toString(QKeySequence::NativeText));
    }
    return text;
}

bool HeaderButton::event(QEvent* event)
{
    if (event->type() == QEvent::ToolTip)
    {
        const QString text = this->toolTipText();
        if (text.isEmpty())
        {
            QToolTip::hideText();
        }
        else
        {
            QToolTip::showText(static_cast<QHelpEvent*>(event)->globalPos(), text, this);
        }
        return true;
    }
    return QToolButton::event(event);
}

void HeaderButton::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const Tokens& t = LobbyTheme::appTokens();
    const bool enabled = this->isEnabled();
    const bool hover = enabled && this->underMouse();
    const bool down = this->isDown();
    const qreal dpr = this->devicePixelRatioF();
    const QRectF outer = boxOuter(QRectF(this->rect()));
    QAction* action = this->defaultAction();
    const bool picker = this->kind == Kind::Segment && action != nullptr && action->menu() != nullptr;

    // Every kind has the same face and lip, so boxes and content line up
    // across the band whatever their state.
    QColor ink;
    QRectF face = faceOf(outer);
    switch (this->kind)
    {
        case Kind::Raised:
        case Kind::Primary:
        case Kind::Alert:
            // the lobby's secondary button, as Quick Match is there
            face = LobbyTheme::paintButton(painter, outer, t,
                                           this->kind == Kind::Primary ? LobbyTheme::ButtonKind::Primary
                                           : this->kind == Kind::Alert ? LobbyTheme::ButtonKind::Alert
                                                                       : LobbyTheme::ButtonKind::Secondary,
                                           enabled, hover, down, kRadius, kLip, false, &ink);
            break;
        case Kind::Flat:
            if (hover || down)
            {
                // the face out to where a raised button's border reaches, so
                // the box is the same size as theirs
                paintLip(painter, outer, t.secondaryLip);
                painter.setPen(Qt::NoPen);
                painter.setBrush(t.raise);
                painter.drawRoundedRect(face.adjusted(-0.5, -0.5, 0.5, 0), kRadius + 0.5, kRadius + 0.5);
            }
            ink = !enabled ? t.faint : hover ? t.ink : t.ink2;
            break;
        case Kind::Segment:
            // the group draws the frame; a segment fills the face between its
            // borders and only lights up
            face = QRectF(this->rect());
            if (hover || down)
            {
                painter.fillRect(this->rect(), t.tint);
            }
            ink = !enabled ? t.faint : t.ink;
            break;
    }
    // The face's middle line, put on the device's pixel grid first. The icon
    // and the capitals are placed from that line, so they keep the same
    // offsets from each other (and from the other buttons' content) wherever
    // the window puts the button; rounding each on its own could split them
    // by a pixel.
    const qreal centerY = snapToDevice(painter, QPointF(0, face.center().y())).y();

    if (this->hasFocus() && this->window()->testAttribute(Qt::WA_KeyboardFocusChange))
    {
        // dotted in the label's color, as every push button's (AppTheme)
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(ink, 1.0, Qt::DotLine));
        painter.drawRoundedRect(face.adjusted(2, 2, -2, -2), kRadius - 2, kRadius - 2);
    }

    if (picker)
    {
        const QString text = this->labelShown ? this->Label() : this->compactLabel;
        const QFont font = pickerFont();
        painter.setFont(font);
        painter.setPen(ink);
        const QPointF textAt = snapToDevice(painter, QPointF(face.left() + kSegmentPadding, capBaseline(font, centerY)));
        painter.drawText(textAt, text);
        const QPixmap pixmap = LobbyTheme::icon(QStringLiteral("arrow-down-s-line"), ink, 10, dpr);
        painter.drawPixmap(snapToDevice(painter, QPointF(textAt.x() + QFontMetricsF(font).horizontalAdvance(text) + 4,
                                                    centerY - pixmap.deviceIndependentSize().height() / 2.0)), pixmap);
        return;
    }

    // what a segment without its label shows
    QString icon = this->currentIconName();
    if (this->kind == Kind::Segment && !this->labelShown)
    {
        icon = this->compactIconName;
    }

    QColor iconColor = ink;
    if (enabled && this->kind == Kind::Raised && this->iconTint == IconTint::Ok)
    {
        iconColor = t.ok;
    }

    const bool showLabel = this->labelShown;
    const bool showIcon = !icon.isEmpty() && (this->kind != Kind::Segment || !this->labelShown);
    // (a flat button's larger icon is for when it has no label)
    const int iconSide = this->kind == Kind::Flat && !showLabel ? kFlatIconSide : kIconSide;
    const QString text = showLabel ? this->Label().toUpper() : QString();

    // The icon and the capitals as one block centered on the face by their
    // ink (the rule every button follows: LobbyTheme::paintButtonContent),
    // so the room either side is what the eye sees, whatever blank the icon
    // has in its box or the label's last letter after it.
    const QPixmap pixmap = showIcon ? LobbyTheme::icon(icon, iconColor, iconSide, dpr) : QPixmap();
    LobbyTheme::paintButtonContent(painter, face, pixmap, text, labelFont(), ink, kContentGap, 4);
}

//
// MainHeader
//

MainHeader::MainHeader(const Actions& actions, QWidget* parent)
    : QWidget(parent), viewer(actions.viewer), netplayButtons(actions.showNetplay)
{
    this->setObjectName("MainHeader");
    this->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    this->setFixedHeight(kBandHeight);

    // Open ROM... opens a file dialog: the menu's file icon, not a play
    // triangle (a game in the list starts with a double-click)
    this->startRom = new HeaderButton(actions.startRom, QStringLiteral(":/icons/white/svg/file-line.svg"),
                                      HeaderButton::Kind::Raised, this);
    this->startRom->SetMenuIcon(true);
    this->startRom->SetHint(tr("Choose a ROM file to play"));
    // the power symbol alone: its tooltip and accessible name are the
    // action's text (Shutdown, or Stop Watching)
    this->shutdown = new HeaderButton(actions.shutdown, "header-power", HeaderButton::Kind::Alert, this);
    this->netplay = new HeaderButton(actions.netplay, "header-globe", HeaderButton::Kind::Primary, this);
    // a play button in a circle, as the old toolbar's Playback had
    this->replays = new HeaderButton(actions.replays, "header-play-circle", HeaderButton::Kind::Raised, this);
    // Pause draws the menu's icon (its action's); paused, it's Resume with
    // that set's play icon, as the action's own icon doesn't change
    this->pause = new HeaderButton(actions.pause, "header-pause", HeaderButton::Kind::Raised, this);
    this->pause->SetMenuIcon(true);
    this->pause->SetCheckedLook(tr("Resume"), QStringLiteral(":/icons/white/svg/play-line.svg"));
    this->reset = new HeaderButton(actions.reset, "header-reset", HeaderButton::Kind::Raised, this);
    if (!actions.resetLabel.isEmpty())
    {
        this->reset->SetLabel(actions.resetLabel);
    }
    // its action is System > Reset > Soft Reset
    this->reset->SetHint(tr("Soft reset"));
    // the menu's camera, here and in a viewer window's row
    this->screenshot = new HeaderButton(actions.screenshot, "header-camera", HeaderButton::Kind::Raised, this);
    this->screenshot->SetMenuIcon(true);
    this->screenshot->SetHint(tr("Take a screenshot"));

    this->saveGroup = new SaveGroupFrame(this);
    this->saveGroup->setObjectName("HeaderSaveGroup");
    QAction* slotAction = actions.saveSlotMenu != nullptr ? actions.saveSlotMenu->menuAction() : nullptr;
    this->saveSlotButton = new HeaderButton(slotAction, QString(), HeaderButton::Kind::Segment, this->saveGroup);
    this->saveSlotButton->setPopupMode(QToolButton::InstantPopup);
    this->saveSlotButton->SetHint(tr("Choose the slot Save and Load use"));
    this->saveState = new HeaderButton(actions.saveState, QString(), HeaderButton::Kind::Segment, this->saveGroup);
    this->saveState->SetLabel(tr("Save"));
    this->saveState->SetCompactIcon(QStringLiteral(":/icons/white/svg/save-3-line.svg"));
    this->loadState = new HeaderButton(actions.loadState, QString(), HeaderButton::Kind::Segment, this->saveGroup);
    this->loadState->SetLabel(tr("Load"));
    this->loadState->SetCompactIcon(QStringLiteral(":/icons/white/svg/folder-open-line.svg"));

    this->fullscreen = new HeaderButton(actions.fullscreen, "header-fullscreen", HeaderButton::Kind::Flat, this);
    // Input and Settings draw their menu icons (the gamepad and the cog)
    this->input = new HeaderButton(actions.input, "header-controller", HeaderButton::Kind::Flat, this);
    this->input->SetMenuIcon(true);
    // (no Plugins button: Settings > Plugins and the status bar's plugin
    // names lead to the plugins)
    this->settings = new HeaderButton(actions.settings, "header-sliders", HeaderButton::Kind::Flat, this);
    this->settings->SetMenuIcon(true);
    // a viewer window's: not checkable, its label and icon say what it does
    this->mute = new HeaderButton(actions.mute, "volume-up-line", HeaderButton::Kind::Raised, this);

    this->searchBox = new SearchBox(this);
    this->searchBox->setObjectName("HeaderSearchBox");
    this->searchEdit = new QLineEdit(this->searchBox);
    this->searchEdit->setObjectName("HeaderSearch");
    this->searchEdit->setPlaceholderText(tr("Search games"));
    this->searchEdit->setAccessibleName(tr("Search games"));
    this->searchEdit->setClearButtonEnabled(true);
    this->searchEdit->setFixedHeight(kFaceHeight);
    this->searchEdit->setFont(LobbyTheme::uiFont(12));
    this->searchEdit->installEventFilter(this);
    this->searchIconAction = this->searchEdit->addAction(QIcon(), QLineEdit::LeadingPosition);
    connect(this->searchEdit, &QLineEdit::textChanged, this, &MainHeader::SearchTextChanged);

    for (HeaderButton* button : this->findChildren<HeaderButton*>())
    {
        if (button->defaultAction() != nullptr)
        {
            connect(button->defaultAction(), &QAction::changed, this, &MainHeader::scheduleRelayout);
        }
    }

    this->relayoutTimer = new QTimer(this);
    this->relayoutTimer->setSingleShot(true);
    this->relayoutTimer->setInterval(0);
    connect(this->relayoutTimer, &QTimer::timeout, this, &MainHeader::relayout);

    this->applySearchStyle();
    this->updateSlotLabel();
    this->relayout();
}

int MainHeader::BandHeight(void)
{
    return kBandHeight;
}

void MainHeader::RefreshTheme(void)
{
    this->applySearchStyle();
    this->update();
}

void MainHeader::SetPlaying(bool playing)
{
    if (this->playing == playing)
    {
        return;
    }
    this->playing = playing;
    this->updateGeometry();
    this->relayout();
    this->update();
}

void MainHeader::SetMuted(bool muted)
{
    this->mute->SetIconName(muted ? QStringLiteral("volume-mute-line") : QStringLiteral("volume-up-line"));
}

void MainHeader::SetSaveSlot(int slot)
{
    if (this->saveSlot == slot)
    {
        return;
    }
    this->saveSlot = slot;
    this->updateSlotLabel();
    this->scheduleRelayout();
}

void MainHeader::updateSlotLabel(void)
{
    // without room, just the number
    this->saveSlotButton->SetCompactLabel(QString::number(this->saveSlot));
    this->saveSlotButton->SetLabel(tr("Slot %1").arg(this->saveSlot));
    this->saveState->SetHint(tr("Save state to slot %1").arg(this->saveSlot));
    this->loadState->SetHint(tr("Load state from slot %1").arg(this->saveSlot));
}

void MainHeader::SetSearchText(const QString& text)
{
    if (this->searchEdit->text() == text)
    {
        return;
    }
    const QSignalBlocker blocker(this->searchEdit);
    this->searchEdit->setText(text);
}

QString MainHeader::GetSearchText(void) const
{
    return this->searchEdit->text();
}

bool MainHeader::FocusSearch(void)
{
    if (!this->showsSearch() || !this->searchEdit->isVisible())
    {
        return false;
    }
    this->searchEdit->setFocus(Qt::ShortcutFocusReason);
    this->searchEdit->selectAll();
    return true;
}

QStringList MainHeader::ShownLabels(void) const
{
    QStringList labels;
    for (HeaderButton* button : this->findChildren<HeaderButton*>())
    {
        if (button->isVisible() && button->IsLabelShown())
        {
            labels << button->Label();
        }
    }
    return labels;
}

int MainHeader::SearchWidth(void) const
{
    return this->searchBox->isVisible() ? this->searchBox->width() : 0;
}

bool MainHeader::isShown(HeaderButton* button) const
{
    if (button == nullptr || button->defaultAction() == nullptr)
    {
        return false;
    }
    if (!this->netplayButtons && (button == this->netplay || button == this->replays))
    {
        return false;
    }
    return button->defaultAction()->isVisible();
}

bool MainHeader::dividerAfter(HeaderButton* button) const
{
    // the button that starts or stops the game, apart from the rest
    return button == this->startRom || button == this->shutdown;
}

QList<HeaderButton*> MainHeader::leftButtons(void) const
{
    // Shutdown only while a game runs: idle, it could only ever be disabled
    // (Open ROM is in its place). A viewer window's row is the same whether
    // its game runs yet or not: Stop Watching works while it connects too.
    QList<HeaderButton*> buttons;
    const QList<HeaderButton*> all = this->viewer
        ? QList<HeaderButton*>{ this->shutdown, this->mute, this->screenshot }
        : this->playing
        ? QList<HeaderButton*>{ this->shutdown, this->pause, this->reset, this->screenshot }
        : QList<HeaderButton*>{ this->startRom, this->netplay, this->replays };
    for (HeaderButton* button : all)
    {
        if (this->isShown(button))
        {
            buttons << button;
        }
    }
    return buttons;
}

QList<HeaderButton*> MainHeader::rightButtons(void) const
{
    QList<HeaderButton*> buttons;
    // Fullscreen only with a game on screen: the ROM list has none to fill it
    // (the search field is the ROM list's own, at the right too)
    const QList<HeaderButton*> all = this->viewer || this->playing
        ? QList<HeaderButton*>{ this->fullscreen }
        : QList<HeaderButton*>{};
    for (HeaderButton* button : all)
    {
        if (this->isShown(button))
        {
            buttons << button;
        }
    }
    return buttons;
}

QList<HeaderButton*> MainHeader::toolButtons(void) const
{
    // Input and Settings follow the left group, set off by a divider, so
    // every button reads from the left and the right holds only what's the
    // view's own (the search field, Fullscreen)
    QList<HeaderButton*> buttons;
    if (this->viewer)
    {
        return buttons;
    }
    for (HeaderButton* button : { this->input, this->settings })
    {
        if (this->isShown(button))
        {
            buttons << button;
        }
    }
    return buttons;
}

QList<HeaderButton*> MainHeader::saveGroupButtons(void) const
{
    QList<HeaderButton*> buttons;
    if (!this->playing || this->viewer)
    {
        return buttons;
    }
    for (HeaderButton* button : { this->saveSlotButton, this->saveState, this->loadState })
    {
        if (this->isShown(button))
        {
            buttons << button;
        }
    }
    return buttons;
}

QList<MainHeader::Step> MainHeader::steps(void) const
{
    // The order things give way in as the window narrows. With the ROM list,
    // the search field goes down to a row of its own before any label drops;
    // then the least used labels, the Netplay button's last. In a game (or
    // watching one) Input's, Settings' and Fullscreen's labels go first, as
    // the game's own controls matter more. Shutdown has no label to drop
    // (see layoutAfter).
    QList<Step> steps;
    const auto label = [&](HeaderButton* button)
    {
        if (this->isShown(button))
        {
            steps << Step{ Drop::Label, button };
        }
    };

    if (this->viewer)
    {
        label(this->fullscreen);
        label(this->screenshot);
        label(this->mute);
    }
    else if (this->playing)
    {
        label(this->input);
        label(this->settings);
        label(this->fullscreen);
        label(this->screenshot);
        label(this->reset);
        label(this->pause);
        if (!this->saveGroupButtons().isEmpty())
        {
            steps << Step{ Drop::SaveGroup };
        }
    }
    else
    {
        steps << Step{ Drop::SearchRow };
        label(this->input);
        label(this->settings);
        label(this->replays);
        label(this->startRom);
        label(this->netplay);
    }
    return steps;
}

MainHeader::Layout MainHeader::layoutAfter(int stepCount) const
{
    Layout layout;
    for (HeaderButton* button : this->leftButtons())
    {
        // the power symbol needs no label
        if (button != this->shutdown)
        {
            layout.labeled << button;
        }
    }
    for (HeaderButton* button : this->saveGroupButtons())
    {
        layout.labeled << button;
    }
    layout.labeled << this->toolButtons();
    layout.labeled << this->rightButtons();

    const QList<Step> all = this->steps();
    for (int i = 0; i < stepCount && i < all.size(); i++)
    {
        switch (all[i].drop)
        {
            case Drop::Label:
                layout.labeled.removeAll(all[i].button);
                break;
            case Drop::SearchRow:
                layout.searchRow = true;
                break;
            case Drop::SaveGroup:
                layout.saveGroupCompact = true;
                for (HeaderButton* button : this->saveGroupButtons())
                {
                    layout.labeled.removeAll(button);
                }
                break;
        }
    }
    return layout;
}

int MainHeader::saveGroupWidth(bool compact) const
{
    int width = 0;
    for (HeaderButton* button : this->saveGroupButtons())
    {
        width += button->WidthFor(!compact) + 1; // a 1px rule after each, or the border
    }
    return width == 0 ? 0 : width + 1;
}

int MainHeader::requiredWidth(const Layout& layout) const
{
    int left = kPadX;
    const QList<HeaderButton*> buttons = this->leftButtons();
    for (int i = 0; i < buttons.size(); i++)
    {
        HeaderButton* button = buttons[i];
        left += button->WidthFor(layout.labeled.contains(button));
        // a divider after the first (Open ROM, or Shutdown in a game), a gap
        // after the others
        const bool last = i == buttons.size() - 1;
        if (!last)
        {
            left += this->dividerAfter(button) ? kDividerMargin * 2 + 1 : kGap;
        }
    }
    const int saveGroup = this->saveGroupWidth(layout.saveGroupCompact);
    if (saveGroup > 0)
    {
        left += kDividerMargin * 2 + 1 + saveGroup;
    }
    const QList<HeaderButton*> tools = this->toolButtons();
    if (!tools.isEmpty())
    {
        left += kDividerMargin * 2 + 1;
        for (int i = 0; i < tools.size(); i++)
        {
            left += tools[i]->WidthFor(layout.labeled.contains(tools[i])) + (i > 0 ? kFlatSpacing : 0);
        }
    }

    int right = kPadX;
    if (this->showsSearch() && !layout.searchRow)
    {
        right += kSearchMin + kGap;
    }
    const QList<HeaderButton*> flat = this->rightButtons();
    for (int i = 0; i < flat.size(); i++)
    {
        right += flat[i]->WidthFor(layout.labeled.contains(flat[i])) + (i > 0 ? kFlatSpacing : 0);
    }

    return left + kMinSpacer + right;
}

void MainHeader::applyLayout(const Layout& layout, int extra)
{
    const int y = kTop;
    this->dividers.clear();

    // the band grows by a row while the search field is under the buttons
    const bool searchRow = this->showsSearch() && layout.searchRow;
    const int bandHeight = kBandHeight + (searchRow ? kSearchRowHeight : 0);
    if (this->height() != bandHeight || this->minimumHeight() != bandHeight)
    {
        this->setFixedHeight(bandHeight);
    }

    // everything starts hidden; what this mode shows is placed below
    const QList<HeaderButton*> all = this->findChildren<HeaderButton*>();
    QList<HeaderButton*> placed;

    int x = kPadX;

    const QList<HeaderButton*> buttons = this->leftButtons();
    for (int i = 0; i < buttons.size(); i++)
    {
        HeaderButton* button = buttons[i];
        button->SetLabelShown(layout.labeled.contains(button));
        const int width = button->WidthFor(button->IsLabelShown());
        button->setGeometry(x, y, width, kButtonHeight);
        placed << button;
        x += width;
        if (i < buttons.size() - 1)
        {
            if (this->dividerAfter(button))
            {
                this->dividers << x + kDividerMargin;
                x += kDividerMargin * 2 + 1;
            }
            else
            {
                x += kGap;
            }
        }
    }

    const QList<HeaderButton*> group = this->saveGroupButtons();
    if (!group.isEmpty())
    {
        this->dividers << x + kDividerMargin;
        x += kDividerMargin * 2 + 1;
        const int groupWidth = this->saveGroupWidth(layout.saveGroupCompact);
        this->saveGroup->setGeometry(x, y, groupWidth, kButtonHeight);
        // the segments fill the face between the frame's borders
        int sx = 1;
        for (HeaderButton* button : group)
        {
            button->SetLabelShown(!layout.saveGroupCompact);
            const int width = button->WidthFor(button->IsLabelShown());
            button->setGeometry(sx, 1, width, kFaceHeight - 2);
            placed << button;
            sx += width + 1;
        }
        this->saveGroup->show();
    }
    else
    {
        this->saveGroup->hide();
    }

    const QList<HeaderButton*> tools = this->toolButtons();
    if (!tools.isEmpty())
    {
        x += group.isEmpty() ? 0 : this->saveGroupWidth(layout.saveGroupCompact);
        this->dividers << x + kDividerMargin;
        x += kDividerMargin * 2 + 1;
        for (int i = 0; i < tools.size(); i++)
        {
            tools[i]->SetLabelShown(layout.labeled.contains(tools[i]));
            const int width = tools[i]->WidthFor(tools[i]->IsLabelShown());
            tools[i]->setGeometry(x, y, width, kButtonHeight);
            placed << tools[i];
            x += width + kFlatSpacing;
        }
    }

    int right = this->width() - kPadX;
    if (searchRow)
    {
        // across the band, under the buttons
        const int width = std::max(0, this->width() - kPadX * 2);
        this->searchBox->setGeometry(kPadX, kBandHeight, width, kButtonHeight);
        this->searchEdit->setGeometry(0, 0, width, kFaceHeight);
        this->searchBox->show();
    }
    else if (this->showsSearch())
    {
        const int width = std::clamp(kSearchMin + extra, kSearchMin, kSearchMax);
        right -= width;
        this->searchBox->setGeometry(right, y, width, kButtonHeight);
        this->searchEdit->setGeometry(0, 0, width, kFaceHeight);
        this->searchBox->show();
        right -= kGap;
    }
    else
    {
        this->searchBox->hide();
    }

    QList<HeaderButton*> flat = this->rightButtons();
    std::reverse(flat.begin(), flat.end());
    for (int i = 0; i < flat.size(); i++)
    {
        flat[i]->SetLabelShown(layout.labeled.contains(flat[i]));
        const int width = flat[i]->WidthFor(flat[i]->IsLabelShown());
        right -= width;
        flat[i]->setGeometry(right, y, width, kButtonHeight);
        placed << flat[i];
        right -= kFlatSpacing;
    }

    for (HeaderButton* button : all)
    {
        button->setVisible(placed.contains(button));
        if (placed.contains(button))
        {
            button->setAccessibleName(button->Label());
        }
    }

    this->update();
}

void MainHeader::scheduleRelayout(void)
{
    if (this->relayoutTimer != nullptr)
    {
        this->relayoutTimer->start();
    }
}

void MainHeader::relayout(void)
{
    const QList<Step> all = this->steps();
    const int available = this->width();
    int count = 0;
    for (; count < all.size(); count++)
    {
        if (this->requiredWidth(this->layoutAfter(count)) <= available)
        {
            break;
        }
    }

    const Layout layout = this->layoutAfter(count);
    const int extra = std::max(0, available - this->requiredWidth(layout));
    this->applyLayout(layout, extra);

    // the toolbar (and the window's minimum width) hear only of real changes
    const QSize hint = this->sizeHint();
    const QSize minimum = this->minimumSizeHint();
    if (hint != this->lastSizeHint || minimum != this->lastMinimumSize)
    {
        this->lastSizeHint = hint;
        this->lastMinimumSize = minimum;
        this->updateGeometry();
    }
}

QSize MainHeader::sizeHint(void) const
{
    return QSize(this->requiredWidth(this->layoutAfter(0)) + (this->showsSearch() ? kSearchMax - kSearchMin : 0),
                 this->height());
}

QSize MainHeader::minimumSizeHint(void) const
{
    return QSize(this->requiredWidth(this->layoutAfter(this->steps().size())), this->height());
}

void MainHeader::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    this->relayout();
}

void MainHeader::changeEvent(QEvent* event)
{
    QWidget::changeEvent(event);
    if (event->type() == QEvent::PaletteChange ||
        event->type() == QEvent::ApplicationPaletteChange ||
        event->type() == QEvent::StyleChange)
    {
        this->applySearchStyle();
        this->update();
    }
}

bool MainHeader::eventFilter(QObject* object, QEvent* event)
{
    if (object == this->searchEdit && event->type() == QEvent::KeyPress)
    {
        const QKeyEvent* key = static_cast<QKeyEvent*>(event);
        if (key->key() == Qt::Key_Escape && !this->searchEdit->text().isEmpty())
        {
            this->searchEdit->clear();
            return true;
        }
    }
    return QWidget::eventFilter(object, event);
}

void MainHeader::applySearchStyle(void)
{
    // light or dark, and the color scheme (the selection and focus color)
    const int key = LobbyTheme::styleKey(LobbyTheme::appIsDark());
    if (key == this->styledDark)
    {
        return;
    }
    this->styledDark = key;

    const Tokens& t = LobbyTheme::appTokens();
    this->searchEdit->setStyleSheet(QStringLiteral(
        "QLineEdit#HeaderSearch { background-color: %1; color: %2; border: 1px solid %3; border-radius: 7px;"
        " padding: 0 4px; selection-background-color: %4; selection-color: %5; }"
        "QLineEdit#HeaderSearch:focus { border-color: %4; }")
        .arg(LobbyTheme::css(t.well), LobbyTheme::css(t.ink), LobbyTheme::css(t.dark ? t.line : t.line2),
             LobbyTheme::css(t.accent), LobbyTheme::css(t.onAccent)));
    QPalette palette = this->searchEdit->palette();
    palette.setColor(QPalette::PlaceholderText, t.muted);
    this->searchEdit->setPalette(palette);
    // at the size QLineEdit draws its icons (16), so it isn't scaled up
    this->searchIconAction->setIcon(QIcon(LobbyTheme::icon(QStringLiteral("search-line"), t.muted, kSearchIconSide, this->devicePixelRatioF())));
    this->centerSearchText();
}

void MainHeader::centerSearchText(void)
{
    // QLineEdit centers its line box, which leaves the UI font's capitals
    // low; top and bottom text margins move them onto the box's middle, where
    // the buttons' labels are. This works out where QLineEdit puts the line
    // for each pair of margins and keeps the best.
    QLineEdit* edit = this->searchEdit;
    QStyleOptionFrame option;
    option.initFrom(edit);
    option.rect = QRect(0, 0, kSearchMax, kFaceHeight);
    option.lineWidth = edit->style()->pixelMetric(QStyle::PM_DefaultFrameWidth, &option, edit);
    const QRect contents = edit->style()->subElementRect(QStyle::SE_LineEditContents, &option, edit);
    const QFontMetrics metrics = edit->fontMetrics();
    const QRectF cap = QFontMetricsF(edit->font()).tightBoundingRect(QStringLiteral("H"));
    const qreal target = kFaceHeight / 2.0;

    int bestTop = 0;
    int bestBottom = 0;
    qreal bestError = 1e9;
    for (int top = 0; top <= 4; top++)
    {
        for (int bottom = 0; bottom <= 4; bottom++)
        {
            const int height = contents.height() - top - bottom;
            const int lineTop = contents.y() + top + (height - metrics.height() + 1) / 2;
            const qreal capMiddle = lineTop + metrics.ascent() + (cap.top() + cap.bottom()) / 2.0;
            const qreal error = std::abs(capMiddle - target);
            if (error < bestError - 0.01)
            {
                bestError = error;
                bestTop = top;
                bestBottom = bottom;
            }
        }
    }
    const QMargins margins = edit->textMargins();
    edit->setTextMargins(margins.left(), bestTop, margins.right(), bestBottom);
}

void MainHeader::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const Tokens& t = LobbyTheme::appTokens();

    // as the lobby's bands (LobbyBand): dithered, so it doesn't step
    painter.fillRect(this->rect(), LobbyTheme::verticalGradientBrush(t.bandA, t.bandB, 0, this->height(), this->devicePixelRatioF()));
    painter.fillRect(QRect(0, 0, this->width(), 1), t.line);
    painter.fillRect(QRect(0, this->height() - 1, this->width(), 1), t.line);

    // the dividers, centered on the buttons' faces' middle line (put on the
    // pixel grid first, as theirs is; the save state group draws itself, see
    // SaveGroupFrame)
    const qreal center = snapToDevice(painter, QPointF(0, kContentCenter)).y();
    const int dividerHeight = 24;
    const qreal dividerTop = snapToDevice(painter, QPointF(0, center - dividerHeight / 2.0)).y();
    const qreal dividerBottom = snapToDevice(painter, QPointF(0, center + dividerHeight / 2.0)).y();
    for (int x : this->dividers)
    {
        painter.fillRect(QRectF(x, dividerTop, 1, dividerBottom - dividerTop), t.line2);
    }
}

//
// PluginLink
//

PluginLink::PluginLink(QAction* action, QWidget* parent) : QAbstractButton(parent), action(action)
{
    this->setFocusPolicy(Qt::StrongFocus);
    this->setAttribute(Qt::WA_Hover);
    this->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    if (action != nullptr)
    {
        connect(action, &QAction::changed, this, &PluginLink::syncWithAction);
        connect(this, &QAbstractButton::clicked, this, [this]()
        {
            // the menu item's rules: nothing when it's disabled
            if (this->action != nullptr && this->action->isEnabled())
            {
                this->action->trigger();
            }
        });
    }
    this->syncWithAction();
}

void PluginLink::syncWithAction(void)
{
    const bool enabled = this->action != nullptr && this->action->isEnabled();
    this->setEnabled(enabled);
    this->setCursor(enabled ? Qt::PointingHandCursor : Qt::ArrowCursor);
    this->update();
}

QSize PluginLink::sizeHint(void) const
{
    return QSize(QFontMetrics(LobbyTheme::uiFont(12)).horizontalAdvance(this->text()) + 14, 22);
}

QSize PluginLink::minimumSizeHint(void) const
{
    return this->sizeHint();
}

void PluginLink::enterEvent(QEnterEvent* event)
{
    QAbstractButton::enterEvent(event);
    this->update();
}

void PluginLink::leaveEvent(QEvent* event)
{
    QAbstractButton::leaveEvent(event);
    this->update();
}

void PluginLink::keyPressEvent(QKeyEvent* event)
{
    if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter)
    {
        this->click();
        return;
    }
    QAbstractButton::keyPressEvent(event);
}

void PluginLink::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const Tokens& t = LobbyTheme::appTokens();
    const bool enabled = this->isEnabled();
    const bool hover = enabled && this->underMouse();
    const bool focus = this->hasFocus() && this->window()->testAttribute(Qt::WA_KeyboardFocusChange);
    const QRectF box = QRectF(this->rect()).adjusted(0.5, 0.5, -0.5, -0.5);

    if (enabled && (hover || this->isDown()))
    {
        painter.setPen(Qt::NoPen);
        painter.setBrush(this->isDown() ? t.raise : t.tint);
        painter.drawRoundedRect(box, 5, 5);
    }
    if (focus)
    {
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(t.ink2, 1.0, Qt::DotLine));
        painter.drawRoundedRect(box, 5, 5);
    }

    QFont font = LobbyTheme::uiFont(12);
    font.setUnderline(hover);
    painter.setFont(font);
    painter.setPen(!enabled ? t.faint : hover ? t.ink : t.muted);
    painter.drawText(this->rect(), Qt::AlignCenter, this->text());
}

//
// PluginLinks
//

PluginLinks::PluginLinks(QAction* graphics, QAction* input, QAction* audio, QAction* rsp, QWidget* parent)
    : QWidget(parent)
{
    this->setObjectName("PluginLinks");
    QAction* actions[Count] = { graphics, input, audio, rsp };
    for (int i = 0; i < Count; i++)
    {
        this->links[i] = new PluginLink(actions[i], this);
        this->links[i]->hide();
    }
    this->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
}

void PluginLinks::SetPlugin(Plugin plugin, const QString& name, const QString& toolTip)
{
    PluginLink* link = this->links[plugin];
    link->setText(name);
    link->setToolTip(toolTip);
    link->setAccessibleName(toolTip);
    link->setProperty("hasPlugin", !name.isEmpty());
    this->updateGeometry();
    this->placeLinks();
}

QSize PluginLinks::sizeHint(void) const
{
    int width = 0;
    for (PluginLink* link : this->links)
    {
        if (link->property("hasPlugin").toBool())
        {
            width += link->sizeHint().width() + 4;
        }
    }
    return QSize(width, 22);
}

QSize PluginLinks::minimumSizeHint(void) const
{
    // narrower than all of them: the ones that don't fit drop out
    return QSize(0, 22);
}

void PluginLinks::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    this->placeLinks();
}

void PluginLinks::placeLinks(void)
{
    // which fit, in priority order (graphics first)
    int used = 0;
    bool fits[Count] = {};
    for (int i = 0; i < Count; i++)
    {
        PluginLink* link = this->links[i];
        if (!link->property("hasPlugin").toBool())
        {
            continue;
        }
        const int width = link->sizeHint().width() + 4;
        if (used + width > this->width())
        {
            break;
        }
        used += width;
        fits[i] = true;
    }

    // right-aligned, in their order
    int x = this->width() - used;
    const int y = (this->height() - 22) / 2;
    for (int i = 0; i < Count; i++)
    {
        PluginLink* link = this->links[i];
        link->setVisible(fits[i]);
        if (fits[i])
        {
            link->setGeometry(x, y, link->sizeHint().width(), 22);
            x += link->sizeHint().width() + 4;
        }
    }
}

//
// Stylesheets and names
//

QString UserInterface::MainToolBarStyleSheet(void)
{
    return QStringLiteral("QToolBar#toolBar { background: transparent; border: none; padding: 0px; margin: 0px; spacing: 0px; }");
}

QString UserInterface::MainStatusBarStyleSheet(void)
{
    const Tokens& t = LobbyTheme::appTokens();
    return QStringLiteral(
        "QStatusBar#statusbar { background-color: %1; border-top: 1px solid %2; color: %3; }"
        "QStatusBar#statusbar::item { border: none; }"
        "QStatusBar#statusbar QLabel { color: %3; padding: 0 4px; }")
        .arg(LobbyTheme::css(t.panelB), LobbyTheme::css(t.line), LobbyTheme::css(t.muted));
}

QString UserInterface::PluginShortName(const QString& fileName, int pluginType)
{
    QString name = QFileInfo(fileName).completeBaseName();
    name.remove(QRegularExpression(QStringLiteral("^mupen64plus-"), QRegularExpression::CaseInsensitiveOption));
    name.remove(QRegularExpression(QStringLiteral("^(video|audio|input|rsp)-"), QRegularExpression::CaseInsensitiveOption));

    const QString lower = name.toLower();
    // CorePluginType: 1 RSP, 2 graphics
    if (pluginType == 1)
    {
        if (lower == "hle")      return QStringLiteral("HLE RSP");
        if (lower == "cxd4")     return QStringLiteral("cxd4 RSP");
        if (lower == "parallel") return QStringLiteral("ParaLLEl RSP");
    }
    else if (pluginType == 2)
    {
        if (lower == "parallel")       return QStringLiteral("ParaLLEl RDP");
        if (lower == "angrylion-plus") return QStringLiteral("Angrylion");
    }
    return name;
}
