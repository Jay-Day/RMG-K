#ifndef WHEELGUARD_HPP
#define WHEELGUARD_HPP

#include <QObject>

class QWidget;

namespace UserInterface
{
// Keeps the mouse wheel, while it scrolls a page, from changing the combo box,
// spin box or slider that passes under the cursor. Over such a field inside a
// scrolling view, the wheel scrolls the view unless the field has keyboard
// focus (it was clicked or tabbed to); an open combo box list scrolls as usual.
// Installed once on the application, so every window has it, the plugins'
// settings dialogs included.
class WheelGuard : public QObject
{
    Q_OBJECT

  public:
    // Installs it on the application; call once, before any window is made.
    static void Install(void);

  protected:
    explicit WheelGuard(QObject *parent);

    bool eventFilter(QObject *object, QEvent *event) override;

  private:
    // A combo box, spin box or slider, but not a scroll bar.
    static bool isValueField(const QWidget *widget);
    // Inside a scrolling view: a scroll area, list, tree or table.
    static bool inScrollingView(const QWidget *widget);
};
} // namespace UserInterface

#endif // WHEELGUARD_HPP
