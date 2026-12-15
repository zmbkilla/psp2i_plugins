@echo off
setlocal
cd /d "%~dp0"
if not defined WASI_SDK set "WASI_SDK=%~dp0..\..\tools\wasi-sdk"
if not defined PSP2I_HEADER_DIR set "PSP2I_HEADER_DIR=%~dp0..\..\port\host"
if not exist "%WASI_SDK%\bin\clang.exe" (
    echo wasi-sdk not found: set WASI_SDK to its folder
    exit /b 1
)
if not exist "%PSP2I_HEADER_DIR%\psp2i_plugin.h" (
    echo psp2i_plugin.h not found: set PSP2I_HEADER_DIR to its folder
    exit /b 1
)
if not exist output\licenses mkdir output\licenses
"%WASI_SDK%\bin\clang.exe" --target=wasm32-wasip1 --sysroot="%WASI_SDK%\share\wasi-sysroot" -O2 -mexec-model=reactor -I"%PSP2I_HEADER_DIR%" -I. -Wl,-z,stack-size=1048576 -Wl,--strip-all -o output\dev_playground.wasm dev_playground.c collision.c mapcol.c pieces.c "%PSP2I_HEADER_DIR%\glbread.c" -lm || exit /b 1
copy /y LICENSE.txt output\ >nul
if exist dev_playground.ini.example copy /y dev_playground.ini.example output\ >nul
copy /y ..\licenses\wasi-libc\*.txt output\licenses\ >nul
echo output: %~dp0output
