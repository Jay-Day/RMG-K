#ifndef GLIDENUII_H
#define GLIDENUII_H

#include "../osal/osal_export.h"

struct Config;

#if defined(__cplusplus)
extern "C" {
#endif

// RMG-K: these work on the settings they are given (see Config_GLideNUI.cpp)
EXPORT bool CALL RunConfig(Config & config, void* parent, const wchar_t * _strFileName, const wchar_t * _strSharedFileName, const char * _romName, unsigned int _maxMSAALevel, unsigned int _maxAnisotropy);
EXPORT int CALL RunAbout(const wchar_t * _strFileName);
EXPORT void CALL LoadConfig(Config & config, const wchar_t * _strFileName, const wchar_t * _strSharedFileName);
EXPORT void CALL LoadCustomRomSettings(Config & config, const wchar_t * _strFileName, const wchar_t * _strSharedFileName, const char * _romName);
EXPORT int CALL RmgkIniStoreGate(const wchar_t * _strSharedFileName, const char * _romName);
EXPORT int CALL RmgkIniByteCompareLite(const wchar_t * _strSharedFileName, const char * _romName);

#if defined(__cplusplus)
}
#endif

#endif // GLIDENUII_H
