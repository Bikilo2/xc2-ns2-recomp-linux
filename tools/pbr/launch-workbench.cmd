@echo off
setlocal EnableDelayedExpansion
set "HERE=%~dp0"
for %%I in ("%HERE%..\..") do set "REPO=%%~fI"
cd /d "%REPO%"

set "PY="
call :try_py "%XC2_PYTHON%"
if not defined PY call :try_py "python"
if not defined PY call :try_py "py"
if not defined PY call :try_py "%REPO%\tools\python\python.exe"
if not defined PY call :try_py "%REPO%\xc2\build\release\tools\python\python.exe"

if not defined PY (
    echo [ERROR] Could not find a Python with Pillow ^(PIL^) and numpy installed.
    echo         Please install them with:  pip install pillow numpy
    echo         Or set XC2_PYTHON to your Python executable path.
    echo.
    pause
    exit /b 1
)

echo Using Python: %PY%
echo Starting XC2 PBR Live Workbench ^(http://127.0.0.1:17654^)...
echo ^(Note: Administrator privileges are NOT required; normal double-click is recommended.^)
echo.
"%PY%" "%HERE%workbench_server.py" %*
set "RC=%ERRORLEVEL%"
if not "%RC%"=="0" (
    echo.
    echo [ERROR] Workbench exited with code %RC%.
    pause
)
endlocal
exit /b %RC%

:try_py
if "%~1"=="" exit /b 0
set "CAND=%~1"
if /I not "%CAND%"=="python" if /I not "%CAND%"=="py" (
    if not exist "%CAND%" exit /b 0
)
"%CAND%" -c "import PIL, numpy" >nul 2>&1
if "%ERRORLEVEL%"=="0" set "PY=%CAND%"
exit /b 0
