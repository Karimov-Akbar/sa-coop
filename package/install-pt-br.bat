@echo off
chcp 65001 >nul
rem SA:COOP: installs the ASI loader when the game has none. Run it from the game folder.
cd /d "%~dp0"
rem the game's own files, not its exe: some builds name it otherwise (gta-sa.exe), issue #54
if not exist models\gta3.img (
    echo Os arquivos do jogo não foram encontrados. Extraia o SA-COOP diretamente na pasta do jogo e execute este instalador novamente.
    pause
    exit /b 1
)
if not exist coop.asi (
    echo O arquivo coop.asi está ausente. Extraia o pacote completo do SA-COOP.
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
    echo O ASI Loader já está instalado. Nenhuma alteração necessária.
    echo Você já pode iniciar o jogo.
    pause
    exit /b 0
)
if not exist vorbisFile.dll (
    echo O arquivo vorbisFile.dll não foi encontrado. Verifique se o jogo é GTA San Andreas 1.0.
    pause
    exit /b 1
)
findstr /m /c:"vorbisfile.dll" vorbisFile.dll >nul
if errorlevel 1 (
    echo O jogo já possui um ASI Loader, como o incluído no Widescreen Fix.
    echo Ele carregará o SA-COOP automaticamente. Você já pode iniciar o jogo.
    pause
    exit /b 0
)
ren vorbisFile.dll vorbisHooked.dll
copy /y "coop\loader\vorbisFile.dll" vorbisFile.dll >nul
if errorlevel 1 (
    ren vorbisHooked.dll vorbisFile.dll
    echo Não foi possível copiar o ASI Loader. Se o jogo estiver em Program Files, execute o instalador como administrador.
    pause
    exit /b 1
)
echo ASI Loader instalado. O vorbisFile.dll original foi preservado como vorbisHooked.dll.
echo Você já pode iniciar o jogo.
pause
exit /b 0

:restore
rem vorbisHooked.dll is another loader the old install.bat renamed, and vorbisFile.dll is ours: that one comes back
del vorbisFile.dll
if exist vorbisFile.dll (
    echo Não foi possível remover o ASI Loader do SA-COOP. Feche o jogo e execute novamente o instalador.
    echo Se o jogo estiver em Program Files, execute o instalador como administrador.
    pause
    exit /b 1
)
ren vorbisHooked.dll vorbisFile.dll
if not exist vorbisFile.dll (
    echo Não foi possível renomear vorbisHooked.dll para vorbisFile.dll. Renomeie o arquivo manualmente.
    pause
    exit /b 1
)
echo Seu ASI Loader anterior foi restaurado. O instalador antigo havia renomeado esse arquivo
echo para vorbisHooked.dll, causando um erro de compatibilidade. Ele carregará o SA-COOP normalmente.
echo Você já pode iniciar o jogo.
pause
