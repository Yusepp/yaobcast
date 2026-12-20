@echo off
rem Removes everything that install-camera.cmd added. Then the Yaobcast folder can be deleted.
net session >nul 2>&1 || (powershell -NoProfile -Command "Start-Process -Verb RunAs -FilePath '%~f0'" & exit /b)
regsvr32 /s /u "%ProgramFiles%\Yaobcast\yaobcast_camera.dll"
del "%ProgramFiles%\Yaobcast\yaobcast_camera.dll" || (echo Close every program that uses a camera, then try again. & pause & exit /b 1)
rmdir "%ProgramFiles%\Yaobcast"
del "%ProgramData%\Yaobcast\format.txt" 2>nul
rmdir "%ProgramData%\Yaobcast" 2>nul
echo The Yaobcast virtual camera is removed.
pause
