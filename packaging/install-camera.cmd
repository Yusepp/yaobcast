@echo off
rem Registers the Yaobcast virtual camera. Needs administrator rights, so it asks for them.
net session >nul 2>&1 || (powershell -NoProfile -Command "Start-Process -Verb RunAs -FilePath '%~f0'" & exit /b)
mkdir "%ProgramFiles%\Yaobcast" 2>nul
copy /y "%~dp0yaobcast_camera.dll" "%ProgramFiles%\Yaobcast\" || goto :failed
regsvr32 /s "%ProgramFiles%\Yaobcast\yaobcast_camera.dll" || goto :failed
rem The app runs without administrator rights and must be able to write here. S-1-5-32-545 is "Users".
mkdir "%ProgramData%\Yaobcast" 2>nul
icacls "%ProgramData%\Yaobcast" /grant *S-1-5-32-545:(OI)(CI)M /T /Q >nul || goto :failed
echo The Yaobcast virtual camera is installed. Start yaobcast.exe.
pause
exit /b 0
:failed
echo Installation failed. Close Yaobcast and every program that uses a camera, then try again.
pause
exit /b 1
