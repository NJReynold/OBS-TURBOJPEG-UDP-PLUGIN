@echo off
setlocal

set "ROOT=%~dp0"
if "%ROOT:~-1%"=="\" set "ROOT=%ROOT:~0,-1%"
set "BUILD_ROOT=%ROOT%\build"
set "SENDER_BUILD=%BUILD_ROOT%\sender"
set "RECEIVER_BUILD=%BUILD_ROOT%\receiver"
set "RELEASE_DIR=%BUILD_ROOT%\Release"
set "GENERATOR=Visual Studio 18 2026"
set "CONFIG=Release"

if exist "%BUILD_ROOT%" rmdir /s /q "%BUILD_ROOT%"
mkdir "%SENDER_BUILD%"
mkdir "%RECEIVER_BUILD%"
mkdir "%RELEASE_DIR%"

cmake -S "%ROOT%\sender" -B "%SENDER_BUILD%" -G "%GENERATOR%" -A x64
if errorlevel 1 goto :build_failed

cmake --build "%SENDER_BUILD%" --config %CONFIG% --parallel
if errorlevel 1 goto :build_failed

cmake -S "%ROOT%\receiver" -B "%RECEIVER_BUILD%" -G "%GENERATOR%" -A x64 -DTURBOJPEG_PLUGIN_ROOT="%ROOT%"
if errorlevel 1 goto :build_failed

cmake --build "%RECEIVER_BUILD%" --config %CONFIG% --parallel
if errorlevel 1 goto :build_failed

echo.
echo Build complete.
echo Sender solution: %SENDER_BUILD%\obs-udpjpeg-stream.sln
echo Receiver solution: %RECEIVER_BUILD%\udp-jpeg-receiver.sln
echo Sender output: %ROOT%\build\%CONFIG%\sender
echo Receiver output: %ROOT%\build\%CONFIG%\receiver

pause
exit /b 0

:build_failed
set ERR=%errorlevel%
echo.
echo Build failed with error %ERR%.
echo.
pause
exit /b %ERR%
