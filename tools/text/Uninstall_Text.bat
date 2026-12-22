@echo off
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0apply_text.ps1" -Undo %*
