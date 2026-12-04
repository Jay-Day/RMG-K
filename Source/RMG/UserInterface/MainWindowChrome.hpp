#ifndef MAINWINDOWCHROME_HPP
#define MAINWINDOWCHROME_HPP

#include <QAbstractButton>
#include <QList>
#include <QPointer>
#include <QString>
#include <QToolButton>
#include <QWidget>

class QAction;
class QLabel;
class QLineEdit;
class QMenu;
class QSvgRenderer;
class QTimer;

namespace UserInterface
{
// The main window's header band and status bar, drawn in the lobby's design
// language (LobbyTheme's tokens, fonts and icons). They follow the
// application's light or dark, as the lobby does when it follows the app.

// A header button that stands for a QAction: its text, tooltip, enabled and
// checked state are the action's, so the rules that enable it (netplay,
// emulation state) stay with the action.
class HeaderButton : public QToolButton
{
    Q_OBJECT

  public:
    enum class Kind
    {
        Raised,  // a raised button in the app's chrome shade: icon and label
        Primary, // the lobby's primary button
        Flat,    // icon only, no box until hovered
        Segment, // a part of the save state group
    };
    enum class IconTint
    {
        Ink,
        Ok,      // Start ROM's green play triangle
        Accent,  // Shutdown's red while a game runs
    };

    HeaderButton(QAction* action, const QString& iconName, Kind kind, QWidget* parent);

    // A label in place of the action's text (the tooltip keeps the action's).
    void SetLabel(const QString& label);
    // Another icon, for a button whose action changes what it does without
    // being checkable (a viewer window's Mute and Unmute).
    void SetIconName(const QString& iconName);
    // Draws the icon its action has in the menus (the action's theme icon,
    // from MainWindow.ui), tinted as the header's own are, so the two can't
    // drift apart; the icon name given at construction is the fallback.
    void SetMenuIcon(bool menuIcon);
    // What it shows while its action is checked (Pause becomes Resume).
    void SetCheckedLook(const QString& label, const QString& iconName);
    void SetIconTint(IconTint tint);
    // Draws the button lit, for the collapsed search while it filters.
    void SetHighlighted(bool highlighted);
    // What a text-only segment (Save, Load) shows without room for its
    // label, and the picker's short label.
    void SetCompactIcon(const QString& iconName);
    void SetCompactLabel(const QString& label);

    void SetLabelShown(bool shown);
    bool IsLabelShown(void) const { return this->labelShown; }
    // The width with or without its label.
    int WidthFor(bool labelShown) const;
    QString Label(void) const;

    QSize sizeHint(void) const override;
    QSize minimumSizeHint(void) const override;

  protected:
    void paintEvent(QPaintEvent* event) override;
    void enterEvent(QEnterEvent* event) override;
    void leaveEvent(QEvent* event) override;

  private:
    QString currentIconName(void) const;
    bool hasIcon(void) const;

    Kind kind;
    QString iconName;
    QString compactIconName;
    QString label;
    QString compactLabel;
    QString checkedLabel;
    QString checkedIconName;
    IconTint iconTint = IconTint::Ink;
    bool highlighted = false;
    bool labelShown = true;
    bool menuIcon = false;
};

// The header band in place of the old toolbar. It lives in the window's
// QToolBar, so View > Toolbar, the saved toolbar area and the game window's
// size sums keep working. Labels drop when the window gets narrow, in a set
// order, so everything stays on one row with no overflow menu.
class MainHeader : public QWidget
{
    Q_OBJECT

  public:
    struct Actions
    {
        QAction* startRom = nullptr;
        QAction* shutdown = nullptr;
        QAction* netplay = nullptr;
        QAction* replays = nullptr;
        QAction* pause = nullptr;
        QAction* reset = nullptr;
        QAction* screenshot = nullptr;
        QAction* saveState = nullptr;
        QAction* loadState = nullptr;
        QAction* fullscreen = nullptr;
        QAction* input = nullptr;
        QAction* plugins = nullptr;
        QAction* settings = nullptr;
        // System > Current Save State, the slot picker's menu
        QMenu* saveSlotMenu = nullptr;
        // the Reset button's label (System > Reset)
        QString resetLabel;
        // Netplay and Replays (built with netplay)
        bool showNetplay = false;

        // A live replay viewer window's row instead (--stream-viewer): Stop
        // Watching in Shutdown's place, then Mute and Screenshot, Fullscreen at
        // the right, and status (the catch-up progress) in the space between.
        // The other actions are left out.
        bool viewer = false;
        QAction* mute = nullptr;
        QLabel* status = nullptr;
    };

    MainHeader(const Actions& actions, QWidget* parent);

    // A viewer window's sound is off: Mute shows Unmute's icon (its label is
    // the action's text).
    void SetMuted(bool muted);

    // A game is running: Shutdown, Pause, Reset, Screenshot and save states
    // in place of Start ROM, Netplay and Replays, and no search.
    void SetPlaying(bool playing);
    bool IsPlaying(void) const { return this->playing; }
    void SetSaveSlot(int slot);

    void SetSearchText(const QString& text);
    QString GetSearchText(void) const;
    // Focuses the search field; false when it's collapsed to its icon.
    bool FocusSearch(void);
    bool IsSearchCollapsed(void) const { return this->searchCollapsed; }

    // The fixed height of the band.
    static int BandHeight(void);

    // Restyles the search field for the application's light or dark.
    void RefreshTheme(void);

    // For tests: which labels show at the current width.
    QStringList ShownLabels(void) const;
    bool IsWordmarkShown(void) const { return this->wordmarkShown; }
    bool IsBrandShown(void) const { return this->brandShown; }
    int SearchWidth(void) const;

    QSize sizeHint(void) const override;
    QSize minimumSizeHint(void) const override;

  signals:
    void SearchTextChanged(const QString& text);
    // The collapsed search's icon was pressed.
    void SearchRequested(void);

  protected:
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void changeEvent(QEvent* event) override;
    bool eventFilter(QObject* object, QEvent* event) override;

  private:
    struct Layout
    {
        QList<HeaderButton*> labeled;   // buttons that show their label
        bool brand = true;
        bool wordmark = true;
        bool searchCollapsed = false;
        bool saveGroupCompact = false;
    };

    // The changes, in order, made as the window narrows.
    enum class Drop
    {
        Label,
        Wordmark,
        SearchIcon,
        SaveGroup,
        Brand,
    };
    struct Step
    {
        Drop drop;
        HeaderButton* button = nullptr;
    };

    QList<HeaderButton*> leftButtons(void) const;
    QList<HeaderButton*> rightButtons(void) const;
    QList<HeaderButton*> saveGroupButtons(void) const;
    QList<Step> steps(void) const;
    Layout layoutAfter(int stepCount) const;
    // The width needed, with the search field (when shown) at its narrowest.
    int requiredWidth(const Layout& layout) const;
    int brandWidth(bool wordmark) const;
    int saveGroupWidth(bool compact) const;
    void applyLayout(const Layout& layout, int extra);
    void scheduleRelayout(void);
    void relayout(void);
    void applySearchStyle(void);
    void centerSearchText(void);
    void updateSlotLabel(void);
    bool isShown(HeaderButton* button) const;
    bool dividerAfter(HeaderButton* button) const;
    // The search field shows with the ROM list (not in a game, not in a viewer).
    bool showsSearch(void) const { return !this->playing && !this->viewer; }

    bool playing = false;
    bool viewer = false;
    bool netplayButtons = false;
    int saveSlot = 0;
    bool brandShown = true;
    bool wordmarkShown = true;
    bool searchCollapsed = false;
    int styledDark = -1;

    HeaderButton* startRom = nullptr;
    HeaderButton* shutdown = nullptr;
    HeaderButton* netplay = nullptr;
    HeaderButton* replays = nullptr;
    HeaderButton* pause = nullptr;
    HeaderButton* reset = nullptr;
    HeaderButton* screenshot = nullptr;
    HeaderButton* saveSlotButton = nullptr;
    HeaderButton* saveState = nullptr;
    HeaderButton* loadState = nullptr;
    HeaderButton* fullscreen = nullptr;
    HeaderButton* input = nullptr;
    HeaderButton* plugins = nullptr;
    HeaderButton* settings = nullptr;
    HeaderButton* mute = nullptr;
    QLabel* status = nullptr;
    HeaderButton* searchButton = nullptr;
    QAction* searchAction = nullptr;
    QLineEdit* searchEdit = nullptr;
    QAction* searchIconAction = nullptr;

    // the save state group's frame and the search field's box (with their lips)
    QWidget* saveGroup = nullptr;
    QWidget* searchBox = nullptr;

    // where the dividers and the brand are drawn
    QList<int> dividers;
    QRect brandRect;

    QSvgRenderer* brandRenderer = nullptr;
    // the dark theme's drawing of the mark, as the lobby's BrandMark has it
    QSvgRenderer* brandDarkRenderer = nullptr;
    QTimer* relayoutTimer = nullptr;
    QSize lastSizeHint;
    QSize lastMinimumSize;
};

// A plugin's name in the status bar that opens its settings, as the matching
// Settings menu item does (and does nothing when that item is disabled).
class PluginLink : public QAbstractButton
{
    Q_OBJECT

  public:
    PluginLink(QAction* action, QWidget* parent);

    QSize sizeHint(void) const override;
    QSize minimumSizeHint(void) const override;

  protected:
    void paintEvent(QPaintEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void enterEvent(QEnterEvent* event) override;
    void leaveEvent(QEvent* event) override;

  private:
    void syncWithAction(void);

    QPointer<QAction> action;
};

// The plugin links at the status bar's right. The ones that don't fit drop
// from the right (RSP first, graphics last) rather than being cut off.
class PluginLinks : public QWidget
{
    Q_OBJECT

  public:
    enum Plugin
    {
        Graphics,
        Input,
        Audio,
        Rsp,
        Count
    };

    PluginLinks(QAction* graphics, QAction* input, QAction* audio, QAction* rsp, QWidget* parent);

    // An empty name hides that plugin's link.
    void SetPlugin(Plugin plugin, const QString& name, const QString& toolTip);
    PluginLink* Link(Plugin plugin) const { return this->links[plugin]; }

    QSize sizeHint(void) const override;
    QSize minimumSizeHint(void) const override;

  protected:
    void resizeEvent(QResizeEvent* event) override;

  private:
    void placeLinks(void);

    PluginLink* links[Count] = {};
};

// The stylesheets the header's toolbar and the status bar take.
QString MainToolBarStyleSheet(void);
QString MainStatusBarStyleSheet(void);
// A short name for a plugin file, for the status bar: "GLideN64" for
// mupen64plus-video-GLideN64.dll.
QString PluginShortName(const QString& fileName, int pluginType);
} // namespace UserInterface

#endif // MAINWINDOWCHROME_HPP
