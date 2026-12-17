@echo off
rem Double-click: pick a PS2 or Xbox save and import it (import_ps2_save.py).
rem RecompLauncher's setup: import_save.cmd --setup "<saves folder>" ["<save>"]
setlocal
chcp 65001 >nul
set "PY="
py -3 -c "import sys" >nul 2>nul && set "PY=py -3"
if not defined PY python -c "import sys; sys.exit(sys.version_info[0] != 3)" >nul 2>nul && set "PY=python"

if /i not "%~1"=="--setup" goto window
rem Where the launcher keeps the saves, for the window later.
> "%~dp0saves_dir.txt" echo %~2
if "%~3"=="" exit /b 0
if not defined PY (
    echo wrong-input save Importing a save needs Python 3, from https://www.python.org/downloads/ - set up without it for now
    exit /b 1
)
echo progress 0.5 Importing your save
%PY% "%~dp0import_ps2_save.py" "%~3" --saves "%~2"
if errorlevel 1 (
    echo wrong-input save That save could not be imported
    exit /b 1
)
exit /b 0

:window
if not defined PY (
    echo Importing a save needs Python 3: install it from https://www.python.org/downloads/
    echo and run this again.
    pause
    exit /b 1
)
%PY% "%~dp0import_ps2_save.py" %*
if errorlevel 1 pause
