#ifndef EDITABLECOMBOBOX_HPP
#define EDITABLECOMBOBOX_HPP

#include <QComboBox>
#include <QMap>
#include <QPointer>

#include <functional>

class QLabel;
class QLineEdit;
class QTreeView;

namespace UserInterface
{
namespace Dialog
{
class IconButton;
}

namespace Widget
{

// A combo box whose named entries are renamed and deleted in their rows, while
// the list stays open. Which entries those are and where they're kept is up
// to what derives from it.
class EditableComboBox : public QComboBox
{
    Q_OBJECT

  public:
    explicit EditableComboBox(QWidget* parent);

    // Entry data: true for one listed in the theme's muted colour.
    static constexpr int MutedRole = Qt::UserRole + 100;

  signals:
    // An entry was renamed or deleted here: its handlers fill the list again.
    void entriesChanged();

  protected:
    // Fills the list, unless fill leaves it as it was (false). That ends a
    // row's rename or delete, but doesn't close the list.
    bool refill(const std::function<bool()>& fill);
    // The entry's id when it can be renamed and deleted, else empty.
    virtual QString editableId(int index) const = 0;
    // The entry's name, when its text has more than that.
    virtual QString nameOf(int index) const { return itemText(index); }
    // Renames the entry. Why it can't have that name; empty when it's done.
    virtual QString renameEntry(const QString& id, const QString& name) = 0;
    virtual void deleteEntry(const QString& id) = 0;
    virtual int maxNameLength() const { return 32767; }

    bool event(QEvent* event) override;
    void changeEvent(QEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

  private:
    enum class RowEdit { None, Rename, Delete };
    // An entry's: a pencil and a trash can, or a check mark and an x while
    // it's the one being edited.
    struct RowButtons
    {
        QPointer<Dialog::IconButton> Left;
        QPointer<Dialog::IconButton> Right;
    };

    int rowOf(const QString& id) const;
    void addButtons();
    void fitColumns();
    void startEdit(const QString& id, RowEdit edit);
    void endEdit();
    void confirmEdit();
    void updateButtons(const QString& id);
    // Why the name typed can't be it; empty when it's being changed.
    void showRenameError(const QString& why);
    // The open list to its rows, and the error under them.
    void fitPopup();

    QTreeView* m_list = nullptr;
    QWidget* m_popup = nullptr;
    QLabel* m_renameError = nullptr;
    QMap<QString, RowButtons> m_buttons; // by entry id
    RowEdit m_edit = RowEdit::None;
    QString m_editId;
    QPointer<QLineEdit> m_name;
    bool m_ignoreRelease = false;
};

} // namespace Widget
} // namespace UserInterface

#endif // EDITABLECOMBOBOX_HPP
