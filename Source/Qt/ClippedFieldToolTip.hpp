#pragma once

#include <QAbstractItemView>
#include <QComboBox>
#include <QHelpEvent>
#include <QLineEdit>
#include <QStyleOptionComboBox>
#include <QStyleOptionFrame>
#include <QToolTip>

// Measure at hover time so a resized field or popup uses its actual text width.
class ClippedFieldToolTip final : public QObject
{
public:
    explicit ClippedFieldToolTip(QComboBox* combo) : QObject(combo), m_combo(combo)
    {
        combo->installEventFilter(this);
        combo->view()->viewport()->installEventFilter(this);
    }

    explicit ClippedFieldToolTip(QLineEdit* edit) : QObject(edit), m_edit(edit)
    {
        edit->installEventFilter(this);
    }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (event->type() != QEvent::ToolTip)
            return false;

        auto* help = static_cast<QHelpEvent*>(event);
        auto* widget = static_cast<QWidget*>(watched);
        QString text;
        bool clipped;
        if (m_edit)
        {
            QStyleOptionFrame option;
            option.initFrom(m_edit);
            option.lineWidth = m_edit->hasFrame() ? m_edit->style()->pixelMetric(QStyle::PM_DefaultFrameWidth, &option, m_edit) : 0;
            const QRect field = m_edit->style()->subElementRect(QStyle::SE_LineEditContents, &option, m_edit);
            text = m_edit->displayText();
            clipped = m_edit->fontMetrics().horizontalAdvance(text) > field.marginsRemoved(m_edit->textMargins()).width() - 4;
        }
        else if (widget == m_combo)
        {
            QStyleOptionComboBox option;
            option.initFrom(m_combo);
            option.editable = m_combo->isEditable();
            option.frame = m_combo->hasFrame();
            const QRect field = m_combo->style()->subControlRect(QStyle::CC_ComboBox, &option, QStyle::SC_ComboBoxEditField, m_combo);
            int inset = 4;
            if (!m_combo->itemIcon(m_combo->currentIndex()).isNull())
                inset += m_combo->iconSize().width() + 4;
            text = m_combo->currentText();
            clipped = m_combo->fontMetrics().horizontalAdvance(text) > field.width() - inset;
        }
        else
        {
            auto* view = m_combo->view();
            const QModelIndex index = view->indexAt(help->pos());
            if (!index.isValid())
                return false;
            text = index.data(Qt::DisplayRole).toString();
            const QString detail = index.data(Qt::ToolTipRole).toString();
            if (!detail.isEmpty() && detail != text)
                return false;
            clipped = view->sizeHintForIndex(index).width() > view->visualRect(index).intersected(widget->rect()).width();
        }
        if (clipped && !text.isEmpty())
            QToolTip::showText(help->globalPos(), text, widget);
        else
            QToolTip::hideText();
        return true;
    }

private:
    QComboBox* m_combo = nullptr;
    QLineEdit* m_edit = nullptr;
};
