/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#include "MainDialog.hpp"

#include <RMG-Core/Emulation.hpp>
#include <RMG-Core/Plugins.hpp>
#include <RMG-Core/Settings.hpp>

#include <QEvent>
#include <QPushButton>

using namespace UserInterface;

static bool can_set_smash_volumes(void)
{
    if (!CoreIsEmulationRunning() && !CoreIsEmulationPaused())
    {
        return CoreHasSmashVolumes();
    }

    // also false when the running ROM isn't a Smash 64 one; this only sets
    // the volumes it already has
    return CoreApplySmashVolumeSettings();
}

MainDialog::MainDialog(QWidget* parent) : QDialog(parent)
{
    this->setupUi(this);
    this->setWindowIcon(QIcon(":Resource/RMG.png"));

    // Reset is a plain button beside the primary OK, as in Settings
    this->buttonBox->button(QDialogButtonBox::RestoreDefaults)->setAutoDefault(false);
    this->buttonBox->button(QDialogButtonBox::Ok)->setDefault(true);

    this->setIconsForEmulationInfoText();

    this->volumeSlider->setValue(CoreSettingsGetIntValue(SettingsID::Audio_Volume));
    this->muteCheckBox->setChecked(CoreSettingsGetBoolValue(SettingsID::Audio_Muted));
    this->on_volumeSlider_valueChanged(this->volumeSlider->value());

    this->defaultFrequencySpinBox->setValue(CoreSettingsGetIntValue(SettingsID::Audio_DefaultFrequency));
    this->resamplerComboBox->setCurrentText(QString::fromStdString(CoreSettingsGetStringValue(SettingsID::Audio_Resampler)));
    this->swapChannelsCheckBox->setChecked(CoreSettingsGetBoolValue(SettingsID::Audio_SwapChannels));

    this->musicSlider->setValue(CoreSettingsGetIntValue(SettingsID::Audio_SmashMusicVolume));
    this->reverbSlider->setValue(CoreSettingsGetIntValue(SettingsID::Audio_SmashReverbVolume));
    this->updateSmashVolumeLabels();
    this->smashVolumes->setEnabled(can_set_smash_volumes());
    // only now, so that opening the dialog changes no volume
    connect(this->musicSlider, &QSlider::valueChanged, this, &MainDialog::smashVolumeChanged);
    connect(this->reverbSlider, &QSlider::valueChanged, this, &MainDialog::smashVolumeChanged);

    if (!CoreIsEmulationRunning() && !CoreIsEmulationPaused())
    {
        this->hideEmulationInfoText();
    }
}

MainDialog::~MainDialog()
{
}

void MainDialog::setIconsForEmulationInfoText(void)
{
    QLabel* labels[] = {
        this->infoIconLabel_0
    };

    QIcon infoIcon = QIcon::fromTheme("information-line");
    QPixmap infoIconPixmap = infoIcon.pixmap(16, 16);
    
    for (QLabel* label : labels)
    {
        label->setPixmap(infoIconPixmap);
    }
}

void MainDialog::hideEmulationInfoText(void)
{
    QHBoxLayout *layouts[] = {this->emulationInfoLayout};

    for (const auto &layout : layouts)
    {
        for (int i = 0; i < layout->count(); i++)
        {
            QWidget *widget = layout->itemAt(i)->widget();
            widget->hide();
        }
    }
}

void MainDialog::updateVolumeIcon(void)
{
    const bool muted = this->muteCheckBox->isChecked() || this->volumeSlider->value() == 0;
    const QIcon icon = QIcon::fromTheme(muted ? "volume-mute-line" : "volume-up-line");
    this->volumeIconLabel->setPixmap(icon.pixmap(18, 18));
    this->volumeIconLabel->setVisible(!icon.isNull());
}

void MainDialog::updateSmashVolumeLabels(void)
{
    this->musicLabel->setText(QString::number(this->musicSlider->value()) + "%");
    this->reverbLabel->setText(QString::number(this->reverbSlider->value()) + "%");
}

void MainDialog::changeEvent(QEvent* event)
{
    QDialog::changeEvent(event);
    // the theme changed: the icon theme's pixmaps are drawn for the old one
    if (event->type() == QEvent::PaletteChange)
    {
        this->setIconsForEmulationInfoText();
        this->updateVolumeIcon();
    }
}

void MainDialog::on_volumeSlider_valueChanged(int value)
{
    this->volumeLabel->setText(QString::number(value) + "%");
    this->updateVolumeIcon();
}

void MainDialog::on_muteCheckBox_toggled(bool)
{
    this->updateVolumeIcon();
}

void MainDialog::smashVolumeChanged(void)
{
    this->updateSmashVolumeLabels();
    // heard right away; only OK saves it
    CoreSetSmashVolumes(this->musicSlider->value(), this->reverbSlider->value());
}

void MainDialog::on_buttonBox_clicked(QAbstractButton* button)
{
    QPushButton *pushButton = (QPushButton *)button;
    QPushButton *okButton = this->buttonBox->button(QDialogButtonBox::Ok);
    QPushButton *defaultButton = this->buttonBox->button(QDialogButtonBox::RestoreDefaults);

    if (pushButton == okButton)
    {
        CoreSettingsSetValue(SettingsID::Audio_Volume, this->volumeSlider->value());
        CoreSettingsSetValue(SettingsID::Audio_Muted, this->muteCheckBox->isChecked());
        if (this->smashVolumes->isEnabled())
        {
            CoreSettingsSetValue(SettingsID::Audio_SmashMusicVolume, this->musicSlider->value());
            CoreSettingsSetValue(SettingsID::Audio_SmashReverbVolume, this->reverbSlider->value());
        }

        CoreSettingsSetValue(SettingsID::Audio_DefaultFrequency, this->defaultFrequencySpinBox->value());
        CoreSettingsSetValue(SettingsID::Audio_Resampler, this->resamplerComboBox->currentText().toStdString());
        CoreSettingsSetValue(SettingsID::Audio_SwapChannels, this->swapChannelsCheckBox->isChecked());
        CoreSettingsSave();
    }
    else if (pushButton == defaultButton)
    {
        if (this->tabWidget->currentIndex() == 0)
        { // volume settings
            this->volumeSlider->setValue(CoreSettingsGetDefaultIntValue(SettingsID::Audio_Volume));
            this->muteCheckBox->setChecked(CoreSettingsGetDefaultBoolValue(SettingsID::Audio_Muted));
            if (this->smashVolumes->isEnabled())
            {
                this->musicSlider->setValue(CoreSettingsGetDefaultIntValue(SettingsID::Audio_SmashMusicVolume));
                this->reverbSlider->setValue(CoreSettingsGetDefaultIntValue(SettingsID::Audio_SmashReverbVolume));
            }
        }
        else
        { // advanced settings
            this->defaultFrequencySpinBox->setValue(CoreSettingsGetDefaultIntValue(SettingsID::Audio_DefaultFrequency));
            this->resamplerComboBox->setCurrentText(QString::fromStdString(CoreSettingsGetDefaultStringValue(SettingsID::Audio_Resampler)));
            this->swapChannelsCheckBox->setChecked(CoreSettingsGetDefaultBoolValue(SettingsID::Audio_SwapChannels));
        }
    }
}
