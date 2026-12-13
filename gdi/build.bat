@echo off
setlocal
cd /d "%~dp0"

where cl >nul 2>nul
if errorlevel 1 (
    echo Open the x64 Native Tools Command Prompt for Visual Studio and try again.
    exit /b 1
)

echo [build] day02-sprite
cl /nologo /TC /std:c11 /utf-8 /MT /O2 /DUNICODE /D_UNICODE day02-sprite\src\main.c /Fe:day02-sprite\Day2Sprite.exe /link /SUBSYSTEM:WINDOWS /ENTRY:wWinMainCRTStartup user32.lib gdi32.lib shell32.lib
if errorlevel 1 exit /b 1

echo [build] day05-06 chat
cl /nologo /TC /std:c11 /utf-8 /MT /O2 /DUNICODE /D_UNICODE /Iday05-06\src /Iday05-06\src\thirdparty day05-06\src\chat_main.c day05-06\src\llm_client.c day05-06\src\thirdparty\cJSON.c /Fe:day05-06\Day56GUI.exe /link /SUBSYSTEM:WINDOWS /ENTRY:wWinMainCRTStartup user32.lib gdi32.lib winhttp.lib comctl32.lib
exit /b %errorlevel%
