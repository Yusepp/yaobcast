@echo off
rem Builds the Windows version into the "dist" folder. Needs only Docker.
cd /d "%~dp0"
docker build --output dist .
