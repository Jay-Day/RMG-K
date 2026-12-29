#include "RomBrowserItems.hpp"
#include "RomLibrary.hpp"

#include "UserInterface/Dialog/Lobby/LobbyTheme.hpp"
#include "UserInterface/Dialog/Lobby/LobbyWidgets.hpp"

#include <QAbstractItemView>
#include <QApplication>
#include <QCursor>
#include <QFontDatabase>
#include <QFontMetricsF>
#include <QHelpEvent>
#include <QIconEngine>
#include <QListView>
#include <QMouseEvent>
#include <QPainter>
#include <QStyleOption>
#include <QTextLayout>
#include <QTimer>
#include <QToolTip>

#include <algorithm>
#include <utility>

using namespace UserInterface::Widget;
namespace LobbyTheme = UserInterface::Dialog::LobbyTheme;
using LobbyTheme::Tokens;

namespace
{
const QString kStarFill = QStringLiteral(":/icons/white/svg/star-fill.svg");
const QString kStarLine = QStringLiteral(":/icons/white/svg/star.svg");

// The list's own surface: the lobby's page in dark, its panel in light, so a
// row reads as a sheet either way. The rule between rows is the other one.
QColor listBackground(const Tokens& t)
{
    return t.dark ? t.bg : t.panel;
}

QColor rowRule(const Tokens& t)
{
    return t.dark ? t.panel : t.bg;
}

QFont cellFont(const QFont& base, int column)
{
    QFont font = base;
    switch (column)
    {
        case RomBrowserColumn::Name:
            font.setPixelSize(13);
            font.setWeight(QFont::DemiBold);
            break;
        case RomBrowserColumn::InternalName:
        case RomBrowserColumn::MD5:
        {
            QStringList families = { QStringLiteral("Consolas"), QStringLiteral("Cascadia Mono"),
                                     QStringLiteral("DejaVu Sans Mono") };
            families << QFontDatabase::systemFont(QFontDatabase::FixedFont).families();
            font.setFamilies(families);
            font.setPixelSize(12);
            break;
        }
        default:
            font.setPixelSize(13);
            break;
    }
    return font;
}

QString cellText(const QModelIndex& index)
{
    if (index.column() == RomBrowserColumn::LastPlayed)
    {
        // Worked out as it's drawn, so "Today" turns into "Yesterday" overnight.
        return RomLibrary::LastPlayedText(index.data(RomBrowserLastPlayedRole).toLongLong());
    }
    return index.data(Qt::DisplayRole).toString().trimmed();
}

constexpr int kCellPadding = 8;
} // namespace

//
// RomBrowserSortProxy
//

RomBrowserSortProxy::RomBrowserSortProxy(bool grid, QObject* parent)
    : QSortFilterProxyModel(parent), grid(grid)
{
}

void RomBrowserSortProxy::SetGridSortField(RomBrowserSortField field)
{
    if (this->gridSortField == field)
    {
        return;
    }
    this->gridSortField = field;
    this->invalidate();
}

QVariant RomBrowserSortProxy::headerData(int section, Qt::Orientation orientation, int role) const
{
    if (this->grid || orientation != Qt::Horizontal)
    {
        return QSortFilterProxyModel::headerData(section, orientation, role);
    }

    const bool iconColumn = section == RomBrowserColumn::Favorite;
    switch (role)
    {
        case Qt::DisplayRole:
            if (iconColumn)
            {
                return QString();
            }
            return QSortFilterProxyModel::headerData(section, orientation, role).toString().toUpper();
        case Qt::DecorationRole:
            // the star column's star is drawn by RomListHeader
            return QVariant();
        case Qt::ToolTipRole:
            if (iconColumn)
            {
                return QSortFilterProxyModel::headerData(section, orientation, Qt::DisplayRole);
            }
            break;
        case Qt::TextAlignmentRole:
            return QVariant::fromValue(Qt::Alignment(Qt::AlignLeft | Qt::AlignVCenter));
        case Qt::InitialSortOrderRole:
            // Most recent first.
            if (section == RomBrowserColumn::LastPlayed)
            {
                return QVariant::fromValue(static_cast<int>(Qt::DescendingOrder));
            }
            break;
        default:
            break;
    }
    return QSortFilterProxyModel::headerData(section, orientation, role);
}

bool RomBrowserSortProxy::lessThan(const QModelIndex& left, const QModelIndex& right) const
{
    // Favorites stay at the top whatever the list is sorted by, and whichever
    // way: the sort applies among the favorites and among the rest.
    const int favoriteColumn = this->grid ? 0 : static_cast<int>(RomBrowserColumn::Favorite);
    const bool leftFavorite = left.siblingAtColumn(favoriteColumn).data(RomBrowserFavoriteRole).toBool();
    const bool rightFavorite = right.siblingAtColumn(favoriteColumn).data(RomBrowserFavoriteRole).toBool();
    if (leftFavorite != rightFavorite)
    {
        // a descending sort puts what's "greater" first
        return this->sortOrder() == Qt::AscendingOrder ? leftFavorite : rightFavorite;
    }

    RomBrowserSortField field;
    if (this->grid)
    {
        field = this->gridSortField;
    }
    else if (left.column() == RomBrowserColumn::Favorite)
    {
        field = RomBrowserSortField::Favorite;
    }
    else if (left.column() == RomBrowserColumn::LastPlayed)
    {
        field = RomBrowserSortField::LastPlayed;
    }
    else
    {
        return QSortFilterProxyModel::lessThan(left, right);
    }

    // Ties go by name, A to Z whichever way the column is sorted.
    const auto byName = [&]() {
        const int nameColumn = this->grid ? 0 : static_cast<int>(RomBrowserColumn::Name);
        const QString a = left.siblingAtColumn(nameColumn).data().toString();
        const QString b = right.siblingAtColumn(nameColumn).data().toString();
        const int order = QString::compare(a, b, this->sortCaseSensitivity());
        return this->sortOrder() == Qt::AscendingOrder ? order < 0 : order > 0;
    };

    switch (field)
    {
        case RomBrowserSortField::Favorite:
        {
            // Ascending puts the favorites first.
            const bool a = left.data(RomBrowserFavoriteRole).toBool();
            const bool b = right.data(RomBrowserFavoriteRole).toBool();
            if (a != b)
            {
                return a;
            }
            return byName();
        }
        case RomBrowserSortField::LastPlayed:
        {
            const qint64 a = left.data(RomBrowserLastPlayedRole).toLongLong();
            const qint64 b = right.data(RomBrowserLastPlayedRole).toLongLong();
            if (a != b)
            {
                return a < b;
            }
            return byName();
        }
        case RomBrowserSortField::Name:
        default:
            return QSortFilterProxyModel::lessThan(left, right);
    }
}

//
// LobbyListHeader
//

LobbyListHeader::LobbyListHeader(QWidget* parent) : QHeaderView(Qt::Horizontal, parent)
{
    // what QTableView sets on the header it makes itself (clicks sort)
    this->setSectionsClickable(true);

    // (filled after the change that set it off has settled: a column being
    // hidden reports its new width before it's marked hidden)
    this->fillTimer = new QTimer(this);
    this->fillTimer->setSingleShot(true);
    this->fillTimer->setInterval(0);
    QObject::connect(this->fillTimer, &QTimer::timeout, this, [this]() { this->fill(); });
    QObject::connect(this, &QHeaderView::sectionResized, this, [this](int logical, int oldSize, int newSize) {
        this->onSectionResized(logical, oldSize, newSize);
    });
    QObject::connect(this, &QHeaderView::sectionMoved, this, [this]() { this->scheduleFill(); });
    QObject::connect(this, &QHeaderView::sectionCountChanged, this, [this]() { this->scheduleFill(); });
}

void LobbyListHeader::SetFillLastSection(bool fill)
{
    if (QHeaderView::stretchLastSection())
    {
        QHeaderView::setStretchLastSection(false);
    }
    if (this->fillLast == fill)
    {
        return;
    }
    this->fillLast = fill;
    if (fill)
    {
        this->fill();
        return;
    }
    // the filling column back to its own width and mode
    if (this->filled >= 0 && this->filled < this->count())
    {
        this->filling = true;
        this->setSectionResizeMode(this->filled, this->filledMode);
        this->resizeSection(this->filled, this->NaturalSize(this->filled));
        this->filling = false;
    }
    this->filled = -1;
}

int LobbyListHeader::NaturalSize(int logicalIndex) const
{
    if (logicalIndex == this->filled)
    {
        return this->naturalSizes.value(logicalIndex, this->defaultSectionSize());
    }
    return this->sectionSize(logicalIndex);
}

int LobbyListHeader::lastVisibleSection(void) const
{
    for (int visual = this->count() - 1; visual >= 0; visual--)
    {
        const int logical = this->logicalIndex(visual);
        if (!this->isSectionHidden(logical))
        {
            return logical;
        }
    }
    return -1;
}

int LobbyListHeader::handleAt(int x) const
{
    int visual = this->visualIndexAt(x);
    if (visual < 0)
    {
        return -1;
    }
    const int logical = this->logicalIndex(visual);
    const int start = this->sectionViewportPosition(logical);
    const int grip = this->style()->pixelMetric(QStyle::PM_HeaderGripMargin, nullptr, this);
    if (x < start + grip)
    {
        // the edge it shares with the visible column before it
        while (--visual >= 0)
        {
            const int before = this->logicalIndex(visual);
            if (!this->isSectionHidden(before))
            {
                return before;
            }
        }
        return -1;
    }
    if (x > start + this->sectionSize(logical) - grip)
    {
        return logical;
    }
    return -1;
}

void LobbyListHeader::takeOverStretch(void)
{
    if (QHeaderView::stretchLastSection())
    {
        QHeaderView::setStretchLastSection(false);
        this->fillLast = true;
    }
}

void LobbyListHeader::scheduleFill(void)
{
    if (this->fillLast || QHeaderView::stretchLastSection())
    {
        this->fillTimer->start();
    }
}

void LobbyListHeader::fill(void)
{
    if (this->filling)
    {
        return;
    }
    this->takeOverStretch();
    if (!this->fillLast)
    {
        return;
    }

    this->filling = true;
    const int last = this->lastVisibleSection();
    if (this->filled != last)
    {
        // the one that filled goes back to its own width; the new last one
        // keeps its width to go back to, and loses its right edge's handle
        if (this->filled >= 0 && this->filled < this->count())
        {
            this->setSectionResizeMode(this->filled, this->filledMode);
            this->resizeSection(this->filled, this->naturalSizes.value(this->filled, this->defaultSectionSize()));
        }
        this->filled = last;
        if (last >= 0)
        {
            this->filledMode = this->sectionResizeMode(last);
            this->naturalSizes[last] = this->sectionSize(last);
            this->setSectionResizeMode(last, QHeaderView::Fixed);
        }
    }
    if (last >= 0)
    {
        int others = 0;
        for (int visual = 0; visual < this->count(); visual++)
        {
            const int logical = this->logicalIndex(visual);
            if (logical != last && !this->isSectionHidden(logical))
            {
                others += this->sectionSize(logical);
            }
        }
        const int width = std::max(this->minimumSectionSize(), this->viewport()->width() - others);
        if (this->sectionSize(last) != width)
        {
            this->resizeSection(last, width);
        }
    }
    this->filling = false;
}

void LobbyListHeader::onSectionResized(int logicalIndex, int oldSize, int newSize)
{
    if (this->filling || !(this->fillLast || QHeaderView::stretchLastSection()))
    {
        return;
    }
    if (logicalIndex == this->filled && newSize > 0 && !this->isSectionHidden(logicalIndex))
    {
        // sized by its owner (a saved width, fitted to its contents): what it
        // goes back to
        this->naturalSizes[logicalIndex] = newSize;
    }
    else if (logicalIndex == this->dragged && newSize > oldSize && this->filled >= 0 && this->filled != logicalIndex)
    {
        // a column dragged wider stops where the last one is at its narrowest
        // (or where the drag began, if they didn't fit even then)
        int others = 0;
        for (int visual = 0; visual < this->count(); visual++)
        {
            const int logical = this->logicalIndex(visual);
            if (logical != this->filled && !this->isSectionHidden(logical))
            {
                others += this->sectionSize(logical);
            }
        }
        const int excess = others + this->minimumSectionSize() - this->viewport()->width();
        if (excess > 0)
        {
            const int capped = std::max({ this->minimumSectionSize(), newSize - excess, std::min(newSize, this->draggedStartSize) });
            if (capped < newSize)
            {
                this->filling = true;
                this->resizeSection(logicalIndex, capped);
                this->filling = false;
            }
        }
    }
    this->scheduleFill();
}

void LobbyListHeader::resizeEvent(QResizeEvent* event)
{
    QHeaderView::resizeEvent(event);
    this->takeOverStretch();
    if (this->fillLast)
    {
        this->fill();
    }
}

void LobbyListHeader::showEvent(QShowEvent* event)
{
    QHeaderView::showEvent(event);
    this->takeOverStretch();
    this->scheduleFill();
}

void LobbyListHeader::mousePressEvent(QMouseEvent* event)
{
    this->dragged = -1;
    if (event->button() == Qt::LeftButton)
    {
        const int handle = this->handleAt(event->position().toPoint().x());
        if (handle >= 0 && this->sectionResizeMode(handle) == QHeaderView::Interactive)
        {
            this->dragged = handle;
            this->draggedStartSize = this->sectionSize(handle);
        }
    }
    QHeaderView::mousePressEvent(event);
}

void LobbyListHeader::mouseReleaseEvent(QMouseEvent* event)
{
    QHeaderView::mouseReleaseEvent(event);
    this->dragged = -1;
}

void LobbyListHeader::initStyleOptionForIndex(QStyleOptionHeader* option, int logicalIndex) const
{
    QHeaderView::initStyleOptionForIndex(option, logicalIndex);
    // the style paints the section without its label: paintSection draws it
    if (this->paintingSection)
    {
        option->text.clear();
    }
}

void LobbyListHeader::paintSection(QPainter* painter, const QRect& rect, int logicalIndex) const
{
    // the section as the style sheet draws it: its face and the sort arrow
    painter->save();
    this->paintingSection = true;
    QHeaderView::paintSection(painter, rect, logicalIndex);
    this->paintingSection = false;
    painter->restore();
    if (!rect.isValid() || this->model() == nullptr)
    {
        return;
    }
    const QString text = this->model()->headerData(logicalIndex, this->orientation(), Qt::DisplayRole).toString();
    if (text.isEmpty())
    {
        return;
    }

    // where the style would put it: inside the section's padding, short of
    // the sort arrow on the sorted column
    QStyleOptionHeader option;
    this->initStyleOption(&option);
    QHeaderView::initStyleOptionForIndex(&option, logicalIndex);
    option.rect = rect;
    const QRect label = this->style()->subElementRect(QStyle::SE_HeaderLabel, &option, this);
    const int flags = static_cast<int>(option.textAlignment);

    const Tokens& t = LobbyTheme::appTokens();
    const bool hover = this->underMouse() &&
                       this->logicalIndexAt(this->viewport()->mapFromGlobal(QCursor::pos())) == logicalIndex;
    painter->save();
    painter->setFont(this->font());
    painter->setPen(!this->isEnabled() ? t.faint : (hover ? t.ink2 : t.muted));
    painter->drawText(label, flags, this->fontMetrics().elidedText(text, Qt::ElideRight, std::max(0, label.width())));
    painter->restore();
}

//
// RomListHeader
//

RomListHeader::RomListHeader(QWidget* parent) : LobbyListHeader(parent)
{
}

QSize RomListHeader::sectionSizeFromContents(int logicalIndex) const
{
    // The style sheet's padding only keeps LabelPaddingRight at a label's
    // right; a column fitted to its label gets the arrow's whole room, as
    // it did when every label kept it, so sorting by it doesn't cut it short.
    QSize size = QHeaderView::sectionSizeFromContents(logicalIndex);
    if (logicalIndex != RomBrowserColumn::Favorite)
    {
        size.rwidth() += PaddingRight - LabelPaddingRight;
    }
    return size;
}

void RomListHeader::paintSection(QPainter* painter, const QRect& rect, int logicalIndex) const
{
    // the section as the stylesheet draws it: its face, its label (none for
    // the star) and the sort arrow at its right
    LobbyListHeader::paintSection(painter, rect, logicalIndex);
    if (logicalIndex != RomBrowserColumn::Favorite || !rect.isValid())
    {
        return;
    }

    // The star where a label would start, its middle on the other columns'
    // capitals, drawn 1:1 on the device's pixel grid; the column is wide
    // enough that the arrow never reaches it.
    const Tokens& t = LobbyTheme::appTokens();
    const bool hover = this->underMouse() &&
                       this->logicalIndexAt(this->viewport()->mapFromGlobal(QCursor::pos())) == logicalIndex;
    const QPixmap star = LobbyTheme::icon(kStarLine, hover ? t.ink2 : t.muted, StarSide, painter->device()->devicePixelRatioF());
    const QFontMetricsF metrics(this->font());
    // the labels' line is centered between the top padding and the rule
    // under the header
    const qreal lineTop = rect.top() + PaddingTop + (rect.height() - PaddingTop - 1 - metrics.height()) / 2.0;
    const qreal capsMiddle = lineTop + metrics.ascent() - metrics.capHeight() / 2.0;
    painter->drawPixmap(LobbyTheme::snapToDevice(*painter, QPointF(rect.left() + PaddingLeft,
                                                                   capsMiddle - star.deviceIndependentSize().height() / 2.0)),
                        star);
}

//
// RomListDelegate
//

void RomListDelegate::paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const
{
    const Tokens& t = LobbyTheme::appTokens();
    const QRect rect = option.rect;
    const bool selected = option.state & QStyle::State_Selected;
    const bool hover = option.state & QStyle::State_MouseOver;

    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);

    if (selected)
    {
        painter->fillRect(rect, t.accentTint);
    }
    // the favorites sit at the top (RomBrowserSortProxy); a firmer rule under
    // the last of them sets them off from the rest
    const auto favoriteAt = [&index](int row) {
        return index.model()->index(row, RomBrowserColumn::Favorite).data(RomBrowserFavoriteRole).toBool();
    };
    const bool lastFavorite = index.row() + 1 < index.model()->rowCount() &&
                              favoriteAt(index.row()) && !favoriteAt(index.row() + 1);
    painter->fillRect(QRect(rect.left(), rect.bottom(), rect.width(), 1), lastFavorite ? t.line2 : rowRule(t));

    switch (index.column())
    {
        case RomBrowserColumn::Favorite:
        {
            const bool favorite = index.data(RomBrowserFavoriteRole).toBool();
            QColor color = favorite ? t.port3 : (hover ? t.muted : t.faint);
            if (!favorite && !hover && !selected)
            {
                color.setAlphaF(0.55);
            }
            // centered under the header's star, on the pixel grid; a size
            // smaller in compact rows
            const int side = rect.height() < 36 ? 12 : 14;
            const QPixmap star = LobbyTheme::icon(favorite ? kStarFill : kStarLine, color, side, painter->device()->devicePixelRatioF());
            const QSizeF size = star.deviceIndependentSize();
            painter->drawPixmap(LobbyTheme::snapToDevice(*painter,
                QPointF(rect.left() + RomListHeader::PaddingLeft + RomListHeader::StarSide / 2.0 - size.width() / 2.0,
                        rect.top() + (rect.height() - 1) / 2.0 - size.height() / 2.0)), star);
            break;
        }
        default:
        {
            const int column = index.column();
            const QFont font = cellFont(option.font, column);
            const QString text = cellText(index);
            QColor color = t.ink2;
            if (column == RomBrowserColumn::Name)
            {
                color = t.ink;
            }
            else if (column == RomBrowserColumn::InternalName || column == RomBrowserColumn::MD5)
            {
                color = t.muted;
            }
            else if (column == RomBrowserColumn::LastPlayed && index.data(RomBrowserLastPlayedRole).toLongLong() <= 0)
            {
                color = t.faint;
            }

            const QRect area = rect.adjusted(kCellPadding, 0, -kCellPadding, -1);
            const Qt::Alignment alignment = column == RomBrowserColumn::FileSize
                ? (Qt::AlignRight | Qt::AlignVCenter) : (Qt::AlignLeft | Qt::AlignVCenter);
            painter->setFont(font);
            painter->setPen(color);
            painter->drawText(area, static_cast<int>(alignment),
                              QFontMetrics(font).elidedText(text, Qt::ElideRight, area.width()));
            break;
        }
    }

    painter->restore();
}

QSize RomListDelegate::sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const
{
    switch (index.column())
    {
        case RomBrowserColumn::Favorite:
            return QSize(FavoriteWidth, RowHeight);
        default:
        {
            const QFont font = cellFont(option.font, index.column());
            return QSize(QFontMetrics(font).horizontalAdvance(cellText(index)) + kCellPadding * 2 + 2, RowHeight);
        }
    }
}

bool RomListDelegate::helpEvent(QHelpEvent* event, QAbstractItemView* view, const QStyleOptionViewItem& option,
                                const QModelIndex& index)
{
    // A cell's own tooltip (the star's, last played's full date) as usual;
    // otherwise its text, only when it's cut short.
    if (event == nullptr || event->type() != QEvent::ToolTip || !index.isValid() ||
        index.column() == RomBrowserColumn::Favorite || !index.data(Qt::ToolTipRole).toString().isEmpty())
    {
        return QStyledItemDelegate::helpEvent(event, view, option, index);
    }

    const QString text = cellText(index);
    const QFontMetrics metrics(cellFont(option.font, index.column()));
    const QRect area = option.rect.adjusted(kCellPadding, 0, -kCellPadding, -1);
    if (!text.isEmpty() && metrics.elidedText(text, Qt::ElideRight, area.width()) != text)
    {
        QToolTip::showText(event->globalPos(), text, view->viewport(), option.rect);
    }
    else
    {
        QToolTip::hideText();
    }
    return true;
}

//
// RomCartridgeIcon
//

namespace
{
// Tells the grid's delegate a cartridge from a cover (QIcon::name).
const QString kCartridgeIconName = QStringLiteral("rom-cartridge");

class CartridgeIconEngine : public QIconEngine
{
  public:
    explicit CartridgeIconEngine(const QString& gameName) : gameName(gameName)
    {
    }

    // The Game Pak's own shape, whatever the shape of the icon's room. (No
    // margin here: QIcon::paint asks for this size again, which would take it
    // off twice.)
    QSize actualSize(const QSize& size, QIcon::Mode, QIcon::State) override
    {
        return CartridgeShape.scaled(size, Qt::KeepAspectRatio);
    }

    QString iconName() override
    {
        return kCartridgeIconName;
    }

    void paint(QPainter* painter, const QRect& rect, QIcon::Mode, QIcon::State) override
    {
        QRect tile(QPoint(), CartridgeShape.scaled(rect.size(), Qt::KeepAspectRatio));
        tile.moveCenter(rect.center());
        UserInterface::Dialog::CartridgeTile::paintCartridge(*painter, QRectF(tile), this->gameName, QPixmap());
    }

    QPixmap pixmap(const QSize& size, QIcon::Mode mode, QIcon::State state) override
    {
        QPixmap pixmap(size);
        pixmap.fill(Qt::transparent);
        QPainter painter(&pixmap);
        this->paint(&painter, QRect(QPoint(), size), mode, state);
        return pixmap;
    }

    QIconEngine* clone() const override
    {
        return new CartridgeIconEngine(*this);
    }

  private:
    // the lobby's small tile
    static constexpr QSize CartridgeShape = QSize(42, 29);

    QString gameName;
};
} // namespace

QIcon UserInterface::Widget::RomCartridgeIcon(const QString& gameName)
{
    return QIcon(new CartridgeIconEngine(gameName));
}

//
// RomGridDelegate
//

namespace
{
// Around a tile's cover and name, and between the two.
constexpr int kTilePadding = 5;
constexpr int kTileNameGap = 3;
// The lines a name gets when every tile has the same size.
constexpr int kTileNameLines = 2;

// 0 when tiles grow to show their whole name instead.
int tileNameLimit(const QWidget* widget)
{
    const QListView* view = qobject_cast<const QListView*>(widget);
    return view != nullptr && view->uniformItemSizes() ? kTileNameLines : 0;
}

// The name in lines no wider than width. It breaks between words, or inside
// one too long for a line (a file name). Past limit lines (0 for no limit) the
// last one ends in an ellipsis.
QStringList tileNameLines(const QString& name, const QFont& font, int width, int limit, bool* cut = nullptr)
{
    QStringList lines;
    QTextLayout layout(name, font);
    QTextOption wrap;
    wrap.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    layout.setTextOption(wrap);
    layout.beginLayout();
    for (QTextLine line = layout.createLine(); line.isValid(); line = layout.createLine())
    {
        line.setLineWidth(width);
        if (limit > 0 && lines.size() == limit - 1)
        {
            // the last line there's room for takes all that's left
            const QString rest = name.mid(line.textStart()).trimmed();
            lines.append(QFontMetrics(font).elidedText(rest, Qt::ElideRight, width));
            if (cut != nullptr)
            {
                *cut = lines.last() != rest;
            }
            break;
        }
        lines.append(name.mid(line.textStart(), line.textLength()).trimmed());
    }
    layout.endLayout();
    return lines;
}
} // namespace

QSize RomGridDelegate::sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const
{
    QStyleOptionViewItem opt(option);
    this->initStyleOption(&opt, index);
    // the view's icon size: a cover of another shape is centered in it
    const QSize room = option.decorationSize;
    const int limit = tileNameLimit(option.widget);
    const int lines = limit > 0 ? limit
                                : static_cast<int>(tileNameLines(opt.text, opt.font, room.width(), 0).size());
    return QSize(room.width() + 2 * kTilePadding,
                 room.height() + kTileNameGap + lines * opt.fontMetrics.lineSpacing() + 2 * kTilePadding);
}

void RomGridDelegate::paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const
{
    const Tokens& t = LobbyTheme::appTokens();
    const bool selected = option.state & QStyle::State_Selected;
    const bool hover = option.state & QStyle::State_MouseOver;

    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);
    const QRectF box = QRectF(option.rect).adjusted(2.5, 2.5, -2.5, -2.5);
    if (selected)
    {
        painter->setPen(QPen(LobbyTheme::mix(t.accent, QColor(Qt::transparent), 0.6), 1.0));
        painter->setBrush(t.accentTint);
        painter->drawRoundedRect(box, 8, 8);
    }
    else if (hover)
    {
        painter->setPen(Qt::NoPen);
        painter->setBrush(t.tint);
        painter->drawRoundedRect(box, 8, 8);
    }
    painter->restore();

    QStyleOptionViewItem opt(option);
    this->initStyleOption(&opt, index);
    const QRect room(QPoint(option.rect.left() + (option.rect.width() - option.decorationSize.width()) / 2,
                            option.rect.top() + kTilePadding), option.decorationSize);
    // the cover's own size; a cartridge stays clear of the selection's edge and
    // the next tile
    const bool cartridge = opt.icon.name() == kCartridgeIconName;
    const int margin = cartridge ? room.width() / 24 : 0;
    QRect cover(QPoint(), opt.icon.actualSize(room.size().shrunkBy(QMargins(margin, margin, margin, margin))));
    cover.moveCenter(room.center());
    opt.icon.paint(painter, cover);

    painter->save();
    painter->setFont(opt.font);
    painter->setPen(t.ink);
    QRect line(room.left(), room.bottom() + 1 + kTileNameGap, room.width(), opt.fontMetrics.lineSpacing());
    for (const QString& text : tileNameLines(opt.text, opt.font, room.width(), tileNameLimit(option.widget)))
    {
        painter->drawText(line, Qt::AlignHCenter | Qt::AlignTop | Qt::TextSingleLine | Qt::TextDontClip, text);
        line.translate(0, line.height());
    }
    painter->restore();

    if (!index.data(RomBrowserFavoriteRole).toBool())
    {
        return;
    }

    // A star badge on the cover's top right corner. A cartridge's shoulder is
    // rounded, more so the larger it is, so the badge moves in with it.
    const qreal side = 20.0;
    qreal inset = 3.0;
    if (cartridge)
    {
        inset = std::max(inset, 0.114 * cover.height() - side / 2.0);
    }
    const QRectF badge(cover.right() - side - inset, cover.top() + inset, side, side);
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);
    QColor fill = t.panel2;
    fill.setAlphaF(0.92);
    painter->setPen(QPen(t.line2, 1.0));
    painter->setBrush(fill);
    painter->drawEllipse(badge);
    const int starSide = 12;
    const QPixmap star = LobbyTheme::icon(kStarFill, t.port3, starSide, painter->device()->devicePixelRatioF());
    const QSizeF size = star.deviceIndependentSize();
    painter->drawPixmap(LobbyTheme::snapToDevice(*painter, QPointF(badge.center().x() - size.width() / 2.0,
                                                                   badge.center().y() - size.height() / 2.0)), star);
    painter->restore();
}

bool RomGridDelegate::helpEvent(QHelpEvent* event, QAbstractItemView* view, const QStyleOptionViewItem& option,
                                const QModelIndex& index)
{
    // The name as a tooltip only when the tile cuts it short (same-size tiles
    // give every name the same two lines).
    if (event == nullptr || event->type() != QEvent::ToolTip || !index.isValid())
    {
        return QStyledItemDelegate::helpEvent(event, view, option, index);
    }

    QStyleOptionViewItem laidOut(option);
    this->initStyleOption(&laidOut, index);
    bool cut = false;
    tileNameLines(laidOut.text, laidOut.font, option.decorationSize.width(), tileNameLimit(option.widget), &cut);
    if (cut)
    {
        QToolTip::showText(event->globalPos(), laidOut.text, view->viewport(), option.rect);
    }
    else
    {
        QToolTip::hideText();
    }
    return true;
}

//
// Stylesheet
//

QString UserInterface::Widget::RomBrowserStyleSheet(void)
{
    const Tokens& t = LobbyTheme::appTokens();
    const QString arrows = t.dark ? QStringLiteral(":/icons/white/svg/") : QStringLiteral(":/icons/black/svg/");

    QString qss = QStringLiteral(R"(
        QTableView#RomBrowserList, QListView#RomBrowserGrid {
            background-color: @listBg; color: @ink; border: none; outline: 0;
            selection-background-color: transparent; selection-color: @ink;
        }
        QTableView#RomBrowserList QHeaderView { background-color: @panelB; border: none; }
        /* room on top: the display font's capitals sit high in their line;
           a label ends where a cell's text does (the sorted column's also
           leaves the sort arrow its room: RomListHeader's padding) */
        QTableView#RomBrowserList QHeaderView::section {
            background-color: @panelB; color: @muted; border: none; border-bottom: 1px solid @line;
            padding: @padTop 0 @padLeft;
        }
        QTableView#RomBrowserList QHeaderView::section:hover { color: @ink2; }
        QTableView#RomBrowserList QHeaderView::down-arrow {
            image: url(@arrowsarrow-down-s-line.svg); width: 12px; height: 12px;
            subcontrol-origin: padding; subcontrol-position: center right; right: 2px;
        }
        QTableView#RomBrowserList QHeaderView::up-arrow {
            image: url(@arrowsarrow-up-s-line.svg); width: 12px; height: 12px;
            subcontrol-origin: padding; subcontrol-position: center right; right: 2px;
        }
        QTableView#RomBrowserList QTableCornerButton::section { background-color: @panelB; border: none; }

        QTableView#RomBrowserList QScrollBar:vertical, QListView#RomBrowserGrid QScrollBar:vertical {
            background: transparent; width: 10px; margin: 2px 1px;
        }
        QTableView#RomBrowserList QScrollBar:horizontal, QListView#RomBrowserGrid QScrollBar:horizontal {
            background: transparent; height: 10px; margin: 1px 2px;
        }
        QTableView#RomBrowserList QScrollBar::handle:vertical, QListView#RomBrowserGrid QScrollBar::handle:vertical {
            background: @line2; border-radius: 4px; min-height: 24px;
        }
        QTableView#RomBrowserList QScrollBar::handle:horizontal, QListView#RomBrowserGrid QScrollBar::handle:horizontal {
            background: @line2; border-radius: 4px; min-width: 24px;
        }
        QTableView#RomBrowserList QScrollBar::add-line, QTableView#RomBrowserList QScrollBar::sub-line,
        QListView#RomBrowserGrid QScrollBar::add-line, QListView#RomBrowserGrid QScrollBar::sub-line {
            width: 0; height: 0;
        }
        QTableView#RomBrowserList QScrollBar::add-page, QTableView#RomBrowserList QScrollBar::sub-page,
        QListView#RomBrowserGrid QScrollBar::add-page, QListView#RomBrowserGrid QScrollBar::sub-page {
            background: transparent;
        }
    )");

    qss.replace(QStringLiteral("@arrows"), arrows);
    qss.replace(QStringLiteral("@padTop"), QStringLiteral("%1px %2px").arg(RomListHeader::PaddingTop).arg(RomListHeader::LabelPaddingRight));
    qss.replace(QStringLiteral("@padLeft"), QStringLiteral("%1px").arg(RomListHeader::PaddingLeft));
    const std::pair<const char*, QColor> colors[] = {
        // Longest names first, so @line2 isn't half-replaced by @line.
        {"@listBg", listBackground(t)}, {"@panelB", t.panelB}, {"@line2", t.line2}, {"@line", t.line},
        {"@ink2", t.ink2}, {"@ink", t.ink}, {"@muted", t.muted},
    };
    for (const auto& [name, color] : colors)
    {
        qss.replace(QLatin1String(name), LobbyTheme::css(color));
    }
    return qss;
}
