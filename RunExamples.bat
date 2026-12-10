@echo off
setlocal DisableDelayedExpansion
set "PYLAUNCHER_ALLOW_INSTALL="
set "PYTHON_MANAGER_AUTOMATIC_INSTALL=0"

for /f "delims=" %%P in ('where.exe py.exe 2^>nul') do (
    if /i not "%%~dpP"=="%LOCALAPPDATA%\Microsoft\WindowsApps\" (
        "%%P" -3 -c "import sys; sys.exit(0 if sys.version_info >= (3, 10) else 1)" >nul 2>&1
        if not errorlevel 1 (
            set "PARITY_LAUNCHER_PYTHON=%%P"
            goto run_py
        )
    )
)
for /f "delims=" %%P in ('where.exe python.exe 2^>nul') do (
    if /i not "%%~dpP"=="%LOCALAPPDATA%\Microsoft\WindowsApps\" (
        "%%P" -c "import sys; sys.exit(0 if sys.version_info >= (3, 10) else 1)" >nul 2>&1
        if not errorlevel 1 (
            set "PARITY_LAUNCHER_PYTHON=%%P"
            goto run_python
        )
    )
)
>&2 echo Parity requires an installed Python 3.10 or later. Put python.exe or py.exe on PATH.
set "PARITY_LAUNCHER_STATUS=1"
goto finish

:run_py
"%PARITY_LAUNCHER_PYTHON%" -3 -B "%~dp0tools/examples/run_examples.py" %*
set "PARITY_LAUNCHER_STATUS=%errorlevel%"
goto finish

:run_python
"%PARITY_LAUNCHER_PYTHON%" -B "%~dp0tools/examples/run_examples.py" %*
set "PARITY_LAUNCHER_STATUS=%errorlevel%"

:finish
if "%~1"=="" if not "%PARITY_LAUNCHER_STATUS%"=="0" (
    >&2 echo Parity example launcher exited with code %PARITY_LAUNCHER_STATUS%.
    pause
)
exit /b %PARITY_LAUNCHER_STATUS%
