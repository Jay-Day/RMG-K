/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 */
#ifndef DEBUGGER_TINTDELEGATE_HPP
#define DEBUGGER_TINTDELEGATE_HPP

#include <QPainter>
#include <QStyledItemDelegate>

namespace Debugger
{

// Shows an item's background color: the app's style sheet draws over the one
// the item view would paint itself, so it's laid over the finished cell.
class TintDelegate : public QStyledItemDelegate
{
  public:
    using QStyledItemDelegate::QStyledItemDelegate;

    void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override
    {
        QStyledItemDelegate::paint(painter, option, index);
        QColor color = index.data(Qt::BackgroundRole).value<QBrush>().color();
        if (index.data(Qt::BackgroundRole).isValid() && color.alpha() > 0)
        {
            color.setAlpha(std::min(color.alpha(), 90)); // the text stays readable
            painter->fillRect(option.rect, color);
        }
    }
};

} // namespace Debugger

#endif // DEBUGGER_TINTDELEGATE_HPP
