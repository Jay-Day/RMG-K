#ifndef LOBBYTHEME_HPP
#define LOBBYTHEME_HPP

// Built without netplay too: the main window's header, ROM list and status
// bar are drawn from the same tokens, fonts and icons.

#include <QBrush>
#include <QColor>
#include <QFont>
#include <QIcon>
#include <QPixmap>
#include <QRectF>
#include <QString>

class QPainter;
class QPointF;

namespace UserInterface
{
namespace Dialog
{
namespace LobbyTheme
{

// The application's colours (the lobby's first): console charcoal when the
// appearance is dark, Famicom cream when it's light (AppTheme picks, from the
// Settings or the lobby's menu). Painted widgets read these on every paint and
// the style sheets are generated from them, so nothing else hard-codes a colour.
// P2 keeps its port blue; the only other blue is a room's muted Waiting state.
struct Tokens
{
    bool dark;

    QColor bg;
    QColor panel, panelB, panel2, raise, well, tint;
    QColor line, line2;
    QColor ink, ink2, muted, faint;
    QColor port1, port2, port3, port4;
    // The accent's (see ColorScheme). A primary button is accentHi over
    // primaryFill, bordered accentLo, on an accentLip lip, labelled onAccent.
    // accent marks focus, selection and the like; accentInk is text in it;
    // onAccent is also the text on any other accent fill.
    QColor accent, accentHi, accentLo, accentLip, accentTint, accentInk;
    QColor primaryFill, onAccent;
    // A switch that's on: close in shade to the primary button, so the two
    // read as one family (green dark's ok green, green light's accent; cream's
    // a step off the button).
    // switchOff is the track when it's off. The knob is switchKnob when on and
    // panel when off; switchKnobEdge outlines it where it would fade into a
    // pale track (transparent for none).
    QColor switchOn, switchOff, switchKnob, switchKnobEdge;
    QColor live, liveBg, liveTint;
    QColor ok, okTint, warn, warnTint, bad;
    // Presence dots: in a room (cyan-teal, apart from online's green and
    // away's grey) and watching.
    QColor stateRoom, stateWatch, watchTint;
    // A room waiting for its next match: informational, not a go-ahead.
    QColor stateWaiting;
    // The grey a port colour fades toward on a seat that's out of the match.
    QColor portDim;
    // A secondary button is secondaryA over secondaryB, bordered
    // secondaryBorder, on a secondaryLip lip: on dark, a lighter grey than any
    // surface it sits on, so the button reads as tall as a primary beside it.
    // flatLip is the lip under a face that isn't raised (a disabled button, a
    // field lined up with buttons, a flat button's hover): the face's outline
    // carried down on dark, so the box keeps the buttons' height.
    QColor secondaryA, secondaryB, secondaryBorder, secondaryLip, flatLip;
    // The app's own windows' buttons (the main window's header, the Replays
    // window): a darker step than the lobby's secondary, close to a disabled
    // button's shade, so a row of them reads as one. Same in every scheme.
    QColor chromeA, chromeB, chromeBorder;
    // Red for what means stop rather than "the main action" (Shutdown's power
    // icon), whatever the color scheme.
    QColor alertInk;
    QColor bandA, bandB;
    QColor cartA, cartB;
    QColor stat, scan;

    QColor segmentTint() const
    {
        QColor tintColor = accentTint;
        tintColor.setAlphaF(dark ? 0.30 : 0.22);
        return tintColor;
    }
};

// Text colours a widget can follow across a theme change.
enum class Role { Ink, Ink2, Muted, Faint, Accent, Ok, Warn, Bad, Live, Watch };

// The accent: the color of primary buttons, selection and focus, in every
// window. Green (the default) and Cream (cream on dark, ink on light) are
// drawn by hand. The other presets and custom colors keep their chosen fill
// in both modes. Labels, accent-colored text, tints and shading adapt to it.
// Read from the settings on first use; setColorScheme and setCustomAccent
// store it and restyle the whole application (AppTheme::refresh), every
// window the way it does for a palette change.
enum class ColorScheme { Green, Cream, Blue, Teal, Purple, Pink, Red, Orange, Gold, Custom };
// store false: only this process restyles (a preview in Settings, or a live
// replay viewer window told by the main window, which stored the choice).
// Custom takes customAccent(), or is Green while no color was ever picked.
void setColorScheme(ColorScheme scheme, bool store = true);
ColorScheme colorScheme();
// Custom, with this color (opaque).
void setCustomAccent(const QColor& color, bool store = true);
// The custom color last picked, kept while a preset is chosen; invalid when
// none ever was.
QColor customAccent();
// The choice as one number, for the live replay viewer windows' pipe: the
// ColorScheme, or for a custom color kCustomAccentFlag | 0xRRGGBB.
constexpr int kCustomAccentFlag = 0x01000000;
int accentCode();
void setAccentCode(int code, bool store = true);
// Changes whenever light or dark or the accent does: for widgets that
// remember what they styled.
int styleKey(bool dark);

// The application's light or dark (AppTheme::isDark) and its tokens. There is
// one appearance for every window: isDark() and appIsDark() are the same, as
// are tokens() and appTokens(); both names stay for the code that reads them.
bool isDark();
const Tokens& tokens();
bool appIsDark();
const Tokens& appTokens();
const Tokens& tokensFor(bool dark);
// Built on first use and kept for the whole run, so a reference stays good.
const Tokens& tokensFor(bool dark, ColorScheme scheme);
QColor roleColor(Role role);
QColor portColor(int slot);

// amountOfA is a's share of the result. Alpha is mixed too.
QColor mix(const QColor& a, const QColor& b, qreal amountOfA);
QString css(const QColor& color);

// Josefin Sans Bold for labels and big numbers: an outline face, so it stays
// sharp at any display scale (the pixel font Silkscreen blurred at 125%). It
// has no kana, so Japanese falls back to the system UI font at the same size.
// Small labels in it take the "heading" role rather than "ink2".
QFont pixelFont(int px, qreal letterSpacing = 0.0);
// Josefin's capitals sit high in its line box: how far to move a line of them
// down so AlignVCenter centers the letters themselves. 0 for any other font.
qreal pixelTextDrop(const QFont& font);
// Audiowide, for the RMG-K wordmark only.
QFont brandFont(int px, qreal letterSpacing = 0.0);
// The first character of a name, for avatars. Can be two code units.
QString nameInitial(const QString& name);
QFont uiFont(int px, QFont::Weight weight = QFont::Normal);

// The point nearest to it on the device's pixel grid. The widget's offset in
// the window counts (at 125% a widget at y 6 starts 7.5 device pixels down),
// and halves always round the same way, so a layout rounds alike wherever the
// window puts it.
QPointF snapToDevice(const QPainter& painter, const QPointF& point);
// The baseline that puts the middle of the font's capitals on centerY,
// measured from the ink of a capital H rather than from the line box (whose
// ascent and descent are uneven in both Josefin Sans and Segoe UI).
qreal capBaseline(const QFont& font, qreal centerY);

// A tinted icon from the lobby's resources, sized for the given pixel ratio.
// A name starting with ":/" is taken as the SVG's full resource path.
QPixmap icon(const QString& name, const QColor& color, int px, qreal devicePixelRatio);
// A segmented control's icon, in full ink while its segment is checked, as the
// segment's text is: by name, or from its two pixmaps.
QIcon segmentIcon(const QString& name, int px, qreal devicePixelRatio);
QIcon segmentIcon(const QPixmap& plain, const QPixmap& checked);

// The lobby's raised button, drawn with a lip the face presses into. lip is 0
// for a flat button. Returns the face, where the label goes (it moves down
// with a press), and sets ink to the label's color.
// Chrome is a secondary button in the app's own windows (chromeA and chromeB).
// Alert is a solid red button with white ink (the main window's Shutdown).
// Every button in the application is drawn by it (the push buttons of the
// app's own windows by AppTheme's style, the lobby's and the main window's
// header by their own widgets), so they share one radius (kButtonRadius, or
// less when asked), one lip (a raised kind keeps its lip when disabled, so it
// doesn't change shape), one top highlight and one set of states. Chrome is
// drawn as Secondary: one secondary look everywhere.
enum class ButtonKind { Primary, Secondary, Ghost, Danger, Chrome, Alert };
constexpr qreal kButtonRadius = 7.0;
QRectF paintButton(QPainter& painter, const QRectF& outer, const Tokens& t, ButtonKind kind,
                   bool enabled, bool hover, bool down, qreal radius, int lip, bool dashed,
                   QColor* ink);
// A button's lip for its height: 3 px, or 2 on a button under 30 px.
int buttonLip(qreal height);

// The ink of a pixmap (its pixels that aren't transparent), in its device
// independent coordinates; an empty rect for a blank one.
QRectF inkBounds(const QPixmap& pixmap);
// A button's content, an icon (may be null) and a label (may be empty), as
// one block centered on the face by what's drawn: as much room left and
// right of the ink (not of the icon's box or the text's advance), the icon's
// ink and the middle of the label's capitals on the face's middle line, on
// the device's pixel grid. gap is the room between the icon's ink and the
// label's. The label is elided to the face less minPadding a side.
void paintButtonContent(QPainter& painter, const QRectF& face, const QPixmap& icon, const QString& text,
                        const QFont& font, const QColor& ink, qreal gap, qreal minPadding);

// The bundled country flag at 15x10, or a null pixmap when there isn't one.
QPixmap flag(const QString& country, qreal devicePixelRatio);

QColor pingColor(int ms);
// Three signal bars with their bottom-left corner at origin. ms < 0 lights none.
void paintPingBars(QPainter& painter, const QPointF& origin, int ms, bool estimate);
// A 16x14 icon for a ping limit: the bars that ping would light, or an
// infinity sign in ink for no limit (0).
QPixmap pingLimitIcon(int maxPingMs, const QColor& ink, qreal devicePixelRatio);

// Horizontal scanlines over rect, clipped by the painter's current clip.
void paintScanlines(QPainter& painter, const QRectF& rect, const QColor& color);

// A brush for a top-to-bottom gradient, top at y and bottom at y + height (in
// the painter's coordinates), drawn at devicePixelRatio. Its rows are
// dithered: a panel's gradient spans only a few color steps over hundreds of
// pixels, which a plain QLinearGradient shows as bands.
QBrush verticalGradientBrush(const QColor& top, const QColor& bottom, qreal y, qreal height,
                             qreal devicePixelRatio);

// Initials and label colour for a game with no cover art ("SR" for Smash Remix).
QString gameInitials(const QString& gameName);
QColor gameHue(const QString& gameName);

// Shared by the application and the lobby's window-level stylesheet.
QString segmentStyleSheet(const Tokens& t);

// The stylesheet covering everything that isn't custom painted.
QString styleSheet();

} // namespace LobbyTheme
} // namespace Dialog
} // namespace UserInterface

#endif // LOBBYTHEME_HPP
