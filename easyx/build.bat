@echo off
setlocal
cd /d "%~dp0"

where cl >nul 2>nul
if errorlevel 1 (
    echo Open the x64 Native Tools Command Prompt for Visual Studio and try again.
    exit /b 1
)

rem EasyX is installed under VC\Auxiliary\VS
set "EASYX_INC=%VCToolsInstallDir%..\..\..\Auxiliary\VS\include"
set "EASYX_LIB=%VCToolsInstallDir%..\..\..\Auxiliary\VS\lib\x64"

if not exist "%EASYX_INC%\easyx.h" (
    echo [build] EasyX not found: %EASYX_INC%
    echo [build] Install EasyX for Visual Studio first.
    exit /b 1
)

echo [build] day02-sprite
cl /nologo /EHsc /utf-8 /std:c++17 /MT /O2 /DUNICODE /D_UNICODE /I"%EASYX_INC%" day02-sprite\src\main.cpp /Fe:day02-sprite\Day2Sprite.exe /link /SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup /LIBPATH:"%EASYX_LIB%" EasyXw.lib user32.lib gdi32.lib winmm.lib msimg32.lib shell32.lib
if errorlevel 1 exit /b 1

echo [build] day05-06 chat
cl /nologo /EHsc /utf-8 /std:c++17 /MT /O2 /DUNICODE /D_UNICODE /I"%EASYX_INC%" /Iday05-06\src /Iday05-06\src\thirdparty day05-06\src\gui_main.cpp day05-06\src\llm_client.cpp day05-06\src\thirdparty\cJSON.c /Fe:day05-06\Day56GUI.exe /link /SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup /LIBPATH:"%EASYX_LIB%" EasyXw.lib winhttp.lib gdi32.lib user32.lib winmm.lib msimg32.lib shell32.lib comctl32.lib
exit /b %errorlevel%
