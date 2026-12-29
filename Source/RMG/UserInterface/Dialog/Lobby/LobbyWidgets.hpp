#ifndef LOBBYWIDGETS_HPP
#define LOBBYWIDGETS_HPP

// Built without netplay too, as LobbyTheme.

#include "LobbyTheme.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QFrame>
#include <QPushButton>
#include <QToolButton>
#include <QWidget>

#include <functional>

class QBoxLayout;
class QButtonGroup;
class QHBoxLayout;
class QHelpEvent;
class QLabel;
class QSvgRenderer;
class QTimer;
class QVariantAnimation;

namespace UserInterface
{
namespace Dialog
{

// Global area available to a popup within its owning window and screen.
QRect lobbyPopupBounds(const QWidget* owner);

QRect fitLobbyPopup(const QRect& desired, const QRect& bounds);

// An open combo box's list, moved to where it fits.
void fitLobbyPopup(QComboBox* combo);

class LobbyComboBox : public QComboBox
{
public:
    using QComboBox::QComboBox;
    void showPopup() override;

protected:
    // Text too long for the box ends in an ellipsis.
    void initStyleOption(QStyleOptionComboBox* option) const override;
};

// Tooltips that only repeat text already on screen show only while that text is
// cut off. Tooltips that add something (details, a reason) show as usual.
//
// Whether text in font is wider than width, so drawing it there elides it.
bool textElided(const QFont& font, const QString& text, int width);
// Draw a single line with a transparent right edge only when clipped.
void drawFadedText(QPainter& painter, const QRect& area, const QString& text, const QColor& color);
// For a widget drawing text it may cut off (a QLabel, a painted box): its
// tooltip (or fullText, when it has none) shows only while elided() says the
// text is cut off. The widget keeps the filter.
void setToolTipWhenElided(QWidget* widget, std::function<bool()> elided, const QString& fullText = QString());
// For a view's or delegate's QEvent::ToolTip: shows text when it doesn't fit
// in width, hides any tooltip when it does. Always handles the event.
bool showToolTipWhenElided(QHelpEvent* event, QWidget* widget, const QString& text, const QFont& font, int width);

// A single line of text that elides instead of pushing its layout wider, so a
// long name can never raise a column's minimum width. An optional lead is drawn
// first in a stronger colour ("<lead> · the rest"). With no tooltip of its own,
// it shows its whole text as one while it's cut off.
class ElidedLabel : public QWidget
{
    Q_OBJECT

public:
    explicit ElidedLabel(LobbyTheme::Role role = LobbyTheme::Role::Ink, QWidget* parent = nullptr);

    void setText(const QString& text);
    void setLead(const QString& lead);
    QString text() const { return m_text; }
    void setRole(LobbyTheme::Role role);
    void setAlignment(Qt::Alignment alignment);
    void setFadeOverflow(bool fade) { m_fadeOverflow = fade; update(); }
    // Whether the lead and text don't fit as it's sized now.
    bool isElided() const;

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

protected:
    bool event(QEvent* event) override;
    void paintEvent(QPaintEvent* event) override;

private:
    QString m_text;
    QString m_lead;
    LobbyTheme::Role m_role;
    Qt::Alignment m_alignment = Qt::AlignLeft | Qt::AlignVCenter;
    bool m_fadeOverflow = false;
};

// The lobby's buttons, drawn with a console-style lip that the face presses into.
class LobbyButton : public QPushButton
{
    Q_OBJECT

public:
    enum class Kind { Primary, Secondary, Ghost, Danger, Alert };
    enum class Size { Compact, Small, Medium, Large }; // 24, 28, 34 and 44 px tall

    explicit LobbyButton(const QString& text, Kind kind = Kind::Secondary, QWidget* parent = nullptr);

    void setKind(Kind kind);
    void setIconName(const QString& name);
    void setSubText(const QString& text);
    // Display-font caps, for the big calls to action.
    void setPixelLabel(bool pixel);
    void setButtonSize(Size size);
    // The room left and right of the label, in place of the size's own.
    void setSidePadding(int padding);
    // A dashed outline: there's a reason you can't, not just "not now".
    void setDashed(bool dashed);
    // For the main window's own windows (the Replays window): the app's
    // colors (Secondary paints as Chrome), and a disabled button keeps its
    // lip. The lobby's buttons don't set it. (Every button's label without a
    // subtext is placed by LobbyTheme::paintButtonContent: the capitals and
    // the icon on one middle line on the pixel grid.)
    void setAppChrome(bool appChrome);

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    QFont labelFont() const;
    QString labelText() const;
    int lipHeight() const;

    Kind m_kind;
    Size m_size = Size::Medium;
    int m_sidePadding = -1; // the size's own
    QString m_iconName;
    QString m_subText;
    bool m_pixelLabel = false;
    bool m_dashed = false;
    bool m_appChrome = false;
};

// A button whose face is a layout of other widgets, sized from that layout.
class LayoutButton : public QPushButton
{
    Q_OBJECT

public:
    using QPushButton::QPushButton;

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;
};

// One choice of a segmented control drawn by the style sheet
// (QPushButton[seg="true"]), holding an icon and a word: the icon as far from
// the word as on the lobby's other buttons. The sheet's own label puts them
// 4 px apart, edge of icon box to text, a gap Qt hard-codes. Without an icon
// or a word it's drawn as any push button.
class SegmentButton : public QPushButton
{
    Q_OBJECT

public:
    using QPushButton::QPushButton;

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

protected:
    void paintEvent(QPaintEvent* event) override;
};

// One exclusive row. IDs belong to the caller (seat counts, option indices,
// etc.), so restoring a choice can use the same QButtonGroup as a click.
class SegmentedControl : public QFrame
{
public:
    explicit SegmentedControl(QWidget* parent);
    SegmentButton* addButton(const QString& text, int id = -1);
    QButtonGroup* group() const { return m_group; }

protected:
    void paintEvent(QPaintEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private:
    QHBoxLayout* m_row;
    QButtonGroup* m_group;
    QVariantAnimation* m_slide;
    QRectF m_indicator;
};

// A small flat button holding one icon: the search and filter toggles, the
// kick cross on a port card, the chat send button.
class IconButton : public QToolButton
{
    Q_OBJECT

public:
    explicit IconButton(const QString& iconName, int side = 26, QWidget* parent = nullptr);

    void setIconName(const QString& name);
    void setIconColorOverride(const QColor& color);
    // A visible outline, for the stepper's plus and minus.
    void setBoxed(bool boxed);
    // Boxed icon with a dropdown arrow.
    void setDropdown();

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    QString m_iconName;
    QColor m_override;
    bool m_boxed = false;
    bool m_dropdown = false;
};

// Includes the 1px bottom divider.
inline constexpr int kPanelHeaderHeight = 40;
class PanelHeader final : public QFrame
{
public:
    PanelHeader(QWidget* parent, const char* name);
    void setDividerGap(const QRect& gap);

protected:
    void paintEvent(QPaintEvent*) override;

private:
    QRect m_gap;
};

// The icons at the right end of a panel's header: as big, as far apart and as
// far from the edge on every panel.
inline constexpr int kHeaderIconSide = 28;
inline constexpr int kHeaderIconGap = 4;
inline constexpr int kHeaderIconInset = 7;
// Ends a header's row with a row for its icons.
QHBoxLayout* addHeaderIcons(QHBoxLayout* header);

// A tinted icon that follows the theme.
class IconLabel : public QWidget
{
    Q_OBJECT

public:
    explicit IconLabel(const QString& iconName, LobbyTheme::Role role, int side, QWidget* parent = nullptr);

    void setIconName(const QString& name);
    void setRole(LobbyTheme::Role role);
    void setColorOverride(const QColor& color);

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    QString m_iconName;
    LobbyTheme::Role m_role;
    QColor m_override;
};

// The window-wide background: one flat colour.
class LobbyBackdrop : public QWidget
{
    Q_OBJECT

public:
    using QWidget::QWidget;

protected:
    void paintEvent(QPaintEvent* event) override;
};

// A rounded panel. Scanlines make it read as hardware (the play bar); the
// border can take on a state's colour.
class LobbyCard : public QFrame
{
    Q_OBJECT

public:
    static constexpr qreal kRadius = 12;
    explicit LobbyCard(QWidget* parent = nullptr, bool scanlines = false);

    void setBorderColor(const QColor& color);
    // A translucent wash over the panel, so a state's color fills the card
    // and not just its edge. An invalid color removes it.
    void setFillTint(const QColor& color);
    // The lobby's Docked layout: square, edge to edge with the panels around
    // it, whose dividers draw the lines between them. It has no border of its
    // own then, only a 1 px rule on each of the edges given (the play bar's
    // foot), in the border's color.
    void setDocked(bool docked, Qt::Edges rules = {});
    bool isDocked() const { return m_docked; }
    // An enclosing card paints the shared background and border.
    void setFrameless(bool frameless) { m_frameless = frameless; update(); }

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    bool m_scanlines;
    QColor m_borderColor;
    QColor m_fillTint;
    bool m_frameless = false;
    bool m_docked = false;
    Qt::Edges m_rules;
};

// The top bar's background.
class LobbyBand : public QFrame
{
    Q_OBJECT

public:
    using QFrame::QFrame;

protected:
    void paintEvent(QPaintEvent* event) override;
};

// The four port colours as a hairline under the top bar.
class PortStripe : public QWidget
{
    Q_OBJECT

public:
    explicit PortStripe(QWidget* parent = nullptr);

protected:
    void paintEvent(QPaintEvent* event) override;
};

// The RMG-K logo beside the wordmark, drawn from its SVG so it stays sharp at
// any pixel ratio.
class BrandMark : public QWidget
{
    Q_OBJECT

public:
    explicit BrandMark(QWidget* parent = nullptr);

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    QSvgRenderer* m_renderer = nullptr;
    // The dark theme's drawing. It is the same as the light one for now (the
    // orange logo reads on the dark marquee as is), but stays its own file so
    // the dark theme can get its own colors again.
    QSvgRenderer* m_darkRenderer = nullptr;
};

class LedDot : public QWidget
{
    Q_OBJECT

public:
    explicit LedDot(QWidget* parent = nullptr);
    void setColor(const QColor& color);
    // A slow on-air breathe. It only ticks while the dot is on screen, so a
    // pulsing LED in a hidden or minimized window costs nothing.
    void setPulsing(bool pulsing);
    // Where the dot's middle goes, top to bottom in its own coordinates, asked
    // each time it paints, so it can sit level with text beside it. Without
    // one it's the widget's middle.
    void setCenterY(std::function<qreal()> centerY);

protected:
    void paintEvent(QPaintEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private:
    QColor m_color;
    QTimer* m_pulse = nullptr;
    int m_pulseStep = 0;
    std::function<qreal()> m_centerY;
};

class Spinner : public QWidget
{
    Q_OBJECT

public:
    explicit Spinner(int side, QWidget* parent = nullptr);
    void setColors(const QColor& track, const QColor& head);

protected:
    void paintEvent(QPaintEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private:
    QTimer* m_timer;
    int m_angle = 0;
    QColor m_track;
    QColor m_head;
};

// The small square in front of a section's heading; on air it's a red dot.
class SectionMarker : public QWidget
{
    Q_OBJECT

public:
    enum class Kind { Plain, OnAir };

    explicit SectionMarker(Kind kind, QWidget* parent = nullptr);

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    Kind m_kind;
};

// A section's heading text.
QLabel* makeSectionLabel(const QString& text, QWidget* parent);
// Moves a display-font label's text down onto the middle of its box (see
// LobbyTheme::pixelTextDrop). Call it after setting the font.
void centerDisplayCaps(QLabel* label);

// The player's initial on an accent tile, for the top bar's user chip.
class UserAvatar : public QWidget
{
    Q_OBJECT

public:
    explicit UserAvatar(QWidget* parent = nullptr);
    void setInitial(const QString& initial);

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    QString m_initial;
};

// An icon on a tinted square: the play bar's state, or a smaller round one
// beside the room's status line.
class IconBadge : public QWidget
{
    Q_OBJECT

public:
    IconBadge(int side, qreal radius, int iconSide, QWidget* parent = nullptr);
    void setIconAndColors(const QString& icon, const QColor& ink, const QColor& fill);

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    qreal m_radius;
    int m_iconSide;
    QString m_icon;
    QColor m_ink;
    QColor m_fill;
};

// A short status word in a filled box. Live is the red on-air mark; Accent is
// in the color scheme's color.
class StatusTag : public QWidget
{
    Q_OBJECT

public:
    enum class Kind { Neutral, Red, Green, Amber, Purple, Live, Accent, Gold, Blue, Teal, Japan };

    explicit StatusTag(Kind kind = Kind::Neutral, QWidget* parent = nullptr);
    void setTag(Kind kind, const QString& text, const QString& icon = {});

    QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    QFont tagFont() const;

    Kind m_kind;
    QString m_text;
    QString m_icon;
};

// "P1" in the port's colour.
class PortChip : public QWidget
{
    Q_OBJECT

public:
    explicit PortChip(int slot, QWidget* parent = nullptr);
    void setSlot(int slot);

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    int m_slot;
};

class SignalBars : public QWidget
{
    Q_OBJECT

public:
    explicit SignalBars(QWidget* parent = nullptr);
    void setPing(int ms, bool estimate);

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    int m_ms = -1;
    bool m_estimate = false;
};

// One pip per seat, filled in port colours.
class SeatPips : public QWidget
{
    Q_OBJECT

public:
    explicit SeatPips(QWidget* parent = nullptr);
    void setSeats(int filled, int total);

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    int m_filled = 0;
    int m_total = 0;
};

class CountryFlag : public QWidget
{
    Q_OBJECT

public:
    explicit CountryFlag(QWidget* parent = nullptr);
    // Hides itself when there's no flag to show.
    void setCountry(const QString& country);

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    QString m_country;
};

// The connection type as a small symbol, drawn so it stays crisp and needs no
// platform font to have the glyph.
class ConnectionGlyph : public QWidget
{
    Q_OBJECT

public:
    explicit ConnectionGlyph(QWidget* parent = nullptr);
    void setConnection(const QString& connection);

    static QString displayName(const QString& connection);
    // The lobby icon for a connection ("ethernet-line", "wifi-line"), or none.
    static QString iconName(const QString& connection);
    static void paintSymbol(QPainter& painter, const QRectF& rect, const QString& connection, const QColor& color);

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    QString m_connection;
};

// A game's tile: an N64 Game Pak whose label is the game's cover art when the
// library has one, otherwise its initials.
class CartridgeTile : public QWidget
{
    Q_OBJECT

public:
    enum class Size { Small, Normal, Large }; // 42x29, 64x44, 84x56

    explicit CartridgeTile(Size size = Size::Normal, QWidget* parent = nullptr);

    void setGame(const QString& gameName, const QString& coverPath = QString());
    void setTileSize(Size size);

    // The same Game Pak at any size (the ROM grid draws it large).
    static void paintCartridge(QPainter& painter, const QRectF& rect, const QString& gameName, const QPixmap& cover);

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    Size m_size;
    QString m_game;
    QString m_coverPath;
};

// A game as a small rounded square, for lists: its cover art, or its initials
// on its colour.
class GameBadge : public QWidget
{
    Q_OBJECT

public:
    explicit GameBadge(int side, QWidget* parent = nullptr);

    void setGame(const QString& gameName, const QString& coverPath = QString());

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    QString m_game;
    QString m_coverPath;
};

// A stepper for a frame count, with an optional reset chip.
// edited() fires only on the user's own changes.
class FrameStepper : public QWidget
{
    Q_OBJECT

public:
    FrameStepper(int minimum, int maximum, QWidget* parent = nullptr);

    void setValue(int value);
    int value() const { return m_value; }
    void setAutomatic(bool automatic);
    bool isAutomatic() const { return m_automatic; }
    // Show the reset chip with labels for the default and custom states.
    void setChipLabels(const QString& automaticLabel, const QString& manualLabel);
    // Small, for a port's delay box: buttons this big, and the number in the
    // width between them. No chip.
    void setCompact(int side);

signals:
    void edited();

protected:
    void changeEvent(QEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;

private:
    void refreshValue();
    void step(int delta);
    void refresh();

    int m_minimum;
    int m_maximum;
    int m_value;
    bool m_automatic = true;
    bool m_compact = false;
    QString m_automaticLabel;
    QString m_manualLabel;
    IconButton* m_minus;
    IconButton* m_plus;
    QLabel* m_valueLabel;
    QPushButton* m_chip;
};

// A small on/off chip with a word in it (AUTO on a port's delay box): lit in
// the accent while it's on.
class ChipToggle : public QCheckBox
{
    Q_OBJECT

public:
    explicit ChipToggle(const QString& text, QWidget* parent = nullptr);

    void setChipHeight(int height);

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override { return sizeHint(); }

protected:
    void paintEvent(QPaintEvent* event) override;
    bool hitButton(const QPoint& pos) const override { return rect().contains(pos); }

private:
    QFont chipFont() const;

    int m_height = 14;
};

// Your own input delay, set on your port: the delay box with an Auto chip by
// its label and a stepper in place of its number. Slim, it's one line (the
// label when there's room, the chip, then the stepper) unless it's stacked.
class DelayControl : public QWidget
{
    Q_OBJECT

public:
    DelayControl(const QString& title, const QString& autoText, QWidget* parent = nullptr);

    FrameStepper* stepper() const { return m_stepper; }
    ChipToggle* autoChip() const { return m_auto; }
    // The label and the controls on one line, this tall; 0 for two lines.
    void setSlim(int height);
    // Slim, the controls on two lines after all, as tall as a full-size box,
    // keeping their slim size. Setting slim puts them back on one.
    void setStacked(bool stacked);
    // The least width on one line (slim) and on two.
    int lineWidth() const;
    int stackedWidth() const;

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

protected:
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void changeEvent(QEvent* event) override;

private:
    static QFont titleFont();
    int titleWidth() const;
    int stepperWidth() const;
    bool oneLine() const { return m_slim > 0 && !m_stacked; }
    // On one line: whether the label fits beside the chip and the stepper.
    bool titleShown() const;
    void place();
    void refit();

    QString m_title;
    int m_slim = 0;
    bool m_stacked = false;
    FrameStepper* m_stepper;
    ChipToggle* m_auto;
};

// A checkbox drawn as a switch, with a title and a line of explanation. The
// knob slides when the switch changes on screen; a hidden one just takes its
// new place.
class ToggleSwitch : public QCheckBox
{
    Q_OBJECT

public:
    explicit ToggleSwitch(const QString& title, QWidget* parent = nullptr);

    void setSubText(const QString& text);
    // As a row of a lobby menu: the icon and the words in the menu's columns,
    // the switch at the right, and the row lit like a menu item under the
    // pointer or keyboard focus.
    void setMenuRow(const QString& iconName);

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

protected:
    void paintEvent(QPaintEvent* event) override;
    bool hitButton(const QPoint& pos) const override;
    // setChecked (even with signals blocked) ends in checkStateSet; a click or
    // Space ends in nextCheckState, which Qt runs with checkStateSet held back.
    void checkStateSet() override;
    void nextCheckState() override;
    qreal knobPosition() const { return m_knob; }
    void focusInEvent(QFocusEvent* event) override;
    void focusOutEvent(QFocusEvent* event) override;
    // A menu row flips on Return too, and keeps the menu open.
    void keyPressEvent(QKeyEvent* event) override;

private:
    void slideKnob();
    void paintMenuRow(QPainter& painter);

    QString m_subText;
    QString m_menuIcon;      // set: a menu row
    bool m_keyFocus = false; // reached with the keyboard, so lit
    // Where the knob is drawn: 0 off, 1 on, in between while it slides.
    qreal m_knob = 0.0;
    QVariantAnimation* m_slide = nullptr;
};

// A segmented control embedded in a menu. Left / Right picks a choice,
// while Up / Down and Escape still reach the menu.
class SegmentedChoice : public QWidget
{
    Q_OBJECT
    Q_PROPERTY(QString current READ current)

public:
    explicit SegmentedChoice(QWidget* parent = nullptr);

    void addChoice(const QString& key, const QString& iconName, const QString& text);
    // Without a signal.
    void setCurrent(const QString& key);
    QString current() const;
    QSize sizeHint() const override;

signals:
    void picked(const QString& key);

protected:
    void mousePressEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void changeEvent(QEvent* event) override;

private:
    SegmentedControl* m_control;
    QStringList m_keys;
};

// One player's seat in a room. The dialog owns the seat logic; this is the
// card's look and its three moods: open, playing, and waiting to join.
class PortCard : public QFrame
{
    Q_OBJECT

public:
    explicit PortCard(int slot, QWidget* parent = nullptr);

    void showOpen(const QString& hint);
    // isSelf: played on this PC. selfTag names how, in place of "You".
    void showPlayer(const QString& name, bool isSelf, bool isHost, const QString& selfTag = QString());
    void setCountry(const QString& country, const QString& tooltip);
    void setConnection(const QString& connection);
    void setDelay(int frames);
    // Your own seat: the delay you set, in place of the one it shows. The
    // control stays the caller's; nullptr gives the shown delay back (the
    // control stays hidden in the card until it's put somewhere else).
    void setDelayControl(DelayControl* control);
    DelayControl* delayControl() const { return m_delayControl; }
    // Another player on your PC: their delay is yours, which this says (a
    // mark by the label, and tip as its tooltip). Empty: their own.
    void setDelayShared(const QString& tip);

    // What the Link stat shows: this client, a measured ping, or the state of
    // a connection that isn't up yet.
    void setLinkLocal();
    void setLinkPing(int ms);
    void setLinkConnecting(int attempt, int maxAttempts);
    void setLinkStatus(const QString& text, LobbyTheme::Role role);

    // A member seated beside a running match they aren't in yet.
    void setWaitingToJoin(bool waiting);
    void setAdmitVisible(bool visible);

    void setHostTools(bool dragHandle, bool kick);
    // A seat drag: the card being moved fades where it was; the seat under the
    // pointer, the one it would swap with, gets a ring.
    void setLifted(bool lifted);
    void setDropTarget(bool target);

    // Tall, Wide and Tight are cards: wide, the stats are stacked beside the
    // portrait and name, not under them, and tight is that in as little room as
    // it can. Strip and Slim are rows of the room's list view, with the cap on
    // their left: a slim one has a single line. RoomWindow picks, for all the
    // seats at once.
    enum class Mode { Tall, Wide, Tight, Strip, Slim };
    void setMode(Mode mode);
    Mode mode() const { return m_mode; }
    // The least a wide card's width can be, and a tight one's.
    int wideMinimumWidth() const { return m_wideMinimum; }
    static constexpr int kTightWidth = 210;
    static int stripHeight(Mode mode);
    // What a strip's host tools need, and the room it keeps for them: the same
    // on every strip, so their stats line up.
    int toolsWidth() const;
    void reserveTools(int width);

    QWidget* dragHandle() const { return m_dragHandle; }
    // The whole colored cap: a drag can start anywhere on it, or on the grip.
    QWidget* dragArea() const { return m_cap; }
    IconButton* kickButton() const { return m_kick; }
    LobbyButton* admitButton() const { return m_admit; }
    int slotNumber() const { return m_slot; }
    bool isOpen() const { return m_open; }

protected:
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;

private:
    class Portrait;
    class StatBox;
    class NameLabel;

    bool isStrip() const { return m_mode == Mode::Strip || m_mode == Mode::Slim; }
    bool isWide() const { return m_mode == Mode::Wide || m_mode == Mode::Tight; }
    // Lays the same widgets out for the mode.
    void arrange();
    void arrangeCard();
    void arrangeStrip();
    void refreshBottom();
    // Shows the tags there's room for, and returns the width they take.
    int refreshTags(int room);
    // The least the name's column needs in a wide seat.
    int wideNameWidth() const;
    // The name keeps its line while the badges fit beside it; otherwise they
    // go on the line under it, and the name wraps if it needs more than one.
    // On a strip they all stay on one line.
    void refreshNameLayout();
    // What the connection state shows above the stats. A member waiting to join
    // isn't in the match yet, so there's no connection to report on.
    void refreshConnecting();

    int m_slot;
    bool m_open = true;
    bool m_self = false;
    bool m_connecting = false;
    bool m_waiting = false;
    bool m_admitVisible = false;
    bool m_dropTarget = false;
    Mode m_mode = Mode::Tall;
    int m_toolsWidth = 0;
    int m_wideMinimum = 0;

    QBoxLayout* m_root = nullptr;
    QWidget* m_cap = nullptr;
    QLabel* m_capLabel = nullptr;
    QWidget* m_hostBadge = nullptr;
    IconLabel* m_crown = nullptr;
    QLabel* m_hostText = nullptr;
    QWidget* m_tools = nullptr;
    IconLabel* m_dragHandle = nullptr;
    IconButton* m_kick = nullptr;

    QWidget* m_openPage = nullptr;
    QLabel* m_openSlot = nullptr;
    QLabel* m_openWord = nullptr;
    QLabel* m_openHint = nullptr;

    QWidget* m_playerPage = nullptr;
    QBoxLayout* m_statsLayout = nullptr;
    Portrait* m_portrait = nullptr;
    NameLabel* m_name = nullptr;
    QHBoxLayout* m_nameRow = nullptr;
    QHBoxLayout* m_badgeRow = nullptr;
    StatusTag* m_youTag = nullptr;
    CountryFlag* m_flag = nullptr;
    ConnectionGlyph* m_connectionIcon = nullptr;
    QWidget* m_progress = nullptr;
    QLabel* m_progressHint = nullptr;
    StatusTag* m_waitingTag = nullptr;
    QWidget* m_stats = nullptr;
    StatBox* m_linkStat = nullptr;
    StatBox* m_delayStat = nullptr;
    StatBox* m_waitingStat = nullptr;
    DelayControl* m_delayControl = nullptr;
    LobbyButton* m_admit = nullptr;
};

} // namespace Dialog
} // namespace UserInterface

#endif // LOBBYWIDGETS_HPP
