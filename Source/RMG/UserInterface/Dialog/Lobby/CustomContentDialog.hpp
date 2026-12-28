/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 3.
 */
#ifndef CUSTOMCONTENTDIALOG_HPP
#define CUSTOMCONTENTDIALOG_HPP

#ifdef NETPLAY

#include "CustomContent.hpp"

#include <QDialog>
#include <QList>
#include <QString>

class QLabel;
class QScrollArea;
class QTimer;

namespace UserInterface
{
namespace Dialog
{
class ElidedLabel;
class LobbyButton;

// Asks a player before a room's custom GameShark codes and patch files are
// used on their PC. Accepted means yes; closing it any other way means no.
class CustomContentDialog : public QDialog
{
    Q_OBJECT

  public:
    explicit CustomContentDialog(QWidget* parent = nullptr);

    // What it asks about. While it's open this replaces the list, and "Yes"
    // stays off for a moment, so a click meant for the old list doesn't
    // accept the new one.
    void setContent(const QString& roomName, const QString& gameName, const QString& hostName,
                    const QList<CustomContent::Item>& items);

  private:
    ElidedLabel* m_title = nullptr;
    ElidedLabel* m_where = nullptr;
    QLabel* m_what = nullptr;
    QScrollArea* m_lists = nullptr;
    LobbyButton* m_yesButton = nullptr;
    QTimer* m_yesDelay = nullptr;
};

} // namespace Dialog
} // namespace UserInterface

#endif // NETPLAY
#endif // CUSTOMCONTENTDIALOG_HPP
