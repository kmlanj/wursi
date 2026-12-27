@echo off
rem Builds overlay_demo.exe and Wursi.aex, then installs into After Effects' Plug-ins\Wursi.
rem   build.cmd demo  -> only the standalone overlay demo (no AE SDK needed)
rem Installs into the newest After Effects under Program Files; set AE_PLUGINS to its Plug-ins folder if yours is elsewhere.
setlocal
set "ROOT=%~dp0"
if not defined AE_PLUGINS for /d %%d in ("%ProgramFiles%\Adobe\Adobe After Effects *") do set "AE_PLUGINS=%%d\Support Files\Plug-ins"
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

cl %CFLAGS% /c /I "%SDKH%." /I "%SDKH%SP" /Foobj\ native\Wursi.cpp native\Overlay.cpp native\Config.cpp || exit /b 1
cl /nologo /I "%SDKH%." /EP /Tc native\WursiPiPL.r > obj\WursiPiPL.rr || exit /b 1
"%PIPL%" obj\WursiPiPL.rr obj\WursiPiPL.rrc || exit /b 1
cl /nologo /D "MSWindows" /EP /Tc obj\WursiPiPL.rrc > obj\WursiPiPL.rc || exit /b 1
rc /nologo /fo obj\WursiPiPL.res obj\WursiPiPL.rc || exit /b 1
link /nologo /DLL /OUT:Wursi.aex obj\Wursi.obj obj\Overlay.obj obj\Config.obj obj\WursiPiPL.res %LIBS% || exit /b 1

if not exist "%AE_PLUGINS%\..\AfterFX.exe" (
  echo Built Wursi.aex, not installed: After Effects not found. Set AE_PLUGINS to its "Support Files\Plug-ins" folder.
  exit /b 1
)
if not exist "%AE_PLUGINS%\Wursi" mkdir "%AE_PLUGINS%\Wursi"
copy /y wursi.jsx "%AE_PLUGINS%\Wursi\" >nul
copy /y logo.png "%AE_PLUGINS%\Wursi\" >nul
if not exist "%AE_PLUGINS%\Wursi\wursi.ini" copy wursi.ini "%AE_PLUGINS%\Wursi\" >nul
rem The settings panel (Window > Extensions > Wursi): linked, not copied, so edits show on reopen.
rem Look through the link: one left dangling by a moved repo still "exists". rmdir only drops a link or an empty folder.
set "EXT=%APPDATA%\Adobe\CEP\extensions\com.wursi.settings"
if not exist "%EXT%\index.html" (
  if exist "%EXT%" rmdir "%EXT%"
  mklink /J "%EXT%" "%ROOT%panel" >nul
)
tasklist /fi "imagename eq AfterFX.exe" | "%SystemRoot%\System32\find.exe" /i "AfterFX.exe" >nul && (
  echo Built Wursi.aex. After Effects is running: close it and run build.cmd again to install the plugin.
  exit /b 0
)
copy /y Wursi.aex "%AE_PLUGINS%\Wursi\" >nul || exit /b 1
echo Installed to %AE_PLUGINS%\Wursi - start After Effects and hold Shift+Space.
