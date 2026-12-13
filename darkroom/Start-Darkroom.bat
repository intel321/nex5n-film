@echo off
rem Double-click: starts the M-Film darkroom for the NEX-5N (see Start-Darkroom.ps1).
rem Arguments pass through, e.g.  Start-Darkroom.bat -Card E:\   or   Start-Darkroom.bat -Stop
title M-Film darkroom
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0Start-Darkroom.ps1" %*
if errorlevel 1 pause
