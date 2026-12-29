/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 */
#ifndef DEBUGGER_TABCLOSE_HPP
#define DEBUGGER_TABCLOSE_HPP

#include "UserInterface/Dialog/Lobby/LobbyTheme.hpp"

#include <QApplication>
#include <QTabBar>
#include <QToolButton>

#include <functional>

namespace Debugger
{

// A plain X in the tab, as the script console draws it. The X is painted in
// the theme's ink: make it again when the palette changes.
inline void makeTabCloseButton(QTabBar* bar, int index, const std::function<void()>& close)
{
    QToolButton* button = new QToolButton(bar);
    button->setAutoRaise(true);
    button->setFocusPolicy(Qt::NoFocus);
    button->setCursor(Qt::ArrowCursor);
    button->setToolTip("Close");
    button->setIconSize(QSize(10, 10));
    // a transparent right border keeps the X off the tab's edge
    button->setFixedSize(28, 16);
    button->setStyleSheet("QToolButton { background: transparent; border: none; border-right: 12px solid transparent;"
                          " background-clip: padding; padding: 0; border-radius: 3px; }"
                          "QToolButton:hover { background: rgba(128, 128, 128, 70); }");
    button->setIcon(QIcon(UserInterface::Dialog::LobbyTheme::icon(QStringLiteral("close-line"), bar->palette().color(QPalette::ButtonText),
                                           10, qApp->devicePixelRatio())));
    QObject::connect(button, &QToolButton::clicked, bar, close);
    bar->setTabButton(index, QTabBar::RightSide, button);
}

// the only tab left has nothing to close to
inline void updateTabCloseButtons(QTabBar* bar)
{
    for (int i = 0; i < bar->count(); i++)
    {
        if (QWidget* button = bar->tabButton(i, QTabBar::RightSide))
            button->setVisible(bar->count() > 1);
    }
}

} // namespace Debugger

#endif // DEBUGGER_TABCLOSE_HPP
