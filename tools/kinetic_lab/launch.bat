@echo off
setlocal
cd /d "%~dp0"
where py >nul 2>nul
if errorlevel 1 (
  python server.py --open %*
) else (
  py -3 server.py --open %*
)
if errorlevel 1 (
  echo.
  echo Kinetic Lab could not start. Check Python 3.10+ and the compiled kinetic_probe.
  echo Build from source with: python -m platformio run -e kinetic_probe
  pause
)
