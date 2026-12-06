@echo off
setlocal
cd /d "%~dp0"

where cl >nul 2>nul
if not errorlevel 1 (
  cl /nologo /utf-8 /std:c11 /W4 /I. /DCJSON_HIDE_SYMBOLS main.c engine.c actions\registry.c actions\system.c actions\file.c actions\input.c core\security.c core\log.c third_party\cJSON.c /Fe:spirit_day12.exe user32.lib shell32.lib
  exit /b %errorlevel%
)

where gcc >nul 2>nul
if not errorlevel 1 (
  gcc -std=c11 -Wall -Wextra -I. -DCJSON_HIDE_SYMBOLS main.c engine.c actions/registry.c actions/system.c actions/file.c actions/input.c core/security.c core/log.c third_party/cJSON.c -o spirit_day12.exe -luser32 -lshell32
  exit /b %errorlevel%
)

echo [build] No MSVC (cl) or MinGW (gcc) found.
exit /b 1
