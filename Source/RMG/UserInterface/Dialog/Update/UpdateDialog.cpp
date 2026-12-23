/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#include "UpdateDialog.hpp"
#include "DownloadUpdateDialog.hpp"
#include "Utilities/QtMessageBox.hpp"

#include <QNetworkAccessManager>
#include <QDesktopServices>
#include <QNetworkReply>
#include <QTemporaryDir>
#include <QPushButton>
#include <QJsonArray>
#include <QFileInfo>
#include <QProcess>
#include <QFile>

#include <RMG-Core/Settings.hpp>

using namespace UserInterface::Dialog;
using namespace Utilities;

UpdateDialog::UpdateDialog(QWidget *parent, QJsonObject jsonObject, bool forced) : QDialog(parent)
{
    this->setupUi(this);

    this->jsonObject = jsonObject;

#ifdef RMGK_TEST_BUILD_NUMBER
    this->label->setText(jsonObject.value("name").toString() + " Available");
#else
    this->label->setText(jsonObject.value("tag_name").toString() + " Available");
#endif
    // the release notes are GitHub markdown: show them formatted
    this->textEdit->setMarkdown(jsonObject.value("body").toString());

    // change ok button text to 'Update'
    QPushButton* button = this->buttonBox->button(QDialogButtonBox::Ok);
    button->setText("Update");

    // don't show the 'Don't check for updates again' checkbox,
    // when the user requested we check for updates
    this->disableUpdateCheckCheckBox->setHidden(forced);
}

UpdateDialog::~UpdateDialog(void)
{
}

void UpdateDialog::on_disableUpdateCheckCheckBox_stateChanged(int state)
{
    CoreSettingsSetValue(SettingsID::GUI_CheckForUpdates, (state == Qt::Unchecked));
    CoreSettingsSave();
}

QString UpdateDialog::GetFileName(void)
{
    return this->filename;
}

QUrl UpdateDialog::GetUrl(void)
{
    return this->url;
}

void UpdateDialog::accept(void)
{
    QJsonArray jsonArray = jsonObject["assets"].toArray();
    QString filenameToDownload;
    QUrl urlToDownload;

#if defined(RMGK_TEST_BUILD_NUMBER) && defined(_WIN32)
    const QString testPackage = "RMG-K-Test-Windows64.zip";
#elif defined(RMGK_TEST_BUILD_NUMBER)
    const QString testPackage = "RMG-K-Test-Linux64.AppImage";
#elif defined(_WIN32)
    const bool isWin32Setup = QFile::exists("unins000.exe") && QFile::exists("unins000.dat");
#endif // _WIN32

    for (const QJsonValue& value : jsonArray)
    {
        QJsonObject object = value.toObject();

        const QString filename = object.value("name").toString();
#ifdef RMGK_TEST_BUILD_NUMBER
        const bool matches = filename == testPackage && QSysInfo::buildCpuArchitecture() == "x86_64";
#else
        const QString lowerFilename = filename.toLower();
#ifdef _WIN32
        const bool matches =
            ((QSysInfo::buildCpuArchitecture() == "x86_64" && lowerFilename.contains("windows64")) ||
             lowerFilename.contains("windows-" + QSysInfo::buildCpuArchitecture())) &&
            lowerFilename.contains(isWin32Setup ? "setup" : "portable") &&
            lowerFilename.endsWith(isWin32Setup ? ".exe" : ".zip");
#else
        const bool matches =
            ((QSysInfo::buildCpuArchitecture() == "x86_64" && lowerFilename.contains("linux64")) ||
             lowerFilename.contains("linux-" + QSysInfo::buildCpuArchitecture())) &&
            lowerFilename.contains("portable") && lowerFilename.endsWith(".appimage");
#endif // _WIN32
#endif // RMGK_TEST_BUILD_NUMBER
        if (matches)
        {
            filenameToDownload = filename;
            urlToDownload = QUrl(object.value("browser_download_url").toString());
            break;
        }
    }

    if (filenameToDownload.isEmpty())
    {
        QtMessageBox::Error(this, "Failed to find update file");
        QDialog::reject();
        return;
    }

    this->url = urlToDownload;
    this->filename = filenameToDownload;
    QDialog::accept();
}
