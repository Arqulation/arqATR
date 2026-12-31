# What the standalone app (Arqulators' app/) is for this core: its names, Android package, look and the
# games it opens. CMake writes them into app-info.h for the C code.
set(APP_ID arq_atr)
set(APP_NAME arqATR)
set(APP_WORDMARK ARQATR)
set(APP_ACCENT Yellow)
set(APP_JAVA_PACKAGE org.arq_atr.app)
set(APP_JAVA_CLASS Arq_atr)
# Its version, and how it's built: the CMake option that turns it on, and its target.
set(APP_VERSION 1.5)
set(APP_BUILD_OPTION ARQ_ATR_APP)
set(APP_BUILD_TARGET arq_atr-app)
# For the desktop: what it is, and the files it opens.
set(APP_COMMENT "Atari 2600, 5200, 7800, Lynx and 8-bit computer emulator")
set(APP_MIME application/x-atari-2600-rom application/x-atari-7800-rom application/x-atari-lynx-rom application/zip)
# The console's screen: the window is a multiple of it before a game says its own.
set(APP_WINDOW 320 240)
# The game list's files (archives too), and what's looked for inside an archive.
set(APP_EXTENSIONS a26 bin a52 a78 lnx lyx o bll atr atx scp xfd car rom xex cas m3u zip 7z)
set(APP_ARCHIVED a26 bin a52 a78 lnx lyx o bll atr atx scp xfd car rom xex cas)
# The systems: each one's key (its folder setting is <key>_folder), name, and the folder names it's
# found by in the Games folder (its key and these, any case). The keys are ROCKNIX's and ES-DE's folders.
set(APP_SYSTEMS atari2600 atari5200 atari7800 atarilynx atari800)
set(APP_SYSTEM_atari2600 "Atari 2600" a2600 2600 "atari 2600" vcs)
set(APP_SYSTEM_atari5200 "Atari 5200" a5200 5200 "atari 5200")
set(APP_SYSTEM_atari7800 "Atari 7800" a7800 7800 "atari 7800")
set(APP_SYSTEM_atarilynx "Atari Lynx" lynx "atari lynx")
set(APP_SYSTEM_atari800 "Atari 8-bit" atari8bit atarixl atarixe xegs "atari 8-bit" "atari 800" "atari xe")
# The keyboard's default keys, as SDL names them (NONE for none), in libretro's order: B, Y, Select,
# Start, Up, Down, Left, Right, A, X, L, R, L2, R2, L3, R3. APP_BUTTON_NAMES names them in the menus,
# and APP_BUTTON_ORDER lists them by libretro's numbers. What each does differs by console (Fire is
# a 5200's bottom fire and a 7800's left button; L and R the difficulty switches, or a 5200's 1 and 2).
set(APP_KEYS Z A BACKSPACE RETURN UP DOWN LEFT RIGHT X S Q W 1 2 NONE 4)
set(APP_BUTTON_NAMES Fire Y Select Start "D-Pad Up" "D-Pad Down" "D-Pad Left" "D-Pad Right" "Second Fire" X L R L2 R2 L3 R3)
# Fire, Second Fire, Select, Start, the D-pad, then X, Y, L, R, L2, R2, L3 and R3.
set(APP_BUTTON_ORDER 0 8 2 3 4 5 6 7 9 1 10 11 12 13 14 15)
# Help texts that name the console's buttons and what the app draws over its picture.
set(APP_HELP_SWAP "Off: Fire is the bottom button and Second Fire the right one. On: they swap, and X and Y.")
