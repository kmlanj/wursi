@echo off
rem Builds overlay_demo.exe and AEWheel.aex, then installs into After Effects' Plug-ins\AEWheel.
rem   build.cmd demo  -> only the standalone overlay demo (no AE SDK needed)
setlocal
set "ROOT=%~dp0"
set "AE_PLUGINS=G:\ae\Adobe After Effects 2024\Support Files\Plug-ins"
cd /d "%ROOT%"

for /f "usebackq delims=" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath`) do set "VS=%%i"
if not defined VS (echo Visual Studio Build Tools not found. & exit /b 1)
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
if not exist obj mkdir obj

rem /MT: AE ships an older msvcp140.dll than VS 2022 builds against.
set CFLAGS=/nologo /utf-8 /O2 /MT /EHsc /std:c++17 /W3 /DUNICODE /D_UNICODE /DMSWindows /DWIN32 /D_WINDOWS
set LIBS=shell32.lib d2d1.lib dwrite.lib user32.lib gdi32.lib shcore.lib shlwapi.lib ole32.lib windowscodecs.lib uuid.lib dwmapi.lib

cl %CFLAGS% /DOVERLAY_DEMO /Foobj\ native\Overlay.cpp native\Config.cpp /Fe:overlay_demo.exe /link %LIBS% || exit /b 1
if /i "%1"=="demo" exit /b 0

rem Find the AE SDK wherever it was unzipped under sdk\.
for /r "%ROOT%sdk" %%f in (AE_GeneralPlug.h) do if exist "%%f" set "SDKH=%%~dpf"
for /r "%ROOT%sdk" %%f in (PiPLtool.exe) do if exist "%%f" set "PIPL=%%f"
if not defined SDKH (echo AE SDK not found: unzip it into %ROOT%sdk & exit /b 1)
if not defined PIPL (echo PiPLtool.exe not found under %ROOT%sdk & exit /b 1)

cl %CFLAGS% /c /I "%SDKH%." /I "%SDKH%SP" /Foobj\ native\AEWheel.cpp native\Overlay.cpp native\Config.cpp || exit /b 1
cl /nologo /I "%SDKH%." /EP /Tc native\AEWheelPiPL.r > obj\AEWheelPiPL.rr || exit /b 1
"%PIPL%" obj\AEWheelPiPL.rr obj\AEWheelPiPL.rrc || exit /b 1
cl /nologo /D "MSWindows" /EP /Tc obj\AEWheelPiPL.rrc > obj\AEWheelPiPL.rc || exit /b 1
rc /nologo /fo obj\AEWheelPiPL.res obj\AEWheelPiPL.rc || exit /b 1
link /nologo /DLL /OUT:AEWheel.aex obj\AEWheel.obj obj\Overlay.obj obj\Config.obj obj\AEWheelPiPL.res %LIBS% || exit /b 1

if not exist "%AE_PLUGINS%\AEWheel" mkdir "%AE_PLUGINS%\AEWheel"
copy /y wheel.jsx "%AE_PLUGINS%\AEWheel\" >nul
copy /y logo.png "%AE_PLUGINS%\AEWheel\" >nul
if not exist "%AE_PLUGINS%\AEWheel\wheel.ini" copy wheel.ini "%AE_PLUGINS%\AEWheel\" >nul
rem The settings panel (Window > Extensions > AE Wheel): linked, not copied, so edits show on reopen.
if not exist "%APPDATA%\Adobe\CEP\extensions\com.aewheel.settings" mklink /J "%APPDATA%\Adobe\CEP\extensions\com.aewheel.settings" "%ROOT%panel" >nul
tasklist /fi "imagename eq AfterFX.exe" | "%SystemRoot%\System32\find.exe" /i "AfterFX.exe" >nul && (
  echo Built AEWheel.aex. After Effects is running: close it and run build.cmd again to install the plugin.
  exit /b 0
)
copy /y AEWheel.aex "%AE_PLUGINS%\AEWheel\" >nul || exit /b 1
echo Installed to %AE_PLUGINS%\AEWheel - start After Effects and hold Shift+Space.
