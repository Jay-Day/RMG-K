/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#include "AboutDialog.hpp"
#include "UserInterface/Dialog/Lobby/LobbyTheme.hpp"

#include <QEvent>
#include <QRegularExpression>

#include <RMG-Core/Version.hpp>

using namespace UserInterface::Dialog;

AboutDialog::AboutDialog(QWidget* parent) : QDialog(parent)
{
    this->setupUi(this);
    const QString version = QString::fromStdString(CoreGetVersion());
    // the wordmark, as the lobby's header and the connect dialog set it
    this->titleLabel->setFont(LobbyTheme::brandFont(24, 0.3));
    this->versionLabel->setText(version);
    // prepare modified html w/ version
    this->html = this->textBrowser->toHtml();
    this->html.replace("{version}", version);
    // the text in the application's font, not the .ui's fixed one
    static const QRegularExpression bodyStyle(QStringLiteral("<body style=\"[^\"]*\">"));
    this->html.replace(bodyStyle, QStringLiteral("<body>"));
    this->applyLinkColor();
}

void AboutDialog::applyLinkColor(void)
{
    // the links in the theme's link color (the .ui's are a fixed blue)
    const QColor link = this->palette().color(QPalette::Link);
    if (link == this->linkColor)
    {
        return;
    }
    this->linkColor = link;
    QString html = this->html;
    html.replace(QStringLiteral("#1d99f3"), link.name(), Qt::CaseInsensitive);
    // show modified html
    this->textBrowser->setHtml(html);
}

void AboutDialog::changeEvent(QEvent* event)
{
    QDialog::changeEvent(event);
    if (event->type() == QEvent::PaletteChange)
    {
        this->applyLinkColor();
    }
}
