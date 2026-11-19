@echo off
rem Builds WirelessBattery.exe and its cleanup service with MinGW-w64 (g++ and windres on PATH).
rem New drivers in src\drivers\ are picked up automatically.
setlocal enabledelayedexpansion
cd /d "%~dp0"
if not exist build mkdir build
rem Every lang\*.txt is a built-in UI language: joined into one resource, each after an "@file <name>" line.
(for %%f in (lang\*.txt) do (echo @file %%~nf& type "%%f"& echo.)) > build\languages.txt
windres -i res\app.rc -o build\app_res.o --include-dir res --include-dir build || exit /b 1
set SOURCES=
for %%f in (src\*.cpp src\drivers\*.cpp) do if /I not "%%~nxf"=="memory_cleanup.cpp" set SOURCES=!SOURCES! %%f
set "BUILD_FLAGS=-std=c++17 -Os -municode -mwindows -static -s -ffunction-sections -fdata-sections"
set "BUILD_FLAGS=%BUILD_FLAGS% -Wl,--gc-sections -Wl,--no-insert-timestamp -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00"
set "BUILD_FLAGS=%BUILD_FLAGS% -Wall -Wno-missing-field-initializers"
g++ %BUILD_FLAGS% ^
    !SOURCES! ^
    build\app_res.o -o WirelessBattery.exe ^
    -lhid -lsetupapi -lcfgmgr32 -lole32 -loleaut32 -lcomctl32 -lgdi32 -lruntimeobject -lws2_32 -lwinhttp -lpdh -ladvapi32 -luuid || exit /b 1
g++ %BUILD_FLAGS% ^
    src\cleanup\main.cpp src\cleanup\protected_path.cpp src\memory_cleanup.cpp ^
    build\app_res.o -o WirelessBatteryCleanup.exe -lshell32 -ladvapi32 || exit /b 1
echo Built WirelessBattery.exe and WirelessBatteryCleanup.exe
