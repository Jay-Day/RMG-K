#ifndef APPTHEME_HPP
#define APPTHEME_HPP

// The application's one look: the rollback lobby's themes (LobbyTheme's
// tokens) on every window, the lobby's own and the plugins' alike.
//
// The appearance (System, Dark or Light) is stored in SettingsID::GUI_Theme;
// the accent (Green, Cream, a preset or a custom color: LobbyTheme's
// ColorScheme) is LobbyTheme's, stored by LobbyTheme::setColorScheme and
// setCustomAccent. Either one changes the whole application live:
// the application palette and style sheet are rebuilt from the tokens and
// every top-level window is sent a QEvent::PaletteChange.
//
// What every window gets without asking, from the application palette and
// style sheet (QApplication-wide, so plugin dialogs in other DLLs get it too):
//
//   * Fusion as the base style, with the old Modern theme's item view rules:
//     no dotted focus rectangles, rows selected with a tint of the accent
//     (the text stays in its own color), hover rows tinted faintly.
//   * A palette from the tokens: Window bg, Base well, Text/WindowText ink,
//     Highlight accent, HighlightedText onAccent, Link accentInk,
//     PlaceholderText muted, disabled text faint.
//   * Push buttons: drawn by the style, not the sheet, as the lobby's raised
//     button (LobbyTheme::paintButton, the painter the lobby's and the main
//     window's header buttons use: secondary face, line border, 7px corners,
//     a 3px lip, 34px tall, the icon and label centered by their ink). The
//     default button the code chose (setDefault(true), a QDialogButtonBox's
//     accept button such as its Ok, a message box's default) takes the
//     primary look: the accent fill with onAccent text. It keeps that look
//     while another button has the focus. A button Qt makes the default by
//     itself (an autoDefault button while it has the focus, the first one in
//     a dialog that shows without a default) stays as it is: clicking a
//     button never turns it primary. Enter still works as in any Qt dialog.
//     A style sheet rule that gives a push button a border or background
//     draws it itself instead.
//   * Inputs (QLineEdit, QComboBox, spin boxes, QKeySequenceEdit,
//     QTextEdit/QPlainTextEdit): wells with a 1px line border, 6px corners, an
//     accent border while focused, the lobby's chevrons. A combo box's list
//     drops down below the box (above it where the screen has no room), with
//     rows as tall as a menu's, rather than Fusion's menu over the box.
//   * Check boxes and radio buttons (and the check boxes of items in a list,
//     tree or table): 16px boxes, filled with the accent and a
//     check (or dot) when on. An item with a check box gets a 23px row, the
//     box 6px in from its edge and its text 8px after the box. Group boxes: a
//     9px rounded line border with the title on its top line (centered on
//     the line, which breaks behind it) in the heading color, the text in
//     line with rows laid out 8px in.
//   * Tabs: the lobby chat's tabs (7px rounded top corners, the selected tab
//     joined to a panel-colored pane, the pane's corner under the first tab
//     square whichever tab is current, where the row of tabs starts, accent
//     bar on top; the app's one selection mark, which the Settings list
//     follows too: the surface of what it shows, ink, a 2px accent bar on the
//     outer edge, a faint tint on hover). The accent bar is painted over every
//     tab bar with its tabs on top, clipped to the selected tab's rounded
//     corners, not drawn by the sheet: a sheet that styles tabs of its own
//     keeps 7px top corners and a 2px right margin, and gives the selected
//     tab no accent border. Item views: wells with a line border;
//     header sections in panel2 with muted text and the lobby's sort chevrons.
//   * Menus, menu bars, tool tips, scroll bars, sliders, progress bars,
//     splitter handles and the status bar as the lobby draws them.
//   * A disabled item's icon (a menu entry, a button) faded with its text,
//     unless the icon brings a Disabled pixmap of its own.
//
// DYNAMIC-PROPERTY CONTRACT
// Any widget, in any DLL, opts in by setting a dynamic property; no RMG code
// needs to be linked. Set it before the widget is first shown. To change it
// on a widget already shown, re-polish it afterwards:
//     widget->setProperty("kind", "primary");
//     widget->style()->unpolish(widget);
//     widget->style()->polish(widget);
//
//   QPushButton / QToolButton   "kind"
//       "primary"    the main action: accent fill, onAccent text (the default
//                    button the code chose gets this look by itself)
//       "secondary"  the plain raised button, also on a default button
//       "danger"     destructive: red ink, red edge, no fill
//       "ghost"      quiet: no box until hovered, then the lobby's ghost (a
//                    tint and a line border; also suits icon-only buttons
//                    and bindings in a dense grid); a flat QPushButton and a
//                    QToolButton are drawn this way without any kind
//       "field"      (QPushButton) a value set by clicking it, such as a key
//                    or controller binding: an input's well, as Settings
//                    shows shortcuts. Make it autoDefault(false) as well, so
//                    Enter doesn't press the binding that has focus
//   QPushButton                 "dangerOnHover" = true   the plain raised button
//                                                  whose label turns red while
//                                                  hovered (delete beside add)
//   QPushButton                 "chip" = true      small filter chip (checkable)
//   QPushButton                 "seg" = true       one part of a segmented
//                                                  control (checkable), inside
//   QFrame                      "seg" = true       the segmented control's well
//   QLabel                      "role"
//       "title"      a dialog or page title: display font (Josefin Sans), 20px
//       "section"    a section heading inside a dialog: display font, 14px,
//                    heading color
//       "heading"    heading color only (the font is left alone)
//       "ink2" | "muted" | "faint"           quieter text
//       "ok" | "warn" | "bad" | "accent"     state text colors
//   QFrame                      "card"
//       "true"       a raised panel: panel fill, line border, 10px corners
//       "warn"       a warning note: warn tint, warn-colored edge (a QLabel
//                    is a QFrame: a label can be the note itself, given a
//                    margin)
//   QLineEdit / QComboBox / QAbstractSpinBox / QTextEdit / QPlainTextEdit
//                               "state" = "error"  a red border (bad input)
//   QAbstractItemView           "checkRows" = true every row as tall as a row
//                                                  with a check box, the ones
//                                                  without one too (a tree of
//                                                  sections and checkable items)
//
// The colors themselves are LobbyTheme::Tokens; code linked into RMG can read
// tokens() and paint with them. Plugins can't, and shouldn't hard-code any
// color: the palette and the properties above follow every theme. A plugin
// that paints, or needs a color in a sheet of its own, takes it from the
// palette (palette(mid) in a sheet is the line color, Highlight the accent,
// PlaceholderText the muted text), or reads a role's color from a probe label
// polished with that "role" (its WindowText); it repaints on PaletteChange.
//
// A widget's own setStyleSheet() (or its window's) outranks every rule here
// for whatever it sets, so an old per-dialog sheet keeps winning until it's
// removed; prefer the properties above to new per-widget sheets. The sheet
// sets no fonts (but title/section) and no minimum sizes (but a slider's 20px
// thickness, which its handle needs), so a dialog laid out for the platform
// style keeps its layout; give a narrow button a minimum
// width yourself if it needs one (setMinimumWidth, not a sheet's min-width,
// which lets a layout squeeze the button below its label).
//
// Message boxes and input dialogs (QMessageBox, QInputDialog, the static
// functions included) are fitted as they show: their icons are the lobby's
// state badges (a glyph on a tint: question and information in the accent,
// warning amber, critical red), a box's informative text is muted, no button
// is narrower than 80px or its label, and an input dialog gets 16px margins
// and room for its field. A box's button takes "kind" like any other: set it
// once the box is built and re-polish the button (QMessageBox polishes its
// buttons as it makes them), e.g. "danger" on the Yes that deletes something
// and "secondary" on a default No that shouldn't look like the main action.

#include <QPalette>
#include <QString>

#include "UserInterface/Dialog/Lobby/LobbyTheme.hpp"

class QApplication;
class QPainter;
class QRectF;

namespace UserInterface
{
namespace AppTheme
{

enum class Appearance
{
    System, // follow the operating system's light or dark
    Dark,
    Light,
};

// The GUI_Theme setting's values: "System", "Dark", "Light".
QString settingValue(Appearance appearance);
// recognized is false for anything else (an old theme name, say), which reads
// as System.
Appearance fromSettingValue(const QString& value, bool* recognized = nullptr);

// Applies the stored appearance and color scheme to the application: the
// base style, palette, style sheet, icon theme and native title bars. Call
// once, after the core settings are loaded and before any window shows.
// An old theme name in GUI_Theme is migrated here (see the .cpp); storeMigration
// false keeps the migrated value in memory only (a live replay viewer window,
// whose settings are never saved).
void initialize(QApplication* app, bool storeMigration = true);

Appearance appearance();
// The current light or dark, with System resolved from the operating system.
bool isDark();
// The tokens for the current light or dark and color scheme.
const Dialog::LobbyTheme::Tokens& tokens();

// Changes the appearance for the whole application, live. store: also save it
// to GUI_Theme (false for a preview, or for a viewer window told by the main
// window, which stored it).
void setAppearance(Appearance appearance, bool store = true);

// Rebuilds the palette and style sheet from the current appearance and accent
// and tells every window. LobbyTheme::setColorScheme and setCustomAccent call
// it; nothing else needs to.
void refresh();

// What initialize() and refresh() apply, for the current tokens.
QPalette palette();
QString styleSheet();

// The selected tab's accent bar, for a tab drawn off its place in its tab bar
// (one being dragged). The tab bar's "tabAccentElsewhere" property, set to true,
// keeps the one at its place from being painted.
void paintTabAccent(QPainter& painter, const QRectF& tab);

} // namespace AppTheme
} // namespace UserInterface

#endif // APPTHEME_HPP
