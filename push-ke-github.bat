@echo off
REM Jalankan dari dalam folder ini. Kalau folder ini sudah ada di dalam repo, git add saja.
cd /d "%~dp0"
if not exist ".git" (
  git rev-parse --is-inside-work-tree >nul 2>&1
  if errorlevel 1 (
    set /p URL=Tempel URL repo GitHub: 
    git init
    git branch -M main
    git remote add origin %URL%
  )
)
git add .
git status
pause
git commit -m "Add Alarm Gas LPG (ESP32 + MQ-2 + MQTT)"
git push -u origin main
pause
