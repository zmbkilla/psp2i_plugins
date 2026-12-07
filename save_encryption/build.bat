@echo off
setlocal
cd /d "%~dp0"
if not defined WASI_SDK set "WASI_SDK=%~dp0..\..\tools\wasi-sdk"
if not exist "%WASI_SDK%\bin\clang.exe" (
    echo wasi-sdk not found: set WASI_SDK to its folder
    exit /b 1
)
if not exist output\licenses mkdir output\licenses
"%WASI_SDK%\bin\clang.exe" --target=wasm32-wasip1 --sysroot="%WASI_SDK%\share\wasi-sysroot" -O2 -mexec-model=reactor -Isrc -Wl,-z,stack-size=65536 -Wl,--strip-all -o output\save_encryption.wasm src\plugin.c src\savecrypt.c src\aes128.c || exit /b 1
if not exist output\source mkdir output\source
copy /y README.txt output\ >nul
copy /y LICENSE.txt output\ >nul
copy /y ..\licenses\wasi-libc\*.txt output\licenses\ >nul
copy /y build.bat output\source\ >nul
xcopy /y /q src output\source\src\ >nul
echo output: %~dp0output
