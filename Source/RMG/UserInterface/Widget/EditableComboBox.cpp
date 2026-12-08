#include "EditableComboBox.hpp"

#include "UserInterface/Dialog/Lobby/LobbyTheme.hpp"
#include "UserInterface/Dialog/Lobby/LobbyWidgets.hpp"

#include <QBoxLayout>
#include <QCoreApplication>
#include <QGuiApplication>
#include <QHeaderView>
#include <QInputMethod>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QScreen>
#include <QStandardItemModel>
#include <QStyle>
#include <QStyledItemDelegate>
#include <QTreeView>

#include <algorithm>

using namespace UserInterface;
using namespace UserInterface::Widget;

using Dialog::IconButton;

namespace
{
constexpr int kButtonSize = 26;
constexpr int kButtonsWidth = kButtonSize * 2 + 4;

// Separators as a combo box's own list has them, which a tree's doesn't, and
// muted entries.
class RowDelegate : public QStyledItemDelegate
{
  public:
    using QStyledItemDelegate::QStyledItemDelegate;

    QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override
    {
        return isSeparator(index) ? QSize(1, 9) : QStyledItemDelegate::sizeHint(option, index);
    }
    void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override
    {
        if (!isSeparator(index))
            return QStyledItemDelegate::paint(painter, option, index);
        painter->fillRect(QRect(option.rect.left(), option.rect.center().y(), option.rect.width(), 1),
                          Dialog::LobbyTheme::tokens().line2);
    }

  protected:
    void initStyleOption(QStyleOptionViewItem* option, const QModelIndex& index) const override
    {
        QStyledItemDelegate::initStyleOption(option, index);
        if (index.data(EditableComboBox::MutedRole).toBool())
            option->palette.setColor(QPalette::Text, Dialog::LobbyTheme::tokens().muted);
    }

  private:
    static bool isSeparator(const QModelIndex& index)
    {
        return index.siblingAtColumn(0).data(Qt::AccessibleDescriptionRole).toString() == QLatin1String("separator");
    }
};
} // namespace

EditableComboBox::EditableComboBox(QWidget* parent)
    : QComboBox(parent)
{
    // Here, with every member made: a new child is an event().
    m_list = new QTreeView(this);
    m_renameError = new QLabel(this);
    m_list->setHeaderHidden(true);
    m_list->setRootIsDecorated(false);
    m_list->setItemsExpandable(false);
    m_list->setAllColumnsShowFocus(true);
    m_list->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_list->header()->setStretchLastSection(false);
    setView(m_list);
    m_list->setItemDelegate(new RowDelegate(m_list));
    // The item view draws the border. Suppress the extra native popup frame.
    m_popup = m_list->window();
    if (auto* popup = qobject_cast<QFrame*>(m_popup); popup && popup->windowType() == Qt::Popup)
    {
        popup->setObjectName("EditableComboPopup");
        popup->setFrameShape(QFrame::NoFrame);
        popup->setWindowFlags(popup->windowFlags() | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint);
        if (auto* layout = qobject_cast<QBoxLayout*>(popup->layout()))
        {
            layout->addWidget(m_renameError);
            layout->setStretchFactor(m_list, 1); // the error as tall as its text
        }
    }
    m_renameError->setObjectName("EditableComboError");
    m_renameError->setFont(Dialog::LobbyTheme::uiFont(11));
    m_renameError->setTextFormat(Qt::PlainText);
    m_renameError->setWordWrap(true);
    m_renameError->hide();
    m_popup->installEventFilter(this);
    m_list->installEventFilter(this);
    m_list->viewport()->installEventFilter(this);
}

bool EditableComboBox::refill(const std::function<bool()>& fill)
{
    const QString highlighted = itemData(m_list->currentIndex().row()).toString();
    const int highlightedRow = m_list->currentIndex().row();
    if (!fill())
        return false;
    endEdit();
    addButtons();
    if (m_popup->isVisible() && count() > 0)
    {
        // An open list stays open, where it was.
        const int row = highlighted.isEmpty() ? -1 : findData(highlighted);
        m_list->setCurrentIndex(model()->index(row >= 0 ? row : std::clamp(highlightedRow, 0, count() - 1), 0));
        m_list->setFocus();
        fitPopup();
    }
    return true;
}

void EditableComboBox::addButtons()
{
    m_buttons.clear();
    auto* rows = static_cast<QStandardItemModel*>(model());
    rows->setColumnCount(2);
    for (int i = 0; i < count(); ++i)
    {
        const QString id = editableId(i);
        m_list->setFirstColumnSpanned(i, {}, id.isEmpty());
        if (id.isEmpty())
            continue;

        auto* cell = new QStandardItem;
        cell->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        cell->setSizeHint(QSize(kButtonsWidth, kButtonSize));
        rows->setItem(i, 1, cell);
        auto* actions = new QWidget(m_list->viewport());
        auto* layout = new QHBoxLayout(actions);
        layout->setContentsMargins(0, 0, 2, 0);
        layout->setSpacing(2);
        RowButtons& buttons = m_buttons[id];
        buttons.Left = new IconButton(QString(), kButtonSize, actions);
        buttons.Right = new IconButton(QString(), kButtonSize, actions);
        for (IconButton* button : { buttons.Left.data(), buttons.Right.data() })
        {
            button->setFocusPolicy(Qt::StrongFocus);
            button->installEventFilter(this);
            layout->addWidget(button);
        }
        connect(buttons.Left, &QToolButton::clicked, this, [this, id]() {
            if (m_editId == id)
                confirmEdit();
            else
                startEdit(id, RowEdit::Rename);
        });
        connect(buttons.Right, &QToolButton::clicked, this, [this, id]() {
            if (m_editId == id)
                endEdit();
            else
                startEdit(id, RowEdit::Delete);
        });
        updateButtons(id);
        m_list->setIndexWidget(cell->index(), actions);
    }
    m_list->setColumnHidden(1, m_buttons.isEmpty());
    fitColumns();
}

void EditableComboBox::fitColumns()
{
    const int buttons = m_list->isColumnHidden(1) ? 0 : kButtonsWidth;
    m_list->setColumnWidth(0, m_list->viewport()->width() - buttons);
    if (buttons > 0)
        m_list->setColumnWidth(1, buttons);
}

int EditableComboBox::rowOf(const QString& id) const
{
    for (int i = 0; i < count(); ++i)
    {
        if (editableId(i) == id)
            return i;
    }
    return -1;
}

void EditableComboBox::fitPopup()
{
    if (!m_popup->isVisible())
        return;
    int height = m_list->height() - m_list->viewport()->height();
    for (int i = 0; i < std::min(count(), maxVisibleItems()); ++i)
        height += m_list->visualRect(model()->index(i, 0)).height();
    if (!m_renameError->isHidden())
        height += m_renameError->heightForWidth(m_popup->width());
    // It keeps the edge by the combo box, on a screen it fits on.
    const QRect bounds = screen()->availableGeometry();
    QRect rect = m_popup->geometry();
    const int bottom = rect.bottom();
    const bool above = bottom <= mapToGlobal(QPoint()).y();
    rect.setHeight(std::min(height, bounds.height()));
    if (above)
        rect.moveBottom(bottom);
    rect.moveTop(std::clamp(rect.top(), bounds.top(), bounds.bottom() + 1 - rect.height()));
    m_popup->setGeometry(rect);
}

bool EditableComboBox::event(QEvent* event)
{
    // The list is a popup, so the input method (Japanese text) goes on talking
    // to the combo box, its window's focus: passed on to the name being typed.
    if (m_name && event->type() == QEvent::InputMethod)
        return QCoreApplication::sendEvent(m_name, event);
    if (m_name && event->type() == QEvent::InputMethodQuery)
    {
        QCoreApplication::sendEvent(m_name, event);
        auto* query = static_cast<QInputMethodQueryEvent*>(event);
        const QPoint offset = mapFromGlobal(m_name->mapToGlobal(QPoint()));
        for (const auto what : { Qt::ImCursorRectangle, Qt::ImAnchorRectangle })
        {
            if (query->queries() & what)
                query->setValue(what, query->value(what).toRectF().translated(offset));
        }
        return true;
    }
    return QComboBox::event(event);
}

void EditableComboBox::changeEvent(QEvent* event)
{
    QComboBox::changeEvent(event);
    // A match started: a list that's disabled too couldn't be closed.
    if (event->type() == QEvent::EnabledChange && !isEnabled() && m_popup->isVisible())
        hidePopup();
}

bool EditableComboBox::eventFilter(QObject* watched, QEvent* event)
{
    const QEvent::Type type = event->type();
    if (watched == m_popup && type == QEvent::Hide)
        endEdit();
    // Not a header that stretches: the sheet's padding leaves it too narrow.
    if (watched == m_list->viewport() && type == QEvent::Resize)
        fitColumns();
    const bool editing = m_edit != RowEdit::None;
    // A double click on the pencil doesn't press the check mark it becomes.
    if (type == QEvent::MouseButtonDblClick && m_edit == RowEdit::Rename && watched == m_buttons.value(m_editId).Left)
        return true;
    if (watched != m_list && watched != m_list->viewport())
        return QComboBox::eventFilter(watched, event);

    switch (type)
    {
    case QEvent::MouseButtonPress:
    case QEvent::MouseButtonDblClick:
        // While a row is being edited, a click on another only ends that.
        m_ignoreRelease = editing;
        endEdit();
        if (editing)
            return true;
        break;
    case QEvent::MouseButtonRelease:
        if (editing || m_ignoreRelease)
        {
            m_ignoreRelease = false;
            return true;
        }
        break;
    case QEvent::MouseMove:
        // The row being edited stays the current one.
        if (editing)
            return true;
        break;
    case QEvent::ShortcutOverride:
    case QEvent::KeyPress:
    {
        // Keys the name or a row's button don't take come here too.
        auto* keyEvent = static_cast<QKeyEvent*>(event);
        const int key = keyEvent->key();
        const bool enter = key == Qt::Key_Return || key == Qt::Key_Enter;
        auto* button = enter ? qobject_cast<IconButton*>(m_popup->focusWidget()) : nullptr;
        const QString id = editableId(m_list->currentIndex().row());
        const bool manage = (key == Qt::Key_F2 || key == Qt::Key_Delete) && !id.isEmpty();
        if (!editing && !button && !manage)
            break;
        event->accept();
        if (type == QEvent::ShortcutOverride || keyEvent->isAutoRepeat())
            return true;
        if (button)
            button->click();
        else if (editing && key == Qt::Key_Escape)
            endEdit();
        else if (enter && m_edit == RowEdit::Rename)
            confirmEdit();
        else if (!editing)
            startEdit(id, key == Qt::Key_F2 ? RowEdit::Rename : RowEdit::Delete);
        return true;
    }
    default:
        break;
    }
    return QComboBox::eventFilter(watched, event);
}

void EditableComboBox::updateButtons(const QString& id)
{
    const RowButtons buttons = m_buttons.value(id);
    if (!buttons.Left || !buttons.Right)
        return;
    const QString name = nameOf(rowOf(id));
    const QString rename = tr("Rename %1").arg(name);
    const QString remove = tr("Delete %1").arg(name);
    const bool editing = m_editId == id;
    // The x is where the trash was, so a double click there deletes nothing.
    buttons.Left->setIconName(editing ? QStringLiteral("check-line") : QStringLiteral("edit-line"));
    buttons.Right->setIconName(editing ? QStringLiteral("close-line")
                                       : QStringLiteral(":/icons/black/svg/delete-bin-line.svg"));
    buttons.Left->setIconColorOverride(editing && m_edit == RowEdit::Delete ? Dialog::LobbyTheme::tokens().bad : QColor());
    buttons.Left->setAccessibleName(!editing ? rename : m_edit == RowEdit::Delete ? remove : tr("Save"));
    buttons.Right->setAccessibleName(editing ? tr("Cancel") : remove);
}

void EditableComboBox::startEdit(const QString& id, RowEdit edit)
{
    endEdit();
    const int row = rowOf(id);
    const RowButtons buttons = m_buttons.value(id);
    if (row < 0 || !buttons.Right)
        return;
    m_edit = edit;
    m_editId = id;
    m_list->setCurrentIndex(model()->index(row, 0));
    updateButtons(id);
    if (edit == RowEdit::Delete)
    {
        buttons.Right->setFocus();
        return;
    }
    m_name = new QLineEdit(nameOf(row), m_list->viewport());
    m_name->setMaxLength(maxNameLength());
    m_name->setAccessibleName(tr("New name for %1").arg(nameOf(row)));
    m_name->setFixedHeight(m_list->visualRect(model()->index(row, 0)).height());
    m_list->setIndexWidget(model()->index(row, 0), m_name);
    connect(m_name, &QLineEdit::textEdited, this, [this]() { showRenameError(QString()); });
    m_name->selectAll();
    m_name->setFocus();
    QGuiApplication::inputMethod()->update(Qt::ImEnabled);
}

void EditableComboBox::endEdit()
{
    if (m_edit == RowEdit::None)
        return;
    const QString id = m_editId;
    m_edit = RowEdit::None;
    m_editId.clear();
    if (m_popup->isVisible())
        m_list->setFocus();
    if (m_name)
    {
        m_name->hide();
        const int row = rowOf(id);
        if (row >= 0)
            m_list->setIndexWidget(model()->index(row, 0), nullptr);
        m_name = nullptr;
        showRenameError(QString());
        QGuiApplication::inputMethod()->update(Qt::ImEnabled);
    }
    updateButtons(id);
}

void EditableComboBox::showRenameError(const QString& why)
{
    if (m_name)
    {
        m_name->setProperty("state", why.isEmpty() ? QString() : QStringLiteral("error"));
        m_name->style()->unpolish(m_name);
        m_name->style()->polish(m_name);
    }
    if (m_renameError->isHidden() && why.isEmpty())
        return;
    m_renameError->setText(why);
    m_renameError->setVisible(!why.isEmpty());
    fitPopup();
}

void EditableComboBox::confirmEdit()
{
    if (m_edit == RowEdit::Delete)
    {
        deleteEntry(m_editId);
    }
    else if (m_name)
    {
        if (const QString why = renameEntry(m_editId, m_name->text()); !why.isEmpty())
        {
            showRenameError(why);
            m_name->setFocus();
            return;
        }
    }
    endEdit();
    // Once this click or key is done with: the list is filled again for it,
    // which deletes the row's buttons.
    QMetaObject::invokeMethod(this, &EditableComboBox::entriesChanged, Qt::QueuedConnection);
}
