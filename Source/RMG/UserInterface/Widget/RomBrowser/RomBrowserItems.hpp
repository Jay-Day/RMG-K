#ifndef ROMBROWSERITEMS_HPP
#define ROMBROWSERITEMS_HPP

#include <QHash>
#include <QHeaderView>
#include <QSortFilterProxyModel>
#include <QStyledItemDelegate>
#include <QString>

class QTimer;

namespace UserInterface
{
namespace Widget
{
// The list view's columns, in the order the model holds them. The favorite
// star stays the first column on screen; it and Last Played came with the
// refit, and the original nine moved up one (see
// RomBrowserWidget::migrateColumnSettings).
namespace RomBrowserColumn
{
enum : int
{
    Favorite = 0,
    Name,
    InternalName,
    MD5,
    Format,
    FileName,
    FileExtension,
    FileSize,
    GameID,
    Region,
    LastPlayed,
    Count
};
} // namespace RomBrowserColumn

// Item data beside RomBrowserModelData (Qt::UserRole + 1).
enum RomBrowserRole
{
    // bool, on the list's Favorite item and on the grid's item
    RomBrowserFavoriteRole = Qt::UserRole + 10,
    // qint64 seconds since the epoch (0: never), on the list's Last Played
    // item and on the grid's item
    RomBrowserLastPlayedRole,
};

// What the grid sorts by. The list sorts by any column; the grid follows it
// when the list is sorted by name, last played or favorites.
enum class RomBrowserSortField
{
    Name,
    LastPlayed,
    Favorite,
};

// Sorts last played by time and favorites first, with ties in name order
// (A to Z whichever way the column runs), and gives the list's header its
// display-font capitals.
class RomBrowserSortProxy : public QSortFilterProxyModel
{
    Q_OBJECT

  public:
    RomBrowserSortProxy(bool grid, QObject* parent);

    void SetGridSortField(RomBrowserSortField field);
    RomBrowserSortField GridSortField(void) const { return this->gridSortField; }

    QVariant headerData(int section, Qt::Orientation orientation, int role) const override;

  protected:
    bool lessThan(const QModelIndex& left, const QModelIndex& right) const override;

  private:
    bool grid;
    RomBrowserSortField gridSortField = RomBrowserSortField::Name;
};

// Column headers styled as the lobby's lists (this ROM list, the Replays
// list): a label too long for its column ends in an ellipsis, as the cells'
// text does, where the style sheet's padding (and on the sorted column, the
// sort arrow) leaves off. The style draws the section and the arrow; the
// label is drawn here, in the sheets' colors (muted, ink2 under the mouse),
// because Qt clips and elides it differently from one version to the next
// (Qt 6.4 also takes the arrow's room off every label, so an ellipsis that
// fit was cut off).
//
// The last visible column fills the width the others leave (and is never
// narrower than minimumSectionSize). It has no resize handle at its right
// edge, and dragging another column wider stops where the last one would get
// narrower than that, so the list only scrolls sideways when the columns
// can't fit at all (a narrow window). Qt's stretchLastSection asks for the
// same and is taken over: Qt's own kept the last column's first or dragged
// width as a floor, so a horizontal scroll bar came in early, and its right
// edge, at the list's, was an invisible resize handle.
class LobbyListHeader : public QHeaderView
{
  public:
    explicit LobbyListHeader(QWidget* parent);

    void SetFillLastSection(bool fill);
    bool FillsLastSection(void) const { return this->fillLast; }
    // The column filling the width (-1 for none), and the width it had
    // before, which it goes back to when another column is last.
    int FilledSection(void) const { return this->filled; }
    int NaturalSize(int logicalIndex) const;

  protected:
    void paintSection(QPainter* painter, const QRect& rect, int logicalIndex) const override;
    void initStyleOptionForIndex(QStyleOptionHeader* option, int logicalIndex) const override;
    void resizeEvent(QResizeEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;

  private:
    int lastVisibleSection(void) const;
    // The section whose resize handle is at x, as QHeaderView finds it.
    int handleAt(int x) const;
    void takeOverStretch(void);
    void scheduleFill(void);
    void fill(void);
    void onSectionResized(int logicalIndex, int oldSize, int newSize);

    mutable bool paintingSection = false;
    bool fillLast = false;
    bool filling = false;
    int filled = -1;
    QHeaderView::ResizeMode filledMode = QHeaderView::Interactive;
    QHash<int, int> naturalSizes;
    // a column being dragged by its handle, and its width when the drag began
    int dragged = -1;
    int draggedStartSize = 0;
    QTimer* fillTimer = nullptr;
};

// The list's column headers. The star column's star is drawn here rather
// than given to Qt as the section's icon: Qt draws a header icon at the small
// icon size (16 px), so a 12 px star came out scaled up without smoothing at
// 125% and 150%, and it squeezed the icon out of the way of the sort arrow.
class RomListHeader : public LobbyListHeader
{
  public:
    explicit RomListHeader(QWidget* parent);

    // The header's padding, as the stylesheet sets it: text starts this far
    // in and the capitals sit this far down. A label runs to LabelPaddingRight
    // short of its column's edge, where it's elided, so it ends where a cell's
    // text does; only the sorted column also gives up the sort arrow's room.
    // The arrow sits in the last PaddingRight of its column.
    static constexpr int PaddingLeft = 8;
    static constexpr int PaddingTop = 2;
    static constexpr int LabelPaddingRight = 4;
    static constexpr int PaddingRight = 16;
    // the header's star
    static constexpr int StarSide = 12;

  protected:
    void paintSection(QPainter* painter, const QRect& rect, int logicalIndex) const override;
    // A column sized to its label still leaves the sort arrow its room.
    QSize sectionSizeFromContents(int logicalIndex) const override;
};

// The list's rows: the favorite star, then the text columns, on the lobby's
// colors.
class RomListDelegate : public QStyledItemDelegate
{
    Q_OBJECT

  public:
    using QStyledItemDelegate::QStyledItemDelegate;

    // Rows are this tall, about as the lobby's lists are (38 was tight; 50
    // showed too few games). The star column fits the header's star and,
    // when the list is sorted by it, the sort arrow beside it with the room
    // it has on the other columns.
    static constexpr int RowHeight = 44;
    // Ctrl+scroll over the list steps the height between these (the header's
    // menu offers Compact, the default and Roomy).
    static constexpr int MinimumRowHeight = 28;
    static constexpr int MaximumRowHeight = 56;
    static constexpr int RowHeightStep = 4;
    static constexpr int CompactRowHeight = 32;
    static constexpr int RoomyRowHeight = 56;
    static constexpr int FavoriteWidth = RomListHeader::PaddingLeft + RomListHeader::StarSide + RomListHeader::PaddingRight;
    // the narrowest any column can be dragged
    static constexpr int MinimumColumnWidth = 30;

    void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override;
    QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override;
    // A cell's text as a tooltip only where it's cut short.
    bool helpEvent(QHelpEvent* event, QAbstractItemView* view, const QStyleOptionViewItem& option,
                   const QModelIndex& index) override;
};

// The grid's picture for a game without a cover: the lobby's Game Pak with the
// game's initials, drawn at the size and in the theme it's shown in.
QIcon RomCartridgeIcon(const QString& gameName);

// The grid's covers, with the lobby's selection and a star on favorites.
class RomGridDelegate : public QStyledItemDelegate
{
    Q_OBJECT

  public:
    using QStyledItemDelegate::QStyledItemDelegate;

    void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override;
    QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override;
    // The name as a tooltip only where the tile cuts it short.
    bool helpEvent(QHelpEvent* event, QAbstractItemView* view, const QStyleOptionViewItem& option,
                   const QModelIndex& index) override;
};

// The stylesheet for the list, its header, the grid and their scroll bars.
QString RomBrowserStyleSheet(void);
} // namespace Widget
} // namespace UserInterface

#endif // ROMBROWSERITEMS_HPP
