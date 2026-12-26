# John Unchained's models

John Unchained's guns, knives and pocket watch are remodels made for the mod: real guns at their real size, fitted to the
game's own hold points, with moving parts the mod works by hand.

**The one-click installer (`John-Unchained-<version>-Setup.exe`) puts them into the game for you**, and its uninstall takes
them out again. Nothing on this page is needed then; it lists the models' makers and licences.

Each file keeps the game's own model structure (its skeleton and pivots), so the game animates it like the original.

## By hand, with MagicRDR (only if you use the zip instead of the installer)

The zip's `Install.cmd` does not install the models: you put them into the game's archive yourself with
[MagicRDR](https://github.com/Foxxyyy/Magic-RDR/releases). The mod's settings expect them (see "Without the models" below).

**Which archive** (in the game folder):

| Your set-up | The archive to edit |
|---|---|
| With the [Ultimate ASI Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader/releases) (recommended; [Reality Redemption](https://www.nexusmods.com/reddeadredemption/mods/219) brings it, as `version.dll`) | `update\game\fragments.rpf`. If it is not there, copy `game\fragments.rpf` into `update\game\` first: the game's own file stays untouched |
| Without it | `game\fragments.rpf` itself |

1. Close the game. **Back up** that archive, e.g. copy it to `fragments.rpf.bak`.
2. Open it in MagicRDR.
3. For each file in `models\`: find the entry of the same name in the archive's `fragments` folder
   (`revolver_cattleman01x.wft`, ...) and replace it with our file.
4. Save the archive, close MagicRDR, start the game.

To undo: put your backup back. The two revolvers not in the folder (the top-break and the Walker) stay the game's own.

## Without the models

Set these in `RDRVR.ini` (in the game folder) instead:

```
[Holsters]
WatchModel=p_gen_watch01x
[Hands]
FitMuzzles=0
[Reload]
LoadingGate=0
EnfieldModel=0
PythonModel=0
BeckerModel=0
```

Otherwise the pocket watch shows the game's 1 m test cube (`p_test_cube01x` is the entry our watch replaces), and
the hands, muzzles and moving parts are placed for guns you do not have.

## The files, their makers and licences

Scanned surfaces on the guns: Poly Haven "Walnut Veneer 02", ambientCG Metal009, Metal012 and Fingerprints009 (all CC0).

| File (archive entry) | The game's | Based on | Licence of our file |
|---|---|---|---|
| `pistol_highpower01x.wft` | High Power pistol | "FN-1903" by sershum, https://sketchfab.com/3d-models/fn-1903-5f717ab455384772b9dad9d6fb5db099 (CC BY-NC 4.0) | CC BY-NC 4.0 |
| `pistol_mauser01x.wft` | Mauser pistol | "Mauser C96" by no12u, https://sketchfab.com/3d-models/mauser-c96-be41cc2ed9844b8bba3a700cce93bab9 (CC BY 4.0) | CC BY 4.0 |
| `pistol_semiauto01x.wft` | Semi-automatic pistol | "Borchardt C93" by doomsentinel, https://sketchfab.com/3d-models/borchardt-c93-de7f9a89570045e6a406e53a910346ac (CC BY 4.0) | CC BY 4.0 |
| `pistol_volcanic01x.wft` | Volcanic pistol | traced from "Volcanic repeater" (Wikimedia Commons, CC BY-SA 4.0) and "Volcanic-Pistol" (CC0) | CC BY-SA 4.0 |
| `repeater_carbine01x.wft` | Repeater carbine | "The Spencer repeating rifle" by EvgeniiKlimashin, https://sketchfab.com/3d-models/the-spencer-repeating-rifle-6d241683a65f46c9add4c22e80269b53 (CC BY 4.0) | CC BY 4.0 |
| `repeater_evans01x.wft` | Evans repeater (as a Winchester 94 with a helix tube magazine) | "Winchester 94" by richardsaffrie, https://sketchfab.com/3d-models/winchester-94-84e580944fbc42d5b50ec89f4ff2273b (CC BY 4.0); changed: scaled and bent onto the game's rifle | CC BY 4.0 |
| `repeater_henry01x.wft` | Henry repeater | after "Gewehr System Henry 1860 ... in der WTS-Koblenz", https://commons.wikimedia.org/wiki/File:Gewehr_System_Henry_1860_System_rechts_in_der_WTS-Koblenz.jpg (CC BY-SA 4.0) | CC BY-SA 4.0 |
| `repeater_winchester01x.wft` | Winchester repeater | "Winchester repeater" by Foxx Assets, https://sketchfab.com/3d-models/winchester-repeater-a4ddf8ce5bd048dd9a888d1e8915f5ca (CC BY 4.0) | CC BY 4.0 |
| `revolver_cattleman01x.wft` | Cattleman revolver | "Colt Single Action Army .45" by alexm00, https://sketchfab.com/3d-models/735743e96f0a48178b8d21cd4edacf48 (CC BY 4.0) | CC BY 4.0 |
| `revolver_doubleaction01x.wft` | Double-action revolver (as a Colt Python) | "Colt Python 6 in. Barrel" by drcrazzie, https://sketchfab.com/3d-models/colt-python-6-in-barrel-4f89cc131a064ca7b649f36acfb03926 (CC BY 4.0) | CC BY 4.0 |
| `revolver_lemat01x.wft` | LeMat revolver | "LeMat Revolver" by Baptiste.Barbe, https://sketchfab.com/3d-models/5b7401ef168a41b8a1931460d1a9352b (CC BY 4.0) | CC BY 4.0 |
| `revolver_schofield01x.wft` | Schofield revolver | "Schofield revolver 1875" by PeterGaldik, https://sketchfab.com/3d-models/schofield-revolver-1875-ff67c5dcf1da4571aec8ba2e2adf9726 (CC BY 4.0) | CC BY 4.0 |
| `rifle_blunderbuss01x.wft` | Blunderbuss | after "30 inch barreled blunderbuss" (CC BY-SA 4.0), "Tromblon abordage" (CC BY-SA 3.0), Wikimedia Commons; "Donderbus, NG-KOG-971", Rijksmuseum (CC0) | CC BY-SA 4.0 |
| `rifle_boltaction01x.wft` | Bolt-action rifle (as a Lee-Enfield No.1 Mk III) | "Lee Enfield MKIII" by Giuliano.Sgroi, https://sketchfab.com/3d-models/lee-enfield-mkiii-f6a2160daf134071a84e3cae5f831875 (CC BY 4.0) | CC BY 4.0 |
| `rifle_buffalo01x.wft` | Buffalo rifle | after "Shiloh Sharps 1874 Hartford 50 90 Rifle noBG" (CC BY-SA 2.5), "Shiloh Sharps 50-90" (CC BY-SA 3.0), "Open action" (CC BY-SA 4.0), Wikimedia Commons; Smithsonian "NMAH-ET2012-13904" and "Sharps falling block action" (public domain) | CC BY-SA 4.0 |
| `rifle_carcano01x.wft` | Carcano rifle | "Sniper Rifle" by Martin Trafas, https://sketchfab.com/3d-models/sniper-rifle-6fca3919df104af28005084ed98b8ee7 (CC BY 4.0) | CC BY 4.0 |
| `rifle_explosive01x.wft` | Explosive rifle | after "Mauser Tank-Gewehr M1918" (CC BY-SA 2.0 fr), "Armamento - Museo de Armas de la Nacion 92" (CC BY-SA 4.0), Wikimedia Commons | CC BY-SA 4.0 |
| `rifle_rollingblock01x.wft` | Rolling Block rifle | "Remington Rolling Block Rifle" by Doink, https://sketchfab.com/3d-models/remington-rolling-block-rifle-bffcd03c2b7448ae866b70e2608165ba (CC BY 4.0); its scope from "Sniper Rifle" by Martin Trafas (CC BY 4.0) | CC BY 4.0 |
| `rifle_springfield01x.wft` | Springfield rifle | after "Springfield Model 1873 Trapdoor" (public domain), "Springfield Trapdoor breech open noBG" (CC BY-SA 4.0), "Springfield trapdoor breech" (CC BY 2.5), "Springfield Trapdoor breech" (CC BY-SA 3.0), Wikimedia Commons; Smithsonian "NMAH-AHB2015q027266" (public domain) | CC BY-SA 4.0 |
| `shotgun_doublebarrel01x.wft` | Double-barreled shotgun | modelled from scratch (after photographs of hammer guns on Wikimedia Commons) | CC BY 4.0 |
| `shotgun_pumpaction01x.wft` | Pump-action shotgun | "Trench Gun "Gatsby"" by 3D_Armory, https://sketchfab.com/3d-models/trench-gun-gatsby-e0c08dd8470b4b09b6039982fdcf8a7b (CC BY 4.0) | CC BY 4.0 |
| `shotgun_sawed01x.wft` | Sawed-off shotgun | modelled from scratch | CC BY 4.0 |
| `shotgun_semiauto01x.wft` | Semi-auto shotgun (as a Becker revolving shotgun) | "Becker Revolving Shotgun" by Milos Baskic, https://sketchfab.com/3d-models/becker-revolving-shotgun-7b6be4581d4e4118994c0b938b84046e (CC BY 4.0); changed: fitted to the game's shotgun, textures re-baked | CC BY 4.0 |
| `melee_knife01x.wft` .. `melee_knife05x.wft` | the five knives (as the P1907 bayonet) | the bayonet of "Lee Enfield MKIII" by Giuliano.Sgroi (above, CC BY 4.0) | CC BY 4.0 |
| `p_test_cube01x.wft` | an unused test prop: the pocket watch | "Old pocket watch" by Maxim Lukyanov, https://sketchfab.com/3d-models/old-pocket-watch-3de961297e0d4f228d0f5d01527ee64f (CC BY 4.0) | CC BY 4.0 |

Changes to every model: resized to the real gun, fitted to the game's grip and pivots, parts split for the moving parts,
textures rebaked. Licences: CC BY 4.0 https://creativecommons.org/licenses/by/4.0/, CC BY-SA 4.0
https://creativecommons.org/licenses/by-sa/4.0/, CC BY-NC 4.0 https://creativecommons.org/licenses/by-nc/4.0/.
Models by Nishirasu, 2026.

## Model data inside the mod's code

Two loading gates are drawn by the mod itself, so their meshes are in the source and the dll, not in `models\`:

| Source file | What | From (licence) |
|---|---|---|
| `src/core/kit/winchester_gate.inc` | the Winchester repeater's loading gate | "Winchester repeater" by Foxx Assets (CC BY 4.0), above |
| `src/core/kit/evans_w94_gate.inc` | the Winchester 94's (Evans entry) loading gate | "Winchester 94" by richardsaffrie (CC BY 4.0), above |

Changes: the gate cut from the model, put in the gun's frame, and hinged.

## Things held in the hand (`RDRVR_props.bin`)

Drawn by the mod itself; the installer puts the file beside the game. All CC BY 4.0, and so is our file.

| What | Based on |
|---|---|
| the satchel | "Satchel" by BillieBones, https://sketchfab.com/3d-models/satchel-8c03afd455304b8bae71c44b7005e694 |
| the medicine | "Flask" by zoging, https://sketchfab.com/3d-models/flask-a9007d4daa0f48a899152bfed3c654af |
| the chewing tobacco | "Pueblo's Box" by DoZ84, https://sketchfab.com/3d-models/pueblos-box-a77cc5ddfeb4467d90c5d4100c9f68ec |
| the snake oil, moonshine, tonic and bait | "4 Colour Alchemist Potions" by Incg5764, https://sketchfab.com/3d-models/4-colour-alchemist-potions-8012a4702dbe4322a0bfb77a46e29a5c |
| the map board | "Clipboard" by tumble40, https://sketchfab.com/3d-models/clipboard-fe5adf8c480e4817a29ba334c6963eac |
| the compass | "Used Military Compass" by ArdianVrijenhoek, https://sketchfab.com/3d-models/used-military-compass-c3655cea571c4894a773bcd4e67eda86 |

Changes: resized, cut into their moving parts, simplified, the satchel's strap reshaped, textures rebaked into one picture.
The map board's magnifying glass is a new model of ours, coloured from that same picture.
