/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64plus - screenshot.c                                            *
 *   Mupen64Plus homepage: https://mupen64plus.org/                        *
 *   Copyright (C) 2008 Richard42                                          *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 *                                                                         *
 *   This program is distributed in the hope that it will be useful,       *
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of        *
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the         *
 *   GNU General Public License for more details.                          *
 *                                                                         *
 *   You should have received a copy of the GNU General Public License     *
 *   along with this program; if not, write to the                         *
 *   Free Software Foundation, Inc.,                                       *
 *   51 Franklin Street, Fifth Floor, Boston, MA 02110-1301, USA.          *
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

#ifdef USE_SDL3
#include <SDL3/SDL.h>
#else
#include <SDL.h>
#endif
#include <ctype.h>
#include <png.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>


#define M64P_CORE_PROTOTYPES 1
#include "api/callbacks.h"
#include "api/m64p_config.h"
#include "api/m64p_types.h"
#include "main/main.h"
#include "main/rom.h"
#include "main/util.h"
#include "osal/files.h"
#include "osal/preproc.h"
#include "osd/osd.h"
#include "plugin/plugin.h"
#include "main/workqueue.h"

/* A screenshot read on the emulation thread, waiting to be written as a PNG on
 * the work queue. Everything the writer needs is copied here, so it reads no
 * core state that could change meanwhile. */
struct screenshot_work {
    struct work_struct work;
    unsigned char *pixels;
    int width;
    int height;
    int frame;
    char *filename;     /* "<rom name>-###.png" */
    char *directory;    /* the ScreenshotPath setting, "" for the default */
    char *userdatapath;
};

/* Set while a screenshot is being written. */
#ifdef USE_SDL3
static SDL_AtomicInt l_ScreenshotBusy;
#define SCREENSHOT_BUSY() SDL_GetAtomicInt(&l_ScreenshotBusy)
#define SET_SCREENSHOT_BUSY(value) SDL_SetAtomicInt(&l_ScreenshotBusy, (value))
#else
static SDL_atomic_t l_ScreenshotBusy;
#define SCREENSHOT_BUSY() SDL_AtomicGet(&l_ScreenshotBusy)
#define SET_SCREENSHOT_BUSY(value) SDL_AtomicSet(&l_ScreenshotBusy, (value))
#endif

/*********************************************************************************************************
* PNG support functions for writing screenshot files
*/

static void mupen_png_error(png_structp png_write, const char *message)
{
    DebugMessage(M64MSG_ERROR, "PNG Error: %s", message);
}

static void mupen_png_warn(png_structp png_write, const char *message)
{
    DebugMessage(M64MSG_WARNING, "PNG Warning: %s", message);
}

static void user_write_data(png_structp png_write, png_bytep data, png_size_t length)
{
    FILE *fPtr = (FILE *) png_get_io_ptr(png_write);
    if (fwrite(data, 1, length, fPtr) != length)
        DebugMessage(M64MSG_ERROR, "Failed to write %zi bytes to screenshot file.", length);
}

static void user_flush_data(png_structp png_write)
{
    FILE *fPtr = (FILE *) png_get_io_ptr(png_write);
    fflush(fPtr);
}

/*********************************************************************************************************
* Other Local (static) functions
*/

static int SaveRGBBufferToFile(const char *filename, const unsigned char *buf, int width, int height, int pitch)
{
    int i;

    // allocate PNG structures
    png_structp png_write = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, mupen_png_error, mupen_png_warn);
    if (!png_write)
    {
        DebugMessage(M64MSG_ERROR, "Error creating PNG write struct.");
        return 1;
    }
    png_infop png_info = png_create_info_struct(png_write);
    if (!png_info)
    {
        png_destroy_write_struct(&png_write, (png_infopp)NULL);
        DebugMessage(M64MSG_ERROR, "Error creating PNG info struct.");
        return 2;
    }
    // Set the jumpback
    if (setjmp(png_jmpbuf(png_write)))
    {
        png_destroy_write_struct(&png_write, &png_info);
        DebugMessage(M64MSG_ERROR, "Error calling setjmp()");
        return 3;
    }
    // open the file to write
    FILE *savefile = osal_file_open(filename, "wb");
    if (savefile == NULL)
    {
        DebugMessage(M64MSG_ERROR, "Error opening '%s' to save screenshot.", filename);
        return 4;
    }
    // set function pointers in the PNG library, for write callbacks
    png_set_write_fn(png_write, (png_voidp) savefile, user_write_data, user_flush_data);
    // set the info
    png_set_IHDR(png_write, png_info, width, height, 8, PNG_COLOR_TYPE_RGB,
                 PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
    // allocate row pointers and scale each row to 24-bit color
    png_byte **row_pointers;
    row_pointers = (png_byte **) malloc(height * sizeof(png_bytep));
    for (i = 0; i < height; i++)
    {
        row_pointers[i] = (png_byte *) (buf + (height - 1 - i) * pitch);
    }
    // set the row pointers
    png_set_rows(png_write, png_info, row_pointers);
    // write the picture to disk
    png_write_png(png_write, png_info, 0, NULL);
    // free memory
    free(row_pointers);
    png_destroy_write_struct(&png_write, &png_info);
    // close file
    fclose(savefile);
    // all done
    return 0;
}

static int CurrentShotIndex;

/* The screenshot's file name, with "###" where its number goes. Called on the
 * emulation thread, while the ROM's header is the one being played. */
static char *GetScreenshotFileName(void)
{
    char ScreenshotFileName[60 + 8 + 1];
    char *pch;

    // if there are any characters in the ROM header name with the highest bit set,
    // we assume it's encoded in Shift-JIS character set, and translate it to UTF-8
    const unsigned char *pccNameChar = (unsigned char *) ROM_PARAMS.headername;
    while (*pccNameChar != 0)
    {
        if ((*pccNameChar & 0x80) == 0x80)
            break;
        pccNameChar++;
    }
    if (*pccNameChar == 0)
    {
        // generate the base name of the screenshot
        // add the ROM name and convert to lowercase
        if (ROM_PARAMS.headername[0] != 0)
        {
            strcpy(ScreenshotFileName, ROM_PARAMS.headername);
            for (pch = ScreenshotFileName; *pch != '\0'; pch++)
                *pch = tolower(*pch);
        }
        else
        {
            // fallback to using MD5 when there's no internal ROM name set
            strcpy(ScreenshotFileName, ROM_SETTINGS.MD5);
        }
    }
    else
    {
        ShiftJis2UTF8((unsigned char *) ROM_PARAMS.headername, (unsigned char *) ScreenshotFileName, sizeof(ScreenshotFileName));
    }

    // sanitize filename
    string_replace_chars(ScreenshotFileName, " :<>\"/\\|?*", '_');

    strcat(ScreenshotFileName, "-###.png");

    return strdup(ScreenshotFileName);
}

/* The first unused path for FileName in the screenshot folder. Called on the
 * work queue: it creates the folder and looks for files on disk. */
static char *GetNextScreenshotPath(const char *FileName, const char *SshotDir, const char *UserDataPath)
{
    char *ScreenshotPath;

    // add the base path to the screenshot file name
    if (SshotDir == NULL || *SshotDir == '\0')
    {
        // note the trick to avoid an allocation. we add a NUL character
        // instead of the separator, call mkdir, then add the separator
        ScreenshotPath = formatstr("%sscreenshot%c%s", UserDataPath, '\0', FileName);
        if (ScreenshotPath == NULL)
            return NULL;
        osal_mkdirp(ScreenshotPath, 0700);
        ScreenshotPath[strlen(ScreenshotPath)] = OSAL_DIR_SEPARATORS[0];
    }
    else
    {
        ScreenshotPath = combinepath(SshotDir, FileName);
        if (ScreenshotPath == NULL)
            return NULL;
    }

    // patch the number part of the name (the '###' part) until we find a free spot
    char *NumberPtr = ScreenshotPath + strlen(ScreenshotPath) - 7;
    for (; CurrentShotIndex < 1000; CurrentShotIndex++)
    {
        sprintf(NumberPtr, "%03i.png", CurrentShotIndex);
        FILE *pFile = osal_file_open(ScreenshotPath, "r");
        if (pFile == NULL)
            break;
        fclose(pFile);
    }

    if (CurrentShotIndex >= 1000)
    {
        DebugMessage(M64MSG_ERROR, "Can't save screenshot; folder already contains 1000 screenshots for this ROM");
        free(ScreenshotPath);
        return NULL;
    }
    CurrentShotIndex++;

    return ScreenshotPath;
}

static void free_screenshot_work(struct screenshot_work *shot)
{
    free(shot->pixels);
    free(shot->filename);
    free(shot->directory);
    free(shot->userdatapath);
    free(shot);
}

static void write_screenshot_work(struct work_struct *work)
{
    struct screenshot_work *shot = container_of(work, struct screenshot_work, work);
    char *path = GetNextScreenshotPath(shot->filename, shot->directory, shot->userdatapath);
    const int frame = shot->frame;
    int captured = 0;

    if (path != NULL)
    {
        // write the image to a PNG
        captured = SaveRGBBufferToFile(path, shot->pixels, shot->width, shot->height, shot->width * 3) == 0;
        free(path);
    }
    free_screenshot_work(shot);

    // free for the next one before telling anyone this one is done
    SET_SCREENSHOT_BUSY(0);
    // print message -- this allows developers to capture frames and use them in the regression test
    if (captured)
        main_message(M64MSG_INFO, OSD_BOTTOM_LEFT, "Captured screenshot for frame %i.", frame);
    StateChanged(M64CORE_SCREENSHOT_CAPTURED, captured);
}

/*********************************************************************************************************
* Global screenshot functions
*/

void ScreenshotRomOpen(void)
{
    CurrentShotIndex = 0;
}

int TakeScreenshot(int iFrameNumber)
{
    // one at a time: the next is read once this one is written
    if (SCREENSHOT_BUSY())
        return 0;

    // get the width and height
    int width = 640;
    int height = 480;
    gfx.readScreen(NULL, &width, &height, 0);

    struct screenshot_work *shot = (struct screenshot_work *) calloc(1, sizeof(*shot));
    const char *SshotDir = ConfigGetParamString(g_CoreConfig, "ScreenshotPath");
    const char *UserDataPath = ConfigGetUserDataPath();
    if (shot != NULL)
    {
        // allocate memory for the image
        shot->pixels = (unsigned char *) malloc(width * height * 3);
        shot->filename = GetScreenshotFileName();
        shot->directory = strdup(SshotDir != NULL ? SshotDir : "");
        shot->userdatapath = strdup(UserDataPath != NULL ? UserDataPath : "");
    }
    if (shot == NULL || shot->pixels == NULL || shot->filename == NULL ||
        shot->directory == NULL || shot->userdatapath == NULL)
    {
        if (shot != NULL)
            free_screenshot_work(shot);
        StateChanged(M64CORE_SCREENSHOT_CAPTURED, 0);
        return 1;
    }

    // grab the back image from OpenGL by calling the video plugin
    gfx.readScreen(shot->pixels, &width, &height, 0);
    shot->width = width;
    shot->height = height;
    shot->frame = iFrameNumber;

    // the PNG is encoded and written on the work queue
    SET_SCREENSHOT_BUSY(1);
    init_work(&shot->work, write_screenshot_work);
    queue_work(&shot->work);
    return 1;
}

