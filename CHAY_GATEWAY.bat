@echo off
setlocal
chcp 65001 >nul
set "PYTHONUTF8=1"
set "PY=%~dp0.venv\Scripts\python.exe"
if not exist "%PY%" (
  py -3 -m venv "%~dp0.venv" || (echo Chua co Python. Hay chay CAI_DAT.bat truoc. & pause & exit /b 1)
)
"%PY%" -m pip install -q -r "%~dp0gateway\requirements.txt" || (echo Khong cai duoc thu vien. & pause & exit /b 1)
if not exist "%~dp0gateway\config.toml" (
  copy "%~dp0gateway\config.example.toml" "%~dp0gateway\config.toml" >nul
  echo Dien token cua IOT-ENV-GATEWAY vao file vua mo, luu lai roi dong Notepad.
  notepad "%~dp0gateway\config.toml"
)
echo  1. Chi chay gateway (mach YoloUNO ket noi vao)
echo  2. Gateway va thiet bi GIA LAP: binh thuong
echo  3. Gateway va thiet bi GIA LAP: node tu xa qua nong
echo  4. Gateway va thiet bi GIA LAP: cam bien bi treo (AI phat hien)
choice /c 1234 /n /m "Chon 1-4: "
set "KB="
if errorlevel 2 set "KB=binh_thuong"
if errorlevel 3 set "KB=nong"
if errorlevel 4 set "KB=ket"
if defined KB start "Thiet bi GIA LAP" cmd /k "timeout /t 6 >nul & "%PY%" "%~dp0gateway\gia_lap.py" --kich-ban %KB%"
start "" cmd /c "timeout /t 5 >nul & start http://127.0.0.1:8088"
"%PY%" "%~dp0gateway\gateway.py"
pause
