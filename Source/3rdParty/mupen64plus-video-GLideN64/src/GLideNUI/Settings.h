#ifndef SETTINGS_H
#define SETTINGS_H

struct Config;

// RMG-K: the settings to work on are a parameter. The settings window has its
// own, apart from the ones the game runs with (see Config_GLideNUI.cpp).
void loadSettings(Config & config, const QString & _strIniFolder, const QString & _strSharedIniFolder);
void writeSettings(const Config & config, const QString & _strIniFolder);
void resetSettings(Config & config, const QString & _strIniFolder);
void loadCustomRomSettings(Config & config, const QString & _strIniFolder, const QString & _strSharedIniFolder, const char * _strRomName);
void saveCustomRomSettings(const Config & config, const QString & _strIniFolder, const QString & _strSharedIniFolder, const char * _strRomName);
QString getTranslationFile(const Config & config);
bool rmgkIniStoreGate(const QString & _strSharedIniFolder, const char * _strRomName);
bool rmgkIniByteCompareLite(const QString & _strSharedIniFolder, const char * _strRomName);
QStringList getProfiles(const QString & _strIniFolder);
QString getCurrentProfile(const QString & _strIniFolder);
void changeProfile(Config & config, const QString & _strIniFolder, const QString & _strSharedIniFolder, const QString & _strProfile);
void addProfile(const Config & config, const QString & _strIniFolder, const QString & _strProfile);
void removeProfile(const QString & _strIniFolder, const QString & _strProfile);

#endif // SETTINGS_H

