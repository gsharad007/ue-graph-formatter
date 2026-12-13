@echo OFF

setlocal

set "DES_FILE=%~dp0GraphFormatter.uplugin"
set "BUILD_DIR=%~dp0Build"

if not exist "%BUILD_DIR%\" (
    mkdir "%BUILD_DIR%" || exit /b 1
)

@REM call :Build 5.0 %~1 %~2
call :Build 5.1 %~1 %~2
if errorlevel 1 exit /b 1
call :Build 5.2 %~1 %~2
if errorlevel 1 exit /b 1
goto RET

:Build
set "UE_PATH="
set KEY_NAME="HKEY_LOCAL_MACHINE\SOFTWARE\EpicGames\Unreal Engine\%~1"
set VALUE_NAME=InstalledDirectory
FOR /F "usebackq skip=2 tokens=2*" %%A IN (`REG QUERY %KEY_NAME% /v %VALUE_NAME% 2^>nul`) DO ( set "UE_PATH=%%B")
if not defined UE_PATH (
    @echo Unreal engine %~1 not found. Skip build for %~1...
    exit /b 0
)
if not exist "%UE_PATH%\Engine\Build\BatchFiles\RunUAT.bat" (
    @echo RunUAT.bat not found under "%UE_PATH%". Skip build for %~1...
    exit /b 0
)
@echo Unreal engine %~1 = %UE_PATH%
@echo Building plugin for Unreal engine %~1...
call "%UE_PATH%\Engine\Build\BatchFiles\RunUAT.bat" BuildPlugin -Plugin="%DES_FILE%" -Package="%BUILD_DIR%\%~1\GraphFormatter"
if errorlevel 1 (
    @echo BuildPlugin failed for Unreal engine %~1.
    exit /b 1
)
set "PACKAGE_DIR=%BUILD_DIR%\%~1\GraphFormatter"
set "MARKETPLACE_DIR=%UE_PATH%\Engine\Plugins\Marketplace"
set "INSTALL_DIR=%MARKETPLACE_DIR%\GraphFormatter"
@REM Stage under Engine\Saved: same volume as the install, so "move" is a rename,
@REM and outside every plugin root, so a leftover copy is never loaded as a duplicate plugin.
set "STAGE_ROOT=%UE_PATH%\Engine\Saved\GraphFormatterInstall"
if "%~2" == "-install" (
    call :Install "%~3"
    if errorlevel 1 exit /b 1
) else if "%~3" == "-enabled" (
    copy /y "%DES_FILE%" "%INSTALL_DIR%\GraphFormatter.uplugin" || exit /b 1
)
where 7z.exe >nul 2>nul
if errorlevel 1 (
    @echo 7z.exe not found.
    @echo skip packaging...
    exit /b 0
)
pushd "%BUILD_DIR%\%~1" || exit /b 1
7z a "%BUILD_DIR%\GraphFormatter%~1.zip" GraphFormatter\Resources\ GraphFormatter\Source\ GraphFormatter\GraphFormatter.uplugin GraphFormatter\LICENSE GraphFormatter\THIRD_PARTY_NOTICES.md
if errorlevel 1 (
    popd
    @echo Packaging failed for Unreal engine %~1.
    exit /b 1
)
popd
exit /b 0

:Install
set "STAGE_DIR=%STAGE_ROOT%\GraphFormatter"
set "BACKUP_DIR=%STAGE_ROOT%\GraphFormatter.old"
@REM WHY: a run stopped between the two moves below leaves the only copy of the old install in BACKUP_DIR.
if not exist "%INSTALL_DIR%\" if exist "%BACKUP_DIR%\" (
    if not exist "%MARKETPLACE_DIR%\" mkdir "%MARKETPLACE_DIR%"
    move "%BACKUP_DIR%" "%INSTALL_DIR%" >nul || (
        @echo Cannot restore the earlier install from "%BACKUP_DIR%". Nothing was changed.
        exit /b 1
    )
)
if exist "%STAGE_ROOT%\" rd /s /q "%STAGE_ROOT%"
if exist "%STAGE_ROOT%\" (
    @echo Cannot clear "%STAGE_ROOT%". The current install is unchanged.
    exit /b 1
)
xcopy "%PACKAGE_DIR%\*" "%STAGE_DIR%\" /s /q /e /y /f
if errorlevel 1 (
    @echo Copy to "%STAGE_DIR%" failed. The current install is unchanged.
    exit /b 1
)
if "%~1" == "-enabled" (
    copy /y "%DES_FILE%" "%STAGE_DIR%\GraphFormatter.uplugin" || exit /b 1
)
if not exist "%MARKETPLACE_DIR%\" (
    mkdir "%MARKETPLACE_DIR%" || exit /b 1
)
if exist "%INSTALL_DIR%\" (
    move "%INSTALL_DIR%" "%BACKUP_DIR%" >nul || (
        @echo Cannot move "%INSTALL_DIR%" aside. The current install is unchanged.
        exit /b 1
    )
)
move "%STAGE_DIR%" "%INSTALL_DIR%" >nul || (
    @echo Cannot move the new build into "%INSTALL_DIR%". Restoring the previous install.
    if exist "%BACKUP_DIR%\" move "%BACKUP_DIR%" "%INSTALL_DIR%" >nul
    exit /b 1
)
rd /s /q "%STAGE_ROOT%"
exit /b 0

:RET
exit /b 0
