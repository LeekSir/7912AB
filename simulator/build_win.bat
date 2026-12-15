@echo off
setlocal
set DIR=%~dp0
cmake -S "%DIR%" -B "%DIR%build"
if errorlevel 1 exit /b 1
cmake --build "%DIR%build" --config Release
if errorlevel 1 exit /b 1
echo.
if exist "%DIR%build\Release\ai_speaker_sim.exe" (
    echo Build OK: %DIR%build\Release\ai_speaker_sim.exe
) else (
    echo Build OK: %DIR%build\ai_speaker_sim.exe
)
endlocal
