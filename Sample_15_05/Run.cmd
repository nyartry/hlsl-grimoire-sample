@echo off
setlocal
set "CONFIG=Debug"
if exist "%~dp0x64\Release\Sample_15_05.exe" set "CONFIG=Release"
if not exist "%~dp0x64\%CONFIG%\Sample_15_05.exe" (
    echo Build Sample_15_05.sln for x64 first.
    exit /b 1
)
pushd "%~dp0Sample_15_05"
"%~dp0x64\%CONFIG%\Sample_15_05.exe" %*
set "RESULT=%ERRORLEVEL%"
popd
exit /b %RESULT%
