# John Unchained: the game text

John Unchained changes a few lines of the game's own text:

| Where | Now reads |
|---|---|
| Title screen prompt | John Unchained  -  Press [key] |
| Auto Shotgun, description | The Becker revolving shotgun's history (the model this release puts in its place) |
| Evans Repeater, name | Winchester 94 |
| Evans Repeater, description | The Winchester 94's history, with its helix magazine patented by W.R. Evans |

English only; the other languages keep the game's text.

**The one-click installer (`John-Unchained-<version>-Setup.exe`) puts these lines in for you**, and its uninstall takes them
out again. The rest of this page is for installing by hand from the zip.

The game keeps this text inside its own archive, `game\strings_d11generic.rpf`. That archive belongs to Rockstar, so this
release cannot include it. Instead it includes the new lines (`text_changes.tsv`) and a script that writes them into a
copy of the archive on your PC.

## What you need

Nothing to install: the script runs on Windows PowerShell, which is part of Windows. It finds the
game's key itself.

**Recommended:** the Ultimate ASI Loader, which makes the game read mod files from its `update\game\` folder, so the game's
own archives are never touched. [Reality Redemption](https://www.nexusmods.com/reddeadredemption/mods/219) (also
recommended) installs it. On its own, get it from https://github.com/ThirteenAG/Ultimate-ASI-Loader/releases (the x64
build). Install it as **`version.dll`**, never as `dinput8.dll`: that name is John Unchained's own dll. Reality
Redemption's installer writes the loader as `dinput8.dll` over ours; rename it to `version.dll` and put John Unchained's
`dinput8.dll` back.

## Install

1. Close the game.
2. Double-click `Install_Text.bat` in this folder.
   - If it cannot find the game by itself, it asks for the game folder (the one with `RDR.exe`): paste it and press Enter.
3. Wait for the `Done:` line, then press Enter to close the window.

The script finds out which set-up you have and says which it uses:

| Your game | Where the new text goes |
|---|---|
| **With the Ultimate ASI Loader** (recommended) | An edited copy is saved as `update\game\strings_d11generic.rpf`, which the game reads in place of its own. The game's archive is not changed. Any `update\game\strings_d11generic.rpf` you already had (from another mod) is kept as `strings_d11generic.rpf.before-ju-text.bak`, and the text is built on it. |
| **Without it** | The game's own `game\strings_d11generic.rpf` is replaced by the edited copy. The original is kept beside it as `strings_d11generic.rpf.before-ju-text.bak`. |

Either way the script:
- checks the copy before it saves it: if a check fails, it stops and leaves everything as it was;
- reads the game's key from your `RDR.exe` and never shows or saves it.

## Undo

Double-click `Uninstall_Text.bat`. It removes the edited file and puts back the one you had before (in either set-up).
It only touches files it made itself.

## After a game update

A game update can replace `game\strings_d11generic.rpf` (and so undo the text without the loader). Run `Install_Text.bat`
again. It notices that the archive changed since its last run, builds on the new one, and keeps the older backup aside
(renamed with the date) instead of putting old text back.

## Change the text yourself

`text_changes.tsv` holds one line per change: the table, the language block (`0` = English), the key and the new text,
separated by tabs. The same key can sit in several tables (`global_win32` holds most of them): change it in each one.
Then run `Install_Text.bat` again.
