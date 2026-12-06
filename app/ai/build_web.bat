@echo off
setlocal
cd /d "%~dp0"
where cl >nul 2>nul
if errorlevel 1 (
    echo Open the x64 Native Tools Command Prompt for Visual Studio and try again.
    exit /b 1
)
cl /nologo /utf-8 /std:c11 /W4 /DCJSON_HIDE_SYMBOLS deepseek_web.c deepseek_client.c cJSON.c /Fe:deepseek_web.exe winhttp.lib
exit /b %errorlevel%
