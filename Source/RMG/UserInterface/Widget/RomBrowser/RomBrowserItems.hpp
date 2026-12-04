#ifndef ROMBROWSERITEMS_HPP
#define ROMBROWSERITEMS_HPP

#include <QHeaderView>
#include <QSortFilterProxyModel>
#include <QStyledItemDelegate>
#include <QString>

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

// The list's column headers. The star column's star is drawn here rather
// than given to Qt as the section's icon: Qt draws a header icon at the small
// icon size (16 px), so a 12 px star came out scaled up without smoothing at
// 125% and 150%, and it squeezed the icon out of the way of the sort arrow.
class RomListHeader : public QHeaderView
{
  public:
    explicit RomListHeader(QWidget* parent);

    // The header's padding, as the stylesheet sets it: text starts this far
    // in, the capitals sit this far down, and the sort arrow takes this much
    // at the right of every column.
    static constexpr int PaddingLeft = 8;
    static constexpr int PaddingTop = 2;
    static constexpr int PaddingRight = 16;
    // the header's star
    static constexpr int StarSide = 12;

  protected:
    void paintSection(QPainter* painter, const QRect& rect, int logicalIndex) const override;
};

// The list's rows: the favorite star, then the text columns, on the lobby's
// colors.
class RomListDelegate : public QStyledItemDelegate
{
    Q_OBJECT

  public:
    using QStyledItemDelegate::QStyledItemDelegate;

    // Rows are this tall. The star column fits the header's star and, when
    // the list is sorted by it, the sort arrow beside it with the room it has
    // on the other columns.
    static constexpr int RowHeight = 38;
    static constexpr int FavoriteWidth = RomListHeader::PaddingLeft + RomListHeader::StarSide + RomListHeader::PaddingRight;
    // the narrowest any column can be dragged
    static constexpr int MinimumColumnWidth = 30;

    void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override;
    QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override;
};

// The grid's covers, with the lobby's selection and a star on favorites.
class RomGridDelegate : public QStyledItemDelegate
{
    Q_OBJECT

  public:
    using QStyledItemDelegate::QStyledItemDelegate;

    void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override;
};

// The stylesheet for the list, its header, the grid and their scroll bars.
QString RomBrowserStyleSheet(void);
} // namespace Widget
} // namespace UserInterface

#endif // ROMBROWSERITEMS_HPP
