/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#ifndef MAINWINDOW_HPP
#define MAINWINDOW_HPP

#include <QDialog>
#include <QAbstractButton>

#include <RMG-Core/Plugins.hpp>

#include "ui_MainDialog.h"

namespace UserInterface
{
class MainDialog : public QDialog, private Ui::MainDialog
{
Q_OBJECT
public:
    MainDialog(QWidget *parent, bool muted);
    ~MainDialog(void);

    // whether the sound is muted after the dialog
    bool IsMuted(void) const;

protected:
    void changeEvent(QEvent* event) Q_DECL_OVERRIDE;

private:
    bool muted = false;

    void setIconsForEmulationInfoText(void);
    void hideEmulationInfoText(void);
    void updateVolumeIcon(void);
    CoreSmashReverb getSmashReverb(void) const;
    void setSmashReverb(int reverb);
    void updateSmashLabels(void);

private slots:
    void on_volumeSlider_valueChanged(int value);
    void on_muteCheckBox_toggled(bool checked);
    void smashMusicChanged(void);

    void on_buttonBox_clicked(QAbstractButton *);
};
}

#endif // MAINWINDOW_HPP