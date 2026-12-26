John Unchained - Red Dead Redemption in VR, with John's whole body in your hands
Version: @VERSION@

John Unchained is built on RDRVR by Disonomouss (https://github.com/Disonomouss/RDRVR): its native stereo VR, its
first-person (VRIK) body and its holsters are all here, and John Unchained makes them work in play and adds hands-on play
(strikes and grabs, ladders climbed by hand, knife fighting, physical reloads, reins, a pocket watch, sounds). It uses RDRVR's file names (RDRVR.ini, RDRVR.log, ...): install it
in place of RDRVR, not beside it.

*** USE THE ONE-CLICK INSTALLER: John-Unchained-@VERSION@-Setup.exe, on the page this zip came from. ***
*** Close the game, open it, click Install. It does everything for you, RedHook and models included. ***

The rest of this file is only for installing by hand from this zip. By hand there are three steps, all required:
(1) RedHook, (2) Install.cmd, (3) the models into the game with MagicRDR. Without step 3 the pocket watch shows a 1 m
test cube and the guns' parts sit wrong.

Needs
- Red Dead Redemption (PC, 2024), game version 1.0.40 or 1.0.42 (RDR.exe's file version). On any other
  version the mod stands down and shows the game on a flat screen.
- RedHook v0.8 by K3rhos (https://www.nexusmods.com/reddeadredemption/mods/192), installed in the game folder, with
  [DirectXHook] Disabled=true in its RedHook.ini (the mod draws the frame itself; RedHook's DirectX hook gets in the way).
- A PC VR headset with its OpenXR runtime set as the active one (SteamVR, Meta Quest Link, Virtual Desktop, WMR, ...).

Install by hand
1. Install RedHook first (above).
2. Unzip this folder and run Install.cmd. It finds the game through Steam (or asks for the folder). To name it:
    Install.cmd -GameDir "D:\SteamLibrary\steamapps\common\Red Dead Redemption"
- Quit the game first. Files it would replace are backed up to RDRVR_backup in the game folder. No game file is
  changed.
- At the end it makes the pocket watch's dial (RDRVR_watch.bin) and the clipboard's map (RDRVR_map.bin) from your own
  game files.
3. REQUIRED: put the models in with MagicRDR (https://github.com/Foxxyyy/Magic-RDR/releases). Back up the archive
   your set-up reads: update\game\fragments.rpf with the Ultimate ASI Loader (recommended), else game\fragments.rpf; open it in MagicRDR, and replace each entry of the same name with the file from this
   zip's models folder (29 files: the guns, the knives, the pocket watch). MODELS.txt has the steps, and the settings to
   use only if you really cannot do this step.
- Its window stays open until you press a key. If it stops on an error, the text says why; everything it printed
  is also in %TEMP%\RDRVR_install.log (attach that file if you ask for help).
- Coming from RDRVR: on its first start this release moves your old in-headset settings aside once (kept as
  %LOCALAPPDATA%\RDRVR\RDRVR.user.ini.before-ju-0.6.bak) and starts from its own defaults.

Uninstall (after installing by hand)
- Run RDRVR_Uninstall.cmd in the game folder. It removes the mod's files and logs and puts back what was backed up.
  RedHook stays (remove it as its own instructions say).
- Your in-headset settings stay in %LOCALAPPDATA%\RDRVR (delete that folder to remove them too).

What is installed in the game folder
- dinput8.dll, RDRVR.Gameplay.red, RDRVR.ini: the mod. RDRVR.ini holds the settings it starts with; what you change
  in the in-headset menu is saved in %LOCALAPPDATA%\RDRVR\RDRVR.user.ini and wins over it.
- RDRVR_click_*.wav: the empty gun's clicks. RDRVR_fx_*.wav: the strike, spur, reins, watch, spin and casing sounds
  (made from Pixabay sounds: CREDITS.txt).
- RDRVR_Launcher\RDRVR_Launcher.exe: the launcher (the mod's settings on your desktop; it opens as the game starts).
- RDRVR_Converter\: the shader converter for single-pass stereo (its DXC DLL beside it) and rdrvr_watch_dial.exe.

Note: the game sends its crash reports to Rockstar. John Unchained is not affiliated with Rockstar Games or Take-Two.
Licence: MIT (LICENSE.txt); third-party notices in THIRD-PARTY-NOTICES.txt; sound credits in CREDITS.txt; the
models' makers and licences in MODELS.txt.
