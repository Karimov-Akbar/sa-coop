@echo off
chcp 65001 >nul
rem SA:COOP: installs the ASI loader when the game has none. Run it from the game folder.
cd /d "%~dp0"
rem the game's own files, not its exe: some builds name it otherwise (gta-sa.exe), issue #54
if not exist models\gta3.img (
    echo Здесь нет файлов игры. Распакуйте архив SA-COOP прямо в папку игры и запустите install.bat оттуда.
    echo The game's files are not here. Unpack the SA-COOP archive into the game folder and run install.bat from there.
    pause
    exit /b 1
)
if not exist coop.asi (
    echo Не хватает coop.asi. Распакуйте архив SA-COOP в папку игры целиком.
    echo coop.asi is missing. Unpack the whole SA-COOP archive into the game folder.
    pause
    exit /b 1
)
rem The game's own vorbisFile.dll has its name inside in lower case ("vorbisfile.dll"), an ASI loader in its place has not.
rem Ultimate ASI Loader (Widescreen Fix brings it as vorbisFile.dll) needs no vorbisHooked.dll: install.bat took it for the
rem game's library and renamed it, and under that name it closed the game ("This library isn't supported", 28.10).
if exist vorbisHooked.dll (
    findstr /m /c:"vorbisfile.dll" vorbisHooked.dll >nul
    if errorlevel 1 (
        findstr /m /c:"vorbisHooked" vorbisFile.dll >nul
        if not errorlevel 1 goto restore
    )
    echo Загрузчик ASI уже установлен. Ничего менять не нужно.
    echo Можно запускать игру.
    echo The ASI loader is already installed. There is nothing to change. You can start the game.
    pause
    exit /b 0
)
if not exist vorbisFile.dll (
    echo В папке игры нет vorbisFile.dll. Похоже, это не GTA San Andreas 1.0.
    echo There is no vorbisFile.dll in the game folder. This does not look like GTA San Andreas 1.0.
    pause
    exit /b 1
)
findstr /m /c:"vorbisfile.dll" vorbisFile.dll >nul
if errorlevel 1 (
    echo В игре уже стоит загрузчик ASI: vorbisFile.dll не оригинальный, например из Widescreen Fix.
    echo Он сам загрузит SA:COOP, ничего менять не нужно. Можно запускать игру.
    echo The game already has an ASI loader: its vorbisFile.dll is another one, for example from Widescreen Fix.
    echo It loads SA:COOP by itself, there is nothing to change. You can start the game.
    pause
    exit /b 0
)
ren vorbisFile.dll vorbisHooked.dll
copy /y "coop\loader\vorbisFile.dll" vorbisFile.dll >nul
if errorlevel 1 (
    ren vorbisHooked.dll vorbisFile.dll
    echo Не получилось скопировать загрузчик. Если игра лежит в Program Files, запустите install.bat от имени администратора.
    echo Could not copy the loader. If the game is in Program Files, run install.bat as administrator.
    pause
    exit /b 1
)
echo Загрузчик ASI установлен. Оригинальный vorbisFile.dll сохранён как vorbisHooked.dll.
echo Можно запускать игру.
echo The ASI loader is installed. The original vorbisFile.dll is kept as vorbisHooked.dll. You can start the game.
pause
exit /b 0

:restore
rem vorbisHooked.dll is another loader the old install.bat renamed, and vorbisFile.dll is ours: that one comes back
del vorbisFile.dll
if exist vorbisFile.dll (
    echo Не получилось убрать загрузчик SA-COOP. Закройте игру и запустите install.bat ещё раз. Если игра лежит
    echo в Program Files, запустите install.bat от имени администратора.
    echo Could not remove the loader of SA-COOP. Close the game and run install.bat again. If the game is in
    echo Program Files, run install.bat as administrator.
    pause
    exit /b 1
)
ren vorbisHooked.dll vorbisFile.dll
if not exist vorbisFile.dll (
    echo Не получилось переименовать vorbisHooked.dll в vorbisFile.dll. Переименуйте его вручную.
    echo Could not rename vorbisHooked.dll to vorbisFile.dll. Rename it by hand.
    pause
    exit /b 1
)
echo Ваш загрузчик ASI ^(например, из Widescreen Fix^) возвращён на место: прежний install.bat переименовал его
echo в vorbisHooked.dll, и игра закрывалась с ошибкой «This library isn't supported». Он сам загрузит SA:COOP.
echo Можно запускать игру.
echo Your ASI loader is back in place: an older install.bat had renamed it to vorbisHooked.dll, and the game closed
echo with the error "This library isn't supported". It loads SA:COOP by itself. You can start the game.
pause
