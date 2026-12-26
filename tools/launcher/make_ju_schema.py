import json
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
INI = os.path.join(HERE, '..', '..', 'config', 'RDRVR.ini')


def B(key, label, help='', requires=None): return dict(type='bool', at=key, label=label, help=help, requires=requires)
def C(key, label, options, help='', requires=None): return dict(type='choice', at=key, label=label, help=help, requires=requires, options=[dict(value=v, label=l) for v, l in options])
def N(key, label, lo, hi, step, help='', requires=None, percent=False, written='%.2f'):
    d = dict(type='number', at=key, label=label, help=help, requires=requires, min=lo, max=hi, step=step, written=written)
    if percent: d.update(scale=100, format='percent')
    return d
def H(label): return dict(type='header', label=label)


STRIKE, REINS, WATCH, FLY = ('enabled only when ' + r for r in ('[Strike] On=1', '[Horse] Reins=1', '[Holsters] PocketWatch=1', '[Flywheel] Enabled=1'))
BLADE, KNIFE = ('enabled only when ' + r for r in ('[Gestures] KnifeBladeHits=1', '[Knife] KnifeFight=1'))
TABS = [
    ('Hands and body', [
        H('Climbing and moving'),
        B('Controls.HandLadders', 'Climb ladders with your hands', "Grip a ladder and your hand takes the nearest rung; climb hand over hand."),
        B('Controls.LadderVault', 'Go over the top of a ladder by yourself', 'John climbs over the edge once his waist is over your hand on the last rung. Off, press jump there.'),
        B('Controls.ClimbTrigger', 'Walls need the grip and the trigger', 'Ladders always take the grip alone. Off, the grip alone climbs walls too.'),
        B('Controls.GameLadders', "The game's own ladder climb for John", 'Off, John never snaps onto a ladder by himself.'),
        B('XR.RoomScalePlatform', 'Rafts and trains carry your view', 'Standing on something that moves, its motion carries you too.'),
        B('XR.StandUpFixesHeight', 'Fix the height when you stand up', 'If the view was centred while you sat, standing up for 2 seconds sets the height again.'),
        B('Controls.JumpYieldsToPrompts', "The jump button does the game's action when one is shown"),
        H('Your hands on the guns'),
        B('Hands.WrapGrips', "The front hand closes round the gun's own shape"),
        B('Hands.WrapClimb', 'A climbing hand closes on what it holds'),
        B('Hands.GlueUnder', 'The front hand goes under the fore-end', 'The gun still points where your controllers say.'),
        C('Hands.WrapThumb', 'The front thumb', [('forward', 'Points forward along the gun'), ('wrap', 'Closes round the gun')]),
        B('Hands.TopGrabFree', 'A grab from above stays where you put it'),
        B('Hands.HandStopsOnGuns', 'Your hand stops at the gun instead of passing through'),
        B('Hands.CarryTwoHands', 'Carry a long gun by its fore-end, and hand it over'),
        B('Hands.HandSwap', 'Swap a gun from hand to hand'),
        B('Hands.HandSwapSidearms', 'Swap pistols and revolvers too', '', 'enabled only when HandSwap=1'),
        N('Hands.SupportSteady', 'Steadier aim with a second hand on a sidearm', 0.1, 1, 0.05, '100 % = no steadying; lower = steadier.', percent=True),
        C('Hands.CannonTurnSpeed', 'How heavy a cannon is to turn', [('18', 'Lighter'), ('12', 'Heavy'), ('8', 'Very heavy'), ('0', 'As light as a Gatling')]),
        N('Hands.LongGunSize', 'Long guns drawn at this size', 0.7, 1.5, 0.05, 'Only the drawing; the shot stays the same.', percent=True),
        B('Hands.MountedGunReticle', 'A dot where a mounted gun points'),
        H("John's body"),
        N('Body.BodyGirth', 'Body width', 0.7, 1.5, 0.05, percent=True),
        N('Body.ArmGirth', 'Arm width', 0.7, 1.5, 0.05, percent=True),
        N('Body.ArmLength', 'Arm length', 0.8, 1.3, 0.05, percent=True),
        N('Body.LeanForward', 'How much John leans forward with you', 0, 1, 0.05, percent=True),
    ]),
    ('Fighting', [
        H('Punches, kicks, chops'),
        B('Strike.On', "John Unchained's strikes", "Off = the game's own kick and punch."),
        C('Strike.FistStrike', 'Punches', [('auto', 'Automatic (your real fist when it can)'), ('mod', 'Always your real fist'), ('game', "Always the game's punch"), ('both', 'Both (a hit can count twice)')], '', STRIKE),
        B('Strike.Chop', 'Karate chop', 'A swing with a flat hand.', STRIKE),
        B('Strike.KickHome', 'Kicks turn toward the nearest person', '', STRIKE),
        B('Strike.KickNeedsGrips', 'Kicks need the grips too', 'Off = both triggers with nothing in hand; on = both triggers and both grips.', STRIKE),
        N('Strike.KnockDownKick', 'Chance that a kick knocks down', 0, 1, 0.05, '', STRIKE, True),
        N('Strike.KnockDownPunch', 'Chance that a punch knocks down', 0, 1, 0.05, '', STRIKE, True),
        N('Strike.KnockDownChop', 'Chance that a chop knocks down', 0, 1, 0.05, '', STRIKE, True),
        B('Strike.StompTerror', 'A stomp frightens the people around', '', STRIKE),
        B('Strike.Sounds', 'Strike sounds', '', STRIKE),
        N('Strike.SoundVolume', 'Strike sounds volume', 0, 1, 0.05, '', STRIKE, True),
        H('Knife and bayonet'),
        B('Gestures.KnifeBladeHits', 'The knife hits only where its blade goes', "Off = a swing presses the game's own attack."),
        B('Knife.KnifeFight', 'Knife fighting', "Thumb up at the sheath: point down. A tap of the knife hand's trigger turns the knife over. Trigger held: a slash or a thrust carries you forward.", BLADE),
        N('Knife.Dash', 'Slash: how far you step in (m)', 0, 5, 0.25, '0 = no step.', KNIFE),
        N('Knife.DashThrust', 'Thrust: how far you lunge (m)', 0, 5, 0.25, '0 = no lunge.', KNIFE),
        N('Knife.DashWait', 'Seconds between two lunges', 0, 10, 0.5, '', KNIFE),
        N('Knife.DashSafe', 'Seconds nobody can hurt you after a lunge', 0, 5, 0.25, '', KNIFE),
        B('Knife.DashHome', 'Lunges go toward the nearest person ahead', '', KNIFE),
        N('Knife.SoundVolume', 'Knife sounds volume', 0, 1, 0.05, '', KNIFE, True),
        B('Hands.Pierce', 'A thrust holds them on the blade', 'Flick to throw them off, pull straight back to free the blade.'),
        B('Hands.Bayonet', "The knife fixes on the bolt-action rifle's muzzle"),
        B('Gestures.OneHandFists', 'Fist with the free hand while the other holds a gun'),
        H('Dead Eye and duels'),
        B('DeadEye.TapPaint', 'Paint targets by tapping the left trigger', 'At Dead Eye level 3.'),
        C('DeadEye.DuelStyle', 'Duels', [('shot', 'Aim and shoot'), ('marks', 'Marks, fired with the trigger'), ('game', "The game's own")]),
        B('DeadEye.DuelDrawGate', 'No drawing before the opponent does'),
    ]),
    ('Reloading and guns', [
        H('Rounds'),
        B('Reload.ChamberRounds', "Rounds seen in the revolver's chambers"),
        B('Reload.LoadingGate', 'Loading gates that open'),
        B('Reload.MarbleStack', 'Rounds stacked in your palm'),
        N('Reload.LoadRingScale', 'How near a round must be to load', 0.5, 3, 0.1, 'Higher is easier.', percent=True),
        H('Actions'),
        B('Reload.DoubleActionTrigger', 'The double-action trigger turns the cylinder and lifts the hammer'),
        B('Reload.BoltCock', "The bolt-action rifle's cocking piece moves"),
        B('Reload.BoltRound', 'The next round rises with the bolt'),
        C('Reload.TwoHandedGrab', 'Where the second hand can hold a long gun', [('anywhere', 'Anywhere on the gun'), ('ring', 'The fore-end only')]),
        H('Our models'),
        dict(type='note', label='Turn these off only if the models are not in your game (the setup puts them in).'),
        B('Hands.FitMuzzles', "Shots leave the new barrels' ends"),
        B('Reload.EnfieldModel', 'The Lee-Enfield as the bolt-action rifle'),
        B('Reload.PythonModel', 'The Colt Python as the double-action revolver'),
        B('Reload.BeckerModel', 'The Becker as the semi-auto shotgun'),
        H('Spinning the cylinder'),
        B('Flywheel.Enabled', 'Spin the open cylinder with a flick or your hand'),
        B('Flywheel.RingReload', 'Load while it spins', '', FLY),
        B('Flywheel.HitBoost', 'Slap it to spin it faster', '', FLY),
        N('Flywheel.SoundVolume', 'Spin volume', 0, 1, 0.05, '', FLY, True),
    ]),
    ('Horse', [
        H('Reins'),
        B('Horse.GrabHorse', 'Grab a horse and hold on', 'Grip and trigger with an empty hand. A galloping horse carries John along.'),
        B('Horse.MountByHands', 'Two hands at the saddle horn mount the horse'),
        B('Horse.Reins', 'Hold the reins with your hands'),
        B('Horse.ReinsFlick', 'Flick the reins to go faster', '', REINS),
        B('Horse.ReinsStick', 'The left stick helps to steer', '', REINS),
        B('Horse.ReinsWagon', 'Reins on wagons too', '', REINS),
        B('Horse.ReinsRoadSpeed', 'Road speed in the bushes too', '', REINS),
        B('Horse.ReinsNeckCollision', "The reins rest on the horse's neck", '', REINS),
        H('Roads and falls'),
        B('Horse.RoadFollow', 'The horse follows the road by itself'),
        N('Horse.HorseFallDamage', "The horse's fall damage", 0, 1, 0.05, "100 % = the game's.", percent=True),
        H('Saddle'),
        B('Holsters.SaddleScabbards', 'Long guns in scabbards on the saddle'),
        B('Holsters.ShowSaddleGuns', 'Show the guns in them', '', 'enabled only when SaddleScabbards=1'),
    ]),
    ('Watch and sounds', [
        H('Pocket watch'),
        B('Holsters.PocketWatch', 'The pocket watch'),
        B('Holsters.SatchelInHand', "Your satchel at the lasso's holster", 'Pull the trigger there with an empty hand. The other hand takes things off it.'),
        B('Holsters.ThrowablesHolster', 'A holster for the throwables as well', '', 'enabled only when [Holsters] SatchelInHand=1'),
        B('Holsters.MapBoard', 'Your map on a clipboard', 'Hold X with that hand empty. Point with the other hand, trigger = waypoint.'),
        B('Holsters.WatchSummon', 'Call the watch to your hand', '', WATCH),
        B('Holsters.WatchMoney', 'Your money shown with the watch', '', WATCH),
        B('Holsters.WatchButtons', 'Map and satchel buttons while you hold it', 'A or X = map, B or Y = satchel.', WATCH),
        N('Holsters.WatchTickVolume', 'Tick volume', 0, 1, 0.05, '', WATCH, True),
        H('Sounds'),
        B('Spurs.Enabled', 'Spurs and reins sounds'),
        N('Spurs.WalkVolume', 'Spurs, walking', 0, 1, 0.005, '', 'enabled only when [Spurs] Enabled=1', True, '%.3f'),
        N('Spurs.RunVolume', 'Spurs, running', 0, 1, 0.005, '', 'enabled only when [Spurs] Enabled=1', True, '%.4f'),
        B('Casings.Enabled', 'Spent cases heard on the ground'),
        N('Casings.Volume', 'Cases volume', 0, 1, 0.05, '', 'enabled only when [Casings] Enabled=1', True),
    ]),
    ('Difficulty and updates', [
        H('Difficulty'),
        N('Controls.NpcDamage', 'Damage John takes from people', 0, 1, 0.05, "100 % = the game's.", percent=True),
        N('Controls.FallDamage', 'Damage John takes from falls', 0, 1, 0.05, "100 % = the game's.", percent=True),
        H('New versions'),
        B('Launcher.AutoUpdate', 'Update John Unchained by itself', 'Each time this window opens it asks GitHub for a newer version and puts it in. Your settings stay. Nothing about you or your PC is sent.'),
    ]),
]


def read_ini(path):
    out, sec = {}, ''
    for l in open(path, encoding='utf-8', errors='replace'):
        l = l.strip()
        m = re.match(r'\[(.+)\]$', l)
        if m: sec = m.group(1)
        elif re.match(r'\w+\s*=', l):
            k, v = l.split('=', 1)
            out[f'{sec}.{k.strip()}'] = v.strip()
    return out


def main():
    ini = read_ini(INI)
    taken = {f"{i.get('section')}.{i.get('key')}" for t in json.load(open(os.path.join(HERE, 'menu_schema.json'), encoding='utf-8'))['tabs'] for i in t['items']}
    bad, seen, tabs = [], set(), []
    for name, items in TABS:
        out = []
        for it in items:
            it = {k: v for k, v in it.items() if v not in (None, '')}
            at = it.pop('at', None)
            if at:
                v = ini.get(at)
                if v is None: bad.append(f'{at}: not in RDRVR.ini'); continue
                if at in seen: bad.append(f'{at}: listed twice')
                if at in taken: bad.append(f'{at}: already on the Mod settings tab')
                seen.add(at)
                if it['type'] == 'bool' and v not in '01': bad.append(f'{at}={v}: not a switch')
                if it['type'] == 'choice' and v not in [o['value'] for o in it['options']]: bad.append(f'{at}={v}: not among its choices')
                if it['type'] == 'number' and not it['min'] <= float(v) <= it['max']: bad.append(f'{at}={v}: out of range')
                it['section'], it['key'] = at.split('.')
                it['default'] = v
            out.append(it)
        tabs.append(dict(name=name, items=out))
    if bad: sys.exit('\n'.join(bad))
    json.dump(dict(source='tools/launcher/make_ju_schema.py', tabs=tabs), open(os.path.join(HERE, 'ju_schema.json'), 'w', encoding='utf-8', newline='\n'), indent=1)
    print(len(seen), 'settings on', len(tabs), 'pages')


main()
