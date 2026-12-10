@echo off
rem John Unchained: take the mod's game text out again (the game reads its own text).
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0apply_text.ps1" -Undo %*
