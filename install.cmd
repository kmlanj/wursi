@echo off
rem Installs Wursi from the release zip:
rem   install.cmd                      -> the newest After Effects under Program Files\Adobe
rem   install.cmd "D:\Adobe After Effects 2024"   -> that one
rem Close After Effects first. Program Files needs an administrator prompt (right-click > Run as administrator).
setlocal
set "HERE=%~dp0"
if not exist "%HERE%Wursi\Wursi.aex" (
  echo Wursi\Wursi.aex is missing. This installer runs from the unzipped release, not the source code:
  echo https://github.com/kmlanj/wursi/releases/latest
  exit /b 1
)
set "AE=%~1"
if not defined AE for /d %%d in ("%ProgramFiles%\Adobe\Adobe After Effects *") do set "AE=%%d"
if not exist "%AE%\Support Files\AfterFX.exe" (
  echo After Effects not found. Run: install.cmd "path\to\Adobe After Effects 2024"
  exit /b 1
)
tasklist /fi "imagename eq AfterFX.exe" | "%SystemRoot%\System32\find.exe" /i "AfterFX.exe" >nul && (
  echo Close After Effects first, then run install.cmd again.
  exit /b 1
)
set "DEST=%AE%\Support Files\Plug-ins\Wursi"
if not exist "%DEST%" mkdir "%DEST%" || (echo Can't write to %DEST%: run as administrator. & exit /b 1)
copy /y "%HERE%Wursi\Wursi.aex" "%DEST%\" >nul || (echo Can't write to %DEST%: run as administrator. & exit /b 1)
copy /y "%HERE%Wursi\wursi.jsx" "%DEST%\" >nul
copy /y "%HERE%Wursi\logo.png" "%DEST%\" >nul
rem Keep your own settings on an update.
if not exist "%DEST%\wursi.ini" copy "%HERE%Wursi\wursi.ini" "%DEST%\" >nul

rem The settings panel (Window > Extensions > Wursi) goes in the all-users folder: the administrator prompt may have run this
rem as another account. Without administrator rights it goes in this account's folder.
set "EXT=Adobe\CEP\extensions\com.wursi.settings"
xcopy /e /i /y /q "%HERE%com.wursi.settings" "%CommonProgramFiles(x86)%\%EXT%" >nul 2>nul || xcopy /e /i /y /q "%HERE%com.wursi.settings" "%APPDATA%\%EXT%" >nul || (echo Can't install the settings panel. & exit /b 1)
rem It isn't signed, so CEP's debug mode lets it load. That is per account: set it for everyone signed in (local, domain, Entra).
for /f %%u in ('reg query HKU ^| "%SystemRoot%\System32\findstr.exe" /r /e "S-1-5-21-[0-9-]* S-1-12-1-[0-9-]*"') do (
  for %%v in (11 12 13) do reg add "%%u\Software\Adobe\CSXS.%%v" /v PlayerDebugMode /t REG_SZ /d 1 /f >nul 2>nul
)

echo Installed into %AE%.
echo Start After Effects, hold Shift+Space over the comp. Settings: Window ^> Extensions ^> Wursi.
