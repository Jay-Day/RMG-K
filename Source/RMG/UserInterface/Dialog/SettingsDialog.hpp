/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#ifndef SETTINGSDIALOG_HPP
#define SETTINGSDIALOG_HPP

#include <string>
#include <vector>

#include <QStandardItemModel>
#include <QButtonGroup>
#include <QHBoxLayout>
#include <QCheckBox>
#include <QStringList>
#include <QTreeWidget>
#include <QDialog>
#include <QString>
#include <QWidget>
#include <QColor>
#include <QMutex>
#include <QStackedWidget>

#include <RMG-Core/RomSettings.hpp>
#include <RMG-Core/RomHeader.hpp>
#include <RMG-Core/Plugins.hpp>
#include <RMG-Core/Rom.hpp>

// needed for KeyBindButton in ui_SettingsDialog
#include "UserInterface/Widget/KeybindButton.hpp"

using namespace UserInterface::Widget;

#include "ui_SettingsDialog.h"

namespace UserInterface
{
namespace Dialog
{
class SettingsDialog : public QDialog, private Ui::SettingsDialog
{
    Q_OBJECT

  private:
    enum class SettingsDialogAction
    {
      ConnectSignals = 0,
      LoadSettings,
      LoadDefaultSettings,
      SaveSettings
    };

    bool showGameSettings = false;

    QString currentGameFile;
    CoreRomType     currentGameType;
    CoreRomHeader   currentGameHeader;
    CoreRomSettings currentGameSettings;
    CoreRomSettings defaultGameSettings;
    std::string     gameSection;

    int             keybindButtonTimerId  = -1;
    int             keybindButtonTimeLeft = 5;
    KeybindButton*  currentKeybindButton  = nullptr;

    QColor currentBackgroundColor;
    QColor currentTextColor;
    QCheckBox* rollbackVerboseStatsCheckBox = nullptr;
    QCheckBox* rollbackStallDiagnosticsCheckBox = nullptr;
    QCheckBox* rollbackEmulationDiagnosticsCheckBox = nullptr;
    QCheckBox* rollbackPacingTraceCheckBox = nullptr;
    QCheckBox* rollbackEnableLocalTestingCheckBox = nullptr;
    QCheckBox* rollbackVerbosePifInputLoggingCheckBox = nullptr;
    QCheckBox* rollbackVerboseGlideInputLoggingCheckBox = nullptr;
    QCheckBox* rollbackPingDiagnosticsCheckBox = nullptr;
    QCheckBox* rollbackHideLocationCheckBox = nullptr;
    QCheckBox* rollbackRememberInputDelayCheckBox = nullptr;

    std::vector<CorePlugin> pluginList;

    QTreeWidget* settingsNavigation = nullptr;
    QStackedWidget* settingsPages = nullptr;
    QLineEdit* settingsSearch = nullptr;
    QPushButton* controllerConfigButton = nullptr;
    QPushButton* graphicsConfigButton = nullptr;
    void setupNavigation(QWidget* rollbackPage, QWidget* diagnosticsPage);
    void setupSettingsFonts(QWidget* sidebar);
    void setupShortcutsPage();
    void selectSettingsPage(int id);

    // Display > Theme: the appearance (AppTheme::Appearance) and the accent
    // (LobbyTheme::accentCode), previewed as they're picked.
    QWidget* appearanceSection = nullptr;
    QButtonGroup* appearanceGroup = nullptr;
    QComboBox* accentCombo = nullptr;   // the presets, then Custom…
    QPushButton* accentSwatch = nullptr; // Custom's color; picks another
    QLabel* accentNote = nullptr;
    // the stored ones, which Cancel goes back to
    int savedAppearance = 0;
    int savedAccent = 0;
    // LobbyTheme::styleKey of the style sheet set, -1 before the first
    int appliedStyleKey = -1;
    void setupAppearanceControls(void);
    void refreshAppearanceIcons(void);
    void refreshAccentNote(void);
    void pickCustomAccent(void);
    void selectAppearance(int appearance, int accentCode);
    void applySettingsStyle(void);

    // Netplay > Replays: the folder's size and what the limit holds, under
    // the limit. The folder is measured off the UI thread.
    QLabel* replayFolderUsage = nullptr;
    // Netplay > Match recordings (rmgr); only built in netplay builds
    QCheckBox* rmgrFeatureCheckBox = nullptr;
    QCheckBox* rmgrOfflineMatchesCheckBox = nullptr;
    QString replayFolderMeasured;    // the folder measured last
    int replayFolderMeasurement = 0; // counts measurements: only the latest is shown
    qint64 replayFolderSize = -1;    // -1 until the first one is in
    void measureReplayFolder(const QString& folder);
    void updateReplayFolderUsage(void);

    int currentIndex(void);

    void restoreDefaults(int);
    void loadSettings(int);
    void saveSettings(int);

    void loadCoreSettings(void);
    void loadGameSettings(void);
    void loadGameCoreSettings(void);
    void loadGamePluginSettings(void);
    void loadPluginSettings(void);
    void loadDirectorySettings(void);
    void load64DDSettings(void);
    void loadHotkeySettings(void);
    void loadInterfaceGeneralSettings(void);
    void loadInterfaceEmulationSettings(void);
    void loadInterfaceRomBrowserSettings(void);
    void loadInterfaceLogSettings(void);
    void loadInterfaceOSDSettings(void);
    void loadInterfaceNetplaySettings(void);
    void loadRollbackSettings(void);

    void loadDefaultCoreSettings(void);
    void loadDefaultGameSettings(void);
    void loadDefaultGameCoreSettings(void);
    void loadDefaultGamePluginSettings(void);
    void loadDefaultPluginSettings(void);
    void loadDefaultDirectorySettings(void);
    void loadDefault64DDSettings(void);
    void loadDefaultRecordingSettings(void);
    void loadDefaultHotkeySettings(void);
    void loadDefaultInterfaceGeneralSettings(void);
    void loadDefaultInterfaceEmulationSettings(void);
    void loadDefaultInterfaceRomBrowserSettings(void);
    void loadDefaultInterfaceLogSettings(void);
    void loadDefaultInterfaceOSDSettings(void);
    void loadDefaultNetplayOverlaySettings(void);
    void loadDefaultInterfaceNetplaySettings(void);
    void loadDefaultRollbackSettings(void);
    void loadDefaultDiagnosticsSettings(void);

    void saveSettings(void);
    void saveCoreSettings(void);
    void saveGameSettings(void);
    void saveGameCoreSettings(void);
    void saveGamePluginSettings(void);
    void savePluginSettings(void);
    void saveDirectorySettings(void);
    void save64DDSettings(void);
    void saveHotkeySettings(void);
    void saveInterfaceGeneralSettings(void);
    void saveInterfaceEmulationSettings(void);
    void saveInterfaceRomBrowserSettings(void);
    void saveInterfaceLogSettings(void);
    void saveInterfaceOSDSettings(void);
    void saveInterfaceNetplaySettings(void);
    void saveRollbackSettings(void);

    void commonHotkeySettings(SettingsDialogAction);
    void commonPluginSettings(SettingsDialogAction);

#ifdef _WIN32
    void populateExclusiveFullscreenModes(void);
#endif
    void setIconsForEmulationInfoText(void);
    void hideEmulationInfoText(void);
    void updateKailleraRecordingCapControls(void);
    void updateOSDSettingsEnabledState(void);
    void setupOsdFontRow(QLabel *label, QComboBox *fonts, QPushButton *chooseButton, QPushButton *defaultButton,
                         const QStringList& families);

    void chooseDirectory(QLineEdit *, QString caption);
    void chooseFile(QLineEdit *, QString caption, QString filter = "", QStringList md5List = {});
    void chooseColor(QPushButton *, QColor *, bool skipChoice = false);

    bool applyPluginSettings(void);

  protected:
    void closeEvent(QCloseEvent* event) Q_DECL_OVERRIDE;
    void timerEvent(QTimerEvent* event) Q_DECL_OVERRIDE;
    void changeEvent(QEvent* event) Q_DECL_OVERRIDE;

  public:
    void done(int result) Q_DECL_OVERRIDE;

  protected:

  private slots:
    void on_buttonBox_clicked(QAbstractButton *);

    void on_changeScreenShotDirButton_clicked(void);
    void on_changeSaveStateDirButton_clicked(void);
    void on_changeSaveSramDirButton_clicked(void);
    void on_changeKailleraRecordsDirectoryButton_clicked(void);
    void on_kailleraRecordByDefaultCheckBox_toggled(bool checked);
    void on_kailleraRecordingCapEnabledCheckBox_toggled(bool checked);

    void on_changeBackgroundColorButton_clicked(void);
    void on_changeTextColorButton_clicked(void);

    void on_KeybindButton_KeybindingChanged(KeybindButton* button);
    void on_KeybindButton_Clicked(KeybindButton* button);

    void on_coreCpuEmulatorComboBox_currentIndexChanged(int);

    void on_changeNTSCPifRomButton_clicked(void);
    void on_changePALPifRomButton_clicked(void);
  public:
    SettingsDialog(QWidget *parent, QString file = "");
    ~SettingsDialog(void);

    void ShowGameTab(void);
    void ShowPluginsTab(void);
    void SetConfigActions(QAction* controllerAction, QAction* graphicsAction);
};
} // namespace Dialog
} // namespace UserInterface

#endif // SETTINGSDIALOG_HPP
