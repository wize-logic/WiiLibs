@echo off
rem xbox_stage.bat <game.iso | game.xbe> [options]: xbox_stage.sh run in WSL (WiiLibs' xbox/tools), for Windows:
rem the game recompiled for the Wii and staged as <the game's folder>\<name>_sd, whose contents go onto the SD card's
rem root (apps\<name>\ and xbox\<name>\). Drop an .iso or an .xbe on this file, or run it from a command prompt.
rem Options are xbox_stage.sh's (xbox_stage.bat --help): --name NAME, --out DIR, --translation (experimental: the
rem Direct3D 8 replacement is the default route), --clean, -j N. Windows paths are fine.
rem The shell script is found next to this file (in the WiiLibs checkout), else at %WIILIBS_WSL%\xbox\tools (a WSL
rem path). WL_STAGE_NOPAUSE=1: no pause at the end.
setlocal
if "%~1"=="" (
    echo usage: xbox_stage.bat game.iso^|game.xbe [--name NAME] [--out DIR] [--translation] [--clean] [-j N]
    goto end
)
set "WL_SH="
if exist "%~dp0xbox_stage.sh" (
    for /f "usebackq delims=" %%P in (`wsl.exe -e wslpath -a "%~dp0xbox_stage.sh"`) do set "WL_SH=%%P"
)
if not defined WL_SH if defined WIILIBS_WSL set "WL_SH=%WIILIBS_WSL%/xbox/tools/xbox_stage.sh"
if not defined WL_SH (
    echo xbox_stage.bat: set WIILIBS_WSL to the repository's path inside WSL
    set "RC=1"
    goto end
)
wsl.exe -e bash -l "%WL_SH%" %*
set "RC=%ERRORLEVEL%"
if not "%RC%"=="0" echo xbox_stage.bat: the staging failed (exit %RC%)
:end
if not defined WL_STAGE_NOPAUSE pause
exit /b %RC%
