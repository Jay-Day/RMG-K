#include <thread>
#include <QApplication>
#include <QTranslator>

#include "GLideNUI.h"
#include "AboutDialog.h"
#include "ConfigDialog.h"
#include "Settings.h"
#include "../Config.h"

#ifdef QT_STATICPLUGIN
#include <QtPlugin>
Q_IMPORT_PLUGIN(QWindowsIntegrationPlugin)
Q_IMPORT_PLUGIN(QICOPlugin)
Q_IMPORT_PLUGIN(QWindowsVistaStylePlugin)
#endif

//#define RUN_DIALOG_IN_THREAD

inline void initMyResource() { Q_INIT_RESOURCE(icon); }
inline void cleanMyResource() { Q_CLEANUP_RESOURCE(icon); }

static
int openConfigDialog(Config & config, void* parent, const wchar_t * _strFileName, const wchar_t * _strSharedFileName, const char * _romName, unsigned int _maxMSAALevel, float _maxAnisotropy, bool & _accepted)
{
	cleanMyResource();
	initMyResource();
	QString strIniFileName = QString::fromWCharArray(_strFileName);
	QString strSharedIniFileName = QString::fromWCharArray(_strSharedFileName);
	loadSettings(config, strIniFileName, strSharedIniFileName);
	if (config.generalEmulation.enableCustomSettings != 0 && _romName != nullptr && strlen(_romName) != 0)
		loadCustomRomSettings(config, strIniFileName, strSharedIniFileName, _romName);

	int argc = 1;
	char argv0[] = "GLideN64";
	char * argv[] = { argv0 };
	std::unique_ptr<QApplication> pQApp;
	QCoreApplication* pApp = QCoreApplication::instance();

	if (pApp == nullptr) {
		pQApp.reset(new QApplication(argc, argv));
		pApp = pQApp.get();
	}

	QTranslator translator;
	if (translator.load(getTranslationFile(config), strSharedIniFileName))
		pApp->installTranslator(&translator);

	/* only use parent when we've found an existing qt instance */
	QWidget* parentWidget = Q_NULLPTR;
	if (parent && !pQApp)
		parentWidget = (QWidget*)parent;

	ConfigDialog w(config, parentWidget, Qt::WindowTitleHint | Qt::WindowSystemMenuHint | Qt::WindowCloseButtonHint, _maxMSAALevel, _maxAnisotropy);

	w.setIniPath(strIniFileName, strSharedIniFileName);
	w.setRomName(_romName);
	w.setTitle();

	if (pQApp) {
		w.show();
	}

	int res = pQApp ? pQApp->exec() : w.exec();
	_accepted = w.isAccepted();
	return res;
}

static
int openAboutDialog(const wchar_t * _strFileName)
{
	cleanMyResource();
	initMyResource();

	int argc = 1;
	char argv0[] = "GLideN64";
	char * argv[] = { argv0 };
	QApplication a(argc, argv);

	QTranslator translator;
	if (translator.load(getTranslationFile(config), QString::fromWCharArray(_strFileName)))
		a.installTranslator(&translator);

	AboutDialog w(Q_NULLPTR, Qt::WindowTitleHint | Qt::WindowSystemMenuHint | Qt::WindowCloseButtonHint);
	w.show();
	return a.exec();
}

bool runConfigThread(Config & config, void* parent, const wchar_t * _strFileName, const wchar_t * _strSharedFileName, const char * _romName, unsigned int _maxMSAALevel, unsigned int _maxAnisotropy) {
	bool accepted = false;
#ifdef RUN_DIALOG_IN_THREAD
	std::thread configThread(openConfigDialog, std::ref(config), parent, _strFileName, _strSharedFileName, _maxMSAALevel, std::ref(accepted));
	configThread.join();
#else
	openConfigDialog(config, parent, _strFileName, _strSharedFileName, _romName, _maxMSAALevel, _maxAnisotropy, accepted);
#endif
	return accepted;

}

int runAboutThread(const wchar_t * _strFileName) {
#ifdef RUN_DIALOG_IN_THREAD
	std::thread aboutThread(openAboutDialog, _strFileName);
	aboutThread.join();
#else
	openAboutDialog(_strFileName);
#endif
	return 0;
}

EXPORT bool CALL RunConfig(Config & config, void* parent, const wchar_t * _strFileName, const wchar_t * _strUserFileName, const char * _romName, unsigned int _maxMSAALevel, unsigned int _maxAnisotropy)
{
	return runConfigThread(config, parent, _strFileName, _strUserFileName, _romName, _maxMSAALevel, _maxAnisotropy);
}

EXPORT int CALL RunAbout(const wchar_t * _strFileName)
{
	return runAboutThread(_strFileName);
}

EXPORT void CALL LoadConfig(Config & config, const wchar_t * _strFileName, const wchar_t * _strSharedFileName)
{
	loadSettings(config, QString::fromWCharArray(_strFileName), QString::fromWCharArray(_strSharedFileName));
}

EXPORT void CALL LoadCustomRomSettings(Config & config, const wchar_t * _strFileName, const wchar_t * _strSharedFileName, const char * _romName)
{
	loadCustomRomSettings(config, QString::fromWCharArray(_strFileName), QString::fromWCharArray(_strSharedFileName), _romName);
}

EXPORT int CALL RmgkIniStoreGate(const wchar_t * _strSharedFileName, const char * _romName)
{
	return rmgkIniStoreGate(QString::fromWCharArray(_strSharedFileName), _romName) ? 1 : 0;
}

EXPORT int CALL RmgkIniByteCompareLite(const wchar_t * _strSharedFileName, const char * _romName)
{
	return rmgkIniByteCompareLite(QString::fromWCharArray(_strSharedFileName), _romName) ? 1 : 0;
}
