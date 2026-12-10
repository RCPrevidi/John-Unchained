@echo off
rem John Unchained: put the mod's game text into Red Dead Redemption (needs nothing installed). Close the game first.
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0apply_text.ps1" %*
