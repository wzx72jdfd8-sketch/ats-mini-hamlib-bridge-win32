# ATS Mini Hamlib Bridge

Windows program that lets WSJT-X or MSHV control an [ATS Mini](https://github.com/esp32-si4732/ats-mini) over Hamlib NET rigctl. The program talks Ad hoc USB serial to the radio. M Benton.

```
WSJT-X / MSHV  --TCP 127.0.0.1:4532-->  atsmini-bridge  --USB-->  ATS Mini
```

PTT is accepted and not keyed. The ATS Mini is a receiver. The two executables behave the same: pick the one that matches Windows, not the radio. Do not run both at once; they both listen on port 4532. No installer is required.

## Downloads

Version 1 (7 October 2026):

- **64-bit Windows 11 or 10:** [atsmini-bridge-1.exe](https://github.com/wzx72jdfd8-sketch/atsmini-bridge/releases/download/v1/atsmini-bridge-1.exe)
- **32-bit Windows:** [atsmini-bridge-1-win32.exe](https://github.com/wzx72jdfd8-sketch/atsmini-bridge/releases/download/v1/atsmini-bridge-1-win32.exe)
- **User guide (PDF):** [ATS-Mini-WSJT-X-Proxy-1-User-Guide.pdf](https://github.com/wzx72jdfd8-sketch/atsmini-bridge/releases/download/v1/ATS-Mini-WSJT-X-Proxy-1-User-Guide.pdf)

Those files live on the existing [atsmini-bridge](https://github.com/wzx72jdfd8-sketch/atsmini-bridge) downloads repo. A markdown copy of the user guide is in [docs/USER_GUIDE.md](docs/USER_GUIDE.md).

## Radio firmware

Use official ATS Mini firmware **2.34 or newer**. Version 2.34 added Settings → USB Port → Ad hoc, which this program needs. On the radio, set USB Port to Ad hoc, band ALL, mode USB.

- Releases: https://github.com/esp32-si4732/ats-mini/releases
- Flash instructions: https://esp32-si4732.github.io/ats-mini/flash.html
- Manual: https://esp32-si4732.github.io/ats-mini/manual.html

On 2.39 or newer, Settings → Update FW can install a later build over Wi-Fi. After flashing, set USB Port to Ad hoc and leave it there. The program cannot see the tuning knob if USB Port is Off.

## Use with WSJT-X

1. Connect the ATS Mini by USB and set USB Port to Ad hoc.
2. Run `atsmini-bridge-1.exe` (or the 32-bit build). It starts at once, opens the serial port at 115200, and listens on `127.0.0.1:4532`.
3. In WSJT-X: Settings → Radio. Rig: **Hamlib NET rigctl**. Network Server: `127.0.0.1:4532`. PTT Method: **VOX**, or None if you do not transmit. Mode: **USB**. Split: None, unless you use Fox/Hound.
4. Press Test CAT. The status list should show the frequency.

## Use with MSHV

1. Start the bridge as above.
2. In MSHV: Interface Control → Network. Host `127.0.0.1`, port `4532`, Hamlib NET rigctl.
3. Connect once. A later Settings → Restart in this program reopens the radio only. The Hamlib socket stays open, so MSHV does not have to connect again.
4. Changing the listen address or TCP port does close Hamlib. Connect MSHV again after that.

Settings (COM port, listen address, TCP port and theme) are saved under `%APPDATA%\ATSMiniBridge\settings.ini` as soon as you change them.

## Build from source (Visual Studio 2022)

No Qt, MFC, or NuGet packages. The program links `ws2_32`, `setupapi`, `comctl32` and `dwmapi`.

1. Install Visual Studio 2022 with the Desktop development with C++ workload (MSVC v143 and the Windows 10/11 SDK).
2. Clone this repository.
3. From the repo root, restore the window icon used by the resource script:

       python restore-icon.py

   This writes `atsmini.ico` from `atsmini.ico.b64`.
4. Open `atsmini-bridge.sln` and build **Release | x64** or **Release | Win32**.

   From a Developer Command Prompt:

       msbuild atsmini-bridge.vcxproj /p:Configuration=Release /p:Platform=x64
       msbuild atsmini-bridge.vcxproj /p:Configuration=Release /p:Platform=Win32 /p:TargetName=atsmini-bridge-1-win32

The 64-bit program is written to `bin\x64\Release\atsmini-bridge-1.exe`. The 32-bit program is written to `bin\Win32\Release\atsmini-bridge-1-win32.exe`.

GitHub Actions on `windows-latest` builds both of those same targets.

## Other versions

This repository is the Visual Studio C++ Win32 GUI. Two earlier ports are not included here:

- Command-line C port: [ats-mini-hamlib-bridge-c](https://github.com/wzx72jdfd8-sketch/ats-mini-hamlib-bridge-c)
- Original Python GUI: [ats-mini-hamlib-bridge](https://github.com/wzx72jdfd8-sketch/ats-mini-hamlib-bridge)

## Licence

MIT. See [LICENSE](LICENSE).
