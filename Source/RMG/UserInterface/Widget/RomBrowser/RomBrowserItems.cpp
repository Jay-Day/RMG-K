#include "RomBrowserItems.hpp"
#include "RomLibrary.hpp"

#include "UserInterface/Dialog/Lobby/LobbyTheme.hpp"

#include <QAbstractItemView>
#include <QApplication>
#include <QCursor>
#include <QFontDatabase>
#include <QFontMetricsF>
#include <QPainter>
#include <QStyleOption>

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
    painter->fillRect(QRect(rect.left(), rect.bottom(), rect.width(), 1), rowRule(t));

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
            // centered under the header's star, on the pixel grid
            const int side = 14;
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

//
// RomGridDelegate
//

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

    // The cover and the name as the style lays them out, without its own
    // selection and hover.
    QStyleOptionViewItem opt(option);
    opt.state &= ~(QStyle::State_Selected | QStyle::State_MouseOver | QStyle::State_HasFocus);
    opt.palette.setColor(QPalette::Text, t.ink);
    opt.palette.setColor(QPalette::HighlightedText, t.ink);
    QStyledItemDelegate::paint(painter, opt, index);

    if (!index.data(RomBrowserFavoriteRole).toBool())
    {
        return;
    }

    // A star badge on the cover's top right corner.
    QStyleOptionViewItem laidOut(opt);
    this->initStyleOption(&laidOut, index);
    const QWidget* widget = option.widget;
    QStyle* style = widget != nullptr ? widget->style() : QApplication::style();
    const QRect cover = style->subElementRect(QStyle::SE_ItemViewItemDecoration, &laidOut, widget);
    if (!cover.isValid())
    {
        return;
    }

    const qreal side = 20.0;
    const QRectF badge(cover.right() - side - 3.0, cover.top() + 3.0, side, side);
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
