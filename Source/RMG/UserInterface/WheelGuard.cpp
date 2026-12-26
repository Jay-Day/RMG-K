#include "WheelGuard.hpp"

#include <QAbstractScrollArea>
#include <QAbstractSlider>
#include <QAbstractSpinBox>
#include <QApplication>
#include <QComboBox>
#include <QEvent>
#include <QScrollBar>
#include <QWidget>

using namespace UserInterface;

void WheelGuard::Install(void)
{
    QCoreApplication *app = QCoreApplication::instance();
    if (app == nullptr || app->findChild<WheelGuard *>(QString(), Qt::FindDirectChildrenOnly) != nullptr)
    {
        return;
    }
    app->installEventFilter(new WheelGuard(app));
}

WheelGuard::WheelGuard(QObject *parent) : QObject(parent)
{
}

bool WheelGuard::isValueField(const QWidget *widget)
{
    // A scroll bar is the page's own way of scrolling.
    if (qobject_cast<const QScrollBar *>(widget) != nullptr)
    {
        return false;
    }
    return qobject_cast<const QComboBox *>(widget) != nullptr ||
           qobject_cast<const QAbstractSpinBox *>(widget) != nullptr ||
           qobject_cast<const QAbstractSlider *>(widget) != nullptr;
}

bool WheelGuard::inScrollingView(const QWidget *widget)
{
    for (const QWidget *parent = widget; !parent->isWindow() && parent->parentWidget() != nullptr;)
    {
        parent = parent->parentWidget();
        if (qobject_cast<const QAbstractScrollArea *>(parent) != nullptr)
        {
            return true;
        }
    }
    return false;
}

bool WheelGuard::eventFilter(QObject *object, QEvent *event)
{
    switch (event->type())
    {
    case QEvent::Polish:
    {
        // Combo boxes and spin boxes take focus when the wheel turns over them
        // (Qt::WheelFocus), before any filter sees the wheel: a page scrolled
        // past one would hand it focus, and with it the wheel.
        auto *widget = qobject_cast<QWidget *>(object);
        if (widget != nullptr && widget->focusPolicy() == Qt::WheelFocus && isValueField(widget))
        {
            widget->setFocusPolicy(Qt::StrongFocus);
        }
        break;
    }
    case QEvent::Wheel:
    {
        auto *widget = qobject_cast<QWidget *>(object);
        if (widget != nullptr && isValueField(widget) && !widget->hasFocus() && inScrollingView(widget))
        {
            // Ignored, the wheel goes on up the field's parents to the view,
            // which scrolls. A combo box's open list is a view of its own,
            // not the field, so it still scrolls.
            event->ignore();
            return true;
        }
        break;
    }
    default:
        break;
    }

    return QObject::eventFilter(object, event);
}
