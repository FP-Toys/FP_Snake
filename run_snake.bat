@echo off
chcp 65001 >nul
rem Snake (NAI emulator) for Nokia 215 4G (2024), UMS9117
rem 1. Power off the phone.
rem 2. Run this file.
rem 3. Hold the * key and connect the USB cable.

cd /d "%~dp0"

if not exist workdir\snake_niff.bin (
  echo שגיאה: חסר הקובץ snake_niff.bin בתיקייה workdir
  goto end
)

echo ממתין לטלפון... החזק * וחבר את הכבל

.\spd_dump ^
  t117_exec_dist 0x314d ^
  fdl t117_fdl1.bin 0x6200 ^
  fdl nai.bin 0x801M

if %ERRORLEVEL% neq 0 goto end

cd workdir && ..\libc_server -- --bright 50 --rotate 0 --spi_mode 1 --bl_extra rgbw=0x14 --lcd 0x8888b6 nai snake_niff.bin

:end
pause
