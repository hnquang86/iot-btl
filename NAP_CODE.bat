@echo off
setlocal
rem Thu muc ngan giup tranh loi duong dan qua dai tren Windows.
set "PLATFORMIO_CORE_DIR=%SystemDrive%\pio"
set "PIO=%~dp0.venv\Scripts\pio.exe"
if not exist "%PIO%" (
  echo Chua cai cong cu. Hay chay CAI_DAT.bat truoc.
  pause
  exit /b 1
)
echo  1. Nap node trung tam (kem giao dien web)
echo  2. Nap node cam bien tu xa
echo  3. Chi bien dich node trung tam (tao firmware.bin cho OTA)
echo  4. Xem Serial Monitor
choice /c 1234 /n /m "Chon 1-4: "
set "LUACHON=%errorlevel%"
if "%LUACHON%"=="4" goto monitor
if "%LUACHON%"=="2" (cd /d "%~dp0firmware\node_sensor") else (cd /d "%~dp0firmware\node_main")
if "%LUACHON%"=="3" goto build
"%PIO%" run -t upload || goto loi
if "%LUACHON%"=="1" ("%PIO%" run -t uploadfs || goto loi)
goto xong
:build
"%PIO%" run || goto loi
echo File OTA: firmware\node_main\.pio\build\yolo_uno\firmware.bin
goto xong
:monitor
"%PIO%" device monitor -b 115200
goto xong
:loi
echo.
echo LOI. Neu khong nap duoc: giu nut BOOT, bam RESET, tha BOOT roi thu lai.
:xong
pause
