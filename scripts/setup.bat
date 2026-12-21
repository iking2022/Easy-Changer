@echo off
setlocal EnableExtensions DisableDelayedExpansion
chcp 65001 >nul

set "BOOT_EXE=%~dp0skinmod_boot.exe"

if not exist "%BOOT_EXE%" (
    echo [ERROR] skinmod_boot.exe not found next to setup.bat:
    echo         "%BOOT_EXE%"
    echo.
    pause
    exit /b 1
)

echo "%BOOT_EXE%" %%command%%|clip

echo ============================================================================
echo   easychanger - Steam Launch Options Setup
echo ============================================================================
echo.
echo [EN] Launch option copied to your clipboard:
echo      "%BOOT_EXE%" %%command%%
echo.
echo   1. Open Steam -^> Library -^> Right-click Deadlock -^> Properties.
echo   2. Under General -^> Launch Options, paste (Ctrl+V) the copied line.
echo   3. Close Properties and launch Deadlock via Steam Play.
echo      (To disable/uninstall the mod later, just clear Launch Options.)
echo.
echo ----------------------------------------------------------------------------
echo.
echo [RU] Строка параметров запуска скопирована в буфер обмена:
echo      "%BOOT_EXE%" %%command%%
echo.
echo   1. Откройте Steam -^> Библиотека -^> ПКМ по Deadlock -^> Свойства.
echo   2. В разделе «Общие» -^> «Параметры запуска» вставьте строку (Ctrl+V).
echo   3. Закройте окно и запускайте Deadlock как обычно через кнопку «Играть».
echo      (Чтобы отключить мод, просто очистите поле параметров запуска.)
echo.
echo ============================================================================
echo.
if /i not "%~1"=="--no-pause" pause
