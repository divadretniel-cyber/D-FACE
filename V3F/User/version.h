#ifndef VERSION_H
#define VERSION_H
/*
 * Firmware release version of the whole interface (V3F + V5F + RP2354 images ship together).
 * Bump this before running tools/make_release.py - it names the release files and is shown by
 * the console ('?' banner), the settings page ("@hi") and the web updater.
 */
#define AIF_VERSION "0.11.0"

#endif
