# Changelog

All dates below are in Europe/London. Entries are taken from the Visual Studio source history (5–7 October 2026) and the version 1 download packaging on 7 October 2026. Nothing later has been added.

## Version 1 — 7 October 2026

Windows 64-bit and 32-bit executables, with the window title **ATS Mini WSJT-X Proxy 1 M Benton**.

Published downloads and docs (same day):

- 32-bit and 64-bit executables documented and uploaded
- User guide PDF added beside the executable
- Required ATS Mini firmware (2.34 or newer, USB Port = Ad hoc) documented

Source history, newest first:

### 7 October 2026

- Also build a separate Win32 executable
- Build the project file directly for the public executable
- Add a workflow that builds the Windows executable
- Name the build version 1 and credit M Benton on the title bar
- Add a radio icon for the window and executable
- Scroll the status list so the latest line stays visible
- Keep MSHV connected across a menu restart
- Do not drop MSHV when the radio restarts
- Restore the Hamlib listen socket variable
- Keep the Hamlib socket open across radio restarts
- Timestamp every status line
- Use an ASCII hyphen in the no-radio-log status line
- Confirm theme is saved when it changes
- Remove the menu-bar Dark mode item
- Keep theme choices only under Settings
- Declare applyTheme before the dialog uses it
- Put Dark mode on the menu bar
- Follow the Windows theme and add a dark mode menu
- Set the window title as Unicode so the caption is not garbage
- Autosave COM port, listen address and TCP port on change
- Add settings menu for COM port, listen address and TCP port
- Auto-detect COM port, start immediately, show status log

### 5 October 2026

- Follow encoder tunes from the monitor log and select band ALL / USB on start
- Visual Studio C++ Win32 GUI for the ATS Mini Hamlib bridge
