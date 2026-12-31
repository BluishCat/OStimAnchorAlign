# OStimAnchorAlign

An SKSE add-on for **OStim Standalone** (7.3.5+, 7.5+ recommended) that corrects scene alignment when the actors
are taller or shorter than the animation's reference height, **without** rescaling them.
Since 0.7.0 it also works with **SexLab Framework** 1.6x, since 0.8.0 with **SexLab P+** 2.x (experimental, see *SexLab*), and since 0.13.20 with **Flower Girls SE** 3.x (experimental, see *Flower Girls*).

What gets aligned depends on what is happening in the current stage, taken from OStim's
action metadata:

| Action | Kept together |
|---|---|
| vaginal / anal sex | penis ↔ vagina / pelvis |
| kissing | face ↔ face |
| blowjob, cunnilingus, rimjob | face ↔ groin |
| boobjob, buttjob, thighjob, footjob | the body part ↔ penis |
| handjob | chest ↔ penis, plus arm IK for the hand |
| … | see `SKSE/Plugins/OStimAnchorAlign/anchors.json` |

## How it works

- For each rule, it measures where the two anchor bones are, then works out where they would be
  if both actors had height 1.0 (the height animators build for). The difference comes only from
  the height mismatch, so the animator's intended poses, distances and gaps are kept.
- If a stage has several actions (3P, kiss + sex …), one offset per actor is solved by weighted
  least squares.
- The offset goes onto the skeleton's `NPC` node as a visual translation. The actor reference isn't
  moved, so it doesn't fight OStim's position lock. Offsets written by other mods (e.g. NiOverride
  heels) are kept, and the correction is added on top.
- High-heel lift counts as part of the height difference (`bHeelAware`). Many standing scenes make
  OStim remove the heel lift, which sinks the shoes into the floor; while an actor stands on its
  feet, the lift is given back (`bRestoreHeels`).
- OStim scenes made for a height difference keep it (`bSceneScale`, since 0.9.4): a scene file can
  give each actor the height it was animated for (`"scale"`, e.g. OARE Size Difference uses 0.833 for
  the shorter actor, and most OARE scenes use 1.03 for the male), and only the difference beyond that
  is corrected.
- The default (`iMode=1`) samples the correction over the first 1.5 s of every stage and then holds
  it. `iMode=0` follows the correction every frame.
- Actors standing, kneeling or lying on the floor are never moved vertically. When a taller standing
  actor has to come down, the knees bend while the feet stay planted (leg IK, `[LegIK]`).
  Since 0.10.4, a standing actor placed lower than its partner with OStim's alignment menu (or
  SexLab's position adjust) also keeps its feet on the floor and bends the knees instead of sinking
  in (`bKeepFeetOnFloor`, up to `fMaxDrop`; slopes and uneven ground are left as they are). Since 0.13.4 it works the other way too: a standing actor placed higher, with its feet in the air, reaches down to the floor on tiptoe (up to `fTiptoeMax`).
- **Tiptoe** (since 0.12.0, `fTiptoeMax`, `fTiptoeShare`): in a kiss between two standing actors the
  shorter one rises on tiptoe instead of the taller one bending all the way down: the knees straighten,
  then the heels come up with the balls of the feet on the floor (a foot the animation already points
  down may come off the floor a little). It takes `fTiptoeShare` (35%) of the height gap, at most what
  its legs and feet can carry. Not used with high heels.
  Since 0.13.13 also in oral scenes: a standing actor rises to a taller partner who sits or kneels and can't come down.
  Since 0.13.23 also in standing vaginal and anal sex (`bTiptoeSex`, on by default).
- **Rising toward a partner who can't move** (since 0.12.1, `fStandRiseMax`): when a standing or
  squatting actor's partner can't move up or down (lying on the floor, a fixed creature), the standing one
  straightens the knees to go up, feet kept flat on the floor, e.g. a shorter actor squatting over a
  lying partner in cowgirl no longer sinks into the hips. At most `fStandRiseMax` (15) and what the
  knees can straighten.
- **Wider stance** (since 0.12.2, `fSpreadShare`, `fSpreadMaxAngle`, `fSpreadMinDrop`): a standing actor
  that is lowered also spreads its feet outward instead of only bending the knees, the way people stand
  wider to get down to a shorter partner. The feet take `fSpreadShare` (40%) of the lowering beyond
  `fSpreadMinDrop` (2; small lowerings stay knees only), up to a stance of `fSpreadMaxAngle` (20°) per
  leg. Both feet move alike, so the hips stay centred. A foot never moves onto a partner's foot or calf,
  and there is no spread when one foot is lifted or on all fours (since 0.13.22).
- Standing stages that only declare hands on the partner (OStim Standing Holding / Holding From Behind /
  Spank: no body contact) keep the chests together as in an embrace, so a taller actor bends down to a
  shorter partner instead of standing upright (since 0.13.16, `[General] bHoldFallback`).
- Scenes with three or more actors where the scene file declares nothing between one actor and the
  others (e.g. Open Animations 3PP "3P Standing Rear Sex F2 Hold F1", where the third woman is only
  leaned on): that actor keeps her nearest body contact from the animation (head, chest, hips or hands),
  so a taller one bends down too (since 0.13.19, `[General] bGroupFallback`).
- **Two lying actors** (since 0.13.20, `[LegIK] fLyingMeet`): when the only rules of a lying actor are with another lying actor (oral while both lie, 69), each may leave the floor a little (up to 4 × scale, up or down) so they meet halfway; before, a big height gap left the mouth above or below the part. Lying actors with a standing or kneeling partner keep their height as before.
- **69** (since 0.13.20): with a height difference both mouths can't be where the animation puts them; the mouth on the penis wins (it went down the throat before), and the other mouth is left to the neck IK.
- In lift/carry scenes, only the lifted actor is moved vertically.
- A kneeling actor (incl. sitting on heels) that is too low raises the hips by straightening the thighs;
  knees and feet stay planted. Actors lying on the floor are never moved vertically.
- **Kneeling kiss** (since 0.13.21, `[LegIK] fKneelSink`): a kneeling actor whose only contact is with the mouth (a kiss while both kneel) may also go down, up to 12 × scale: the hips sit back toward the heels with the knees planted, and the upper body leans forward so the head stays over the partner. Before, a taller kneeler stayed upright and only the neck turned (e.g. Open Animations 3PP "3P Back And Kissing").
- **Furniture** (since 0.9.0, `[Furniture]`): OStim's furniture type (bed, chair, bench, table, wall ...) is read, and the
  surface under the body is measured with the game's collision (straight down from the feet, knees, pelvis and chest; actors,
  loose objects and things above the body are ignored). An actor whose pelvis rests on a raised surface counts as sitting/lying:
  not moved down, no knee bending (since 0.13.15 judged at the animation's own height, and an actor on the lap of a partner
  sitting on the seat doesn't count). A pelvis/chest (lying), knees (kneeling) or feet (standing on the furniture, since 0.13.2) that sank into the surface are lifted out, up to
  `fMaxLift`; partners touching a lifted body (lying on top, kneeling or crouching on the furniture) go up with it (`bLiftPartners`,
  since 0.13.1). Per type settings are `furniture` in `anchors.json` (walls are not measured).
- **Arm IK** (`[ArmIK]`): touching hands (groping breasts/butt, stroking the head, holding, fingering,
  handjob, ...) are bent so the palm reaches the partner's body part the way it would at reference
  height. The hand keeps its animated angle; the elbow swivels and the upper body leans a little to
  keep the wrist natural. Hand rules are in `anchors.json` (`handTargets`, `handActions`).
  Arms whose worn meshes can't follow a bent arm (the vanilla male body, vanilla hands, many vanilla
  outfits) are left as animated (`bSkipUnfollowableMeshes`); with PPA (Penetration Physics) installed,
  handjob hands aim at the shaft like without it, and PPA bends the shaft into the gripping hand.
  Since 0.12.0, moving an actor with OStim's alignment menu (or SexLab's position adjust) no longer
  makes touching hands let go: they follow the partner as far as `fMaxShift` allows, also when OStim
  re-applies a saved alignment on a later visit of the stage (`bFollowManualMove`).
  Since 0.13.14, a hand resting on the actor's own knee or leg follows it when the leg IK bends or
  straightens the knees (`bFollowOwnLegs`; not in VR).
  Since 0.13.20, holding a leg (`holdingleg`, e.g. OStim missionary) reaches anywhere from the thigh to the shin, where the hands really are; before, the thigh was out of reach and the hands stayed inside a shorter partner's legs.
- **Neck IK** (`[NeckIK]`, since 0.10.0): when the body offset can't line up a mouth with its target
  (a kiss during sex, where the hips come first), the neck and head turn so the mouth reaches it
  (Neck a part, Head the rest, at most `fMaxAngle`, default 30 degrees). A kiss is shared, the taller
  actor bending more. Kissing only by default; `bAllMouthRules = 1` adds oral, nipples and neck kisses.
  Disabled for fixed creatures and for the player in VR (unless `[VR] bMovePlayer = 1`). Actors on the floor are turned when they sit up (head
  `fUprightHeight` above the pelvis) or lie face down over the partner with the head off the floor
  (`fFaceDown`, `fHeadRestHeight`); lying on the back, side or front with the head down, the head is left alone.
  Since 0.13.20, a mouth on a penis is turned so the lips go onto the shaft (`fLipDrop`: how far below the head's mouth point the shaft passes; menu: *Oral: shaft below the mouth point*); how deep follows the animation. Before, a shorter actor's head kept the animation's distance and the penis hit her chin.

## Requirements

- Skyrim SE 1.5.97 / AE 1.6.x / 1.7.x, or Skyrim VR 1.4.15 (experimental, see Compatibility)
- SKSE64 (VR: SKSEVR)
- Address Library for SKSE Plugins (VR: VR Address Library for SKSEVR)
- OStim Standalone 7.3.5 or newer, 7.5+ recommended (VR: OStim Standalone VR on top of it). On 7.3.5, furniture detection and the test-scene start buttons are not available, and furniture scenes are aligned like floor scenes.
- XPMSE or a compatible skeleton (standard bone names)
- Optional: SKSE Menu Framework, for the in-game settings page (VR: plus ImGui VR Helper)
- Optional, for creature scenes: OCreatures, with creature skeletons that have genital bones (e.g. BakaFactory Animated Beasts Cocks / MNC)
- Keep OStim's **"Disable Scaling"** on (this mod is for keeping the height difference).
- For SexLab scenes (optional): SexLab Framework 1.63 (SE 1.5.97) or 1.66 (AE), or SexLab P+ 2.x with SLSB-converted animation packs (P+ 2.16 or newer for per-position role tags; on older P+ such as 2.15 the rules come from stage tags). Keep SexLab's **"Disable Scaling"** on (on 1.66 that's the default; on 1.63 and P+ check it in the MCM) and, on 1.63/1.66, **"Even Actors Height"** off. OStim isn't needed for SexLab scenes, and either framework can be installed alone.
- For Flower Girls scenes (optional, experimental): Flower Girls SE 3.x (tested with 3.0.2) with its animations generated by Pandora/Nemesis/FNIS. Turn off Flower Girls' MCM **"Scale actors"** (console: `set dxUseScaling to 0`), or Flower Girls itself evens out the heights.
- SexLab P+ refuses actors shorter than `fMinScale` in `SKSE/Plugins/SexLab.ini` (default 0.88, not in the MCM; the actor's scale times its skeleton scale). If a short character can't start scenes (Papyrus log: `Error Code: -11`), lower it, e.g. to 0.5.

## Settings

**In-game menu (optional):** with [SKSE Menu Framework](https://www.nexusmods.com/skyrimspecialedition/mods/120352) installed, open its Mod Control Panel → *OStim Anchor Align*. Every option can be changed live, the pause hotkey can be bound by pressing it, and the menu language can be English, Japanese or a translation file. Changes are saved to the INI. The menu has four pages: *1. Basic* (on/off of each feature and the settings most people change), *2. Running scenes*, *3. Advanced* (fine-tuning, one closed heading per feature) and *4. Exceptions & tests* (switches for particular animations or bodies, the test scene, log and reset). Page names follow the menu language (SKSE Menu Framework 3 renames them). To translate the menu, copy `SKSE/Plugins/OStimAnchorAlign/lang/_template.json`, fill in the strings and set `gameLanguage` (non-Latin scripts need the matching font option in SKSE Menu Framework).

**Running scenes (manual override, since 0.12.6):** on the menu page *2. Running scenes*, each running OStim/SexLab scene is listed with its actors (pose, height, offset) and the rules in use. Per actor you can choose *Auto*, *Stays in place* (never moved; hands and neck still reach) or *Takes the whole correction* (moves for everyone, also up and down, even if that lifts its feet or pushes them into the floor; the others stay). *Hands* (since 0.13.5): *As animated* turns the arm IK off for that actor in that scene, for scenes where a bent arm goes into a body; it is remembered with the rest. *Pose* (since 0.13.6) sets the actor's pose by hand (Standing / Kneeling / Lying or sitting / Lifted) instead of reading it from the bone heights, which can come out differently with the actors' heights in the same scene; the pose decides which way that actor may move. Also remembered with the rest. *Legs* and *Neck* (since 0.13.7): *As animated* turns the leg IK / neck IK off for that actor in that scene. Without leg IK the actor is handled as with leg IK off on page *1. Basic* (a standing actor is not lowered by bending the knees and stays at floor height, so a height gap is left to the neck); without neck IK the head eases back to the animation and a kissing partner bends alone. Also remembered with the rest (`noLegIK` / `noNeckIK` in `overrides.json`). *No correction in this scene* turns everything off for that scene only, unlike the pause hotkey. *Remember for this animation* saves the choice in `SKSE/Plugins/OStimAnchorAlign/overrides.json` (with MO2: in overwrite), per SexLab animation (all stages) or OStim scene id, by position. *Remember only for these heights* (since 0.12.7) saves it for that animation and the actors' height combination only (skeleton scale × 100 per position, like OStim's alignment groups); with these heights it wins over the animation-wide entry, with other heights the animation-wide entry (if any) is used. `iMoveMode` mainly decides the sideways split; up and down follow the poses, so use this when the automatic choice moves the wrong actor.

**Pause hotkey:** default **Left Shift + Pause** pauses/resumes all corrections. While paused (or when there is nothing to correct) the skeleton is left completely untouched, e.g. for posing with other tools.

**Hands on breasts:** `fBreastUp` / `fBreastForward` under `[ArmIK]` move the hands up/down and forward/back (default 3 up). Raise them for bodies with bigger breasts than the animation expects.

**Creatures:** with `[Creatures] bEnabled = 1` (default) scenes with creatures are aligned too. The creature stays where the animation puts it; the human actors adapt to it (body, legs, hands). **Two-legged creatures** (since 0.13.18, off by default): with `[Creatures] bBipedIK = 1` (menu: 3. Advanced > Creatures > Biped IK), giants, trolls, werewolves, lurkers, rieklings and other creatures whose skeleton has two legs, pelvis, chest, neck and head share the height correction like a human actor and use leg, arm and neck IK. Other skeletons, and creatures the player controls, stay fixed. Takes effect from the next scene. Contributed by Unitek1. A creature counts as the size its animations were made for (`iHeightMode = 0`); `iHeightMode = 1` uses its measured skeleton scale instead. Creature bone names can be extended in `anchors.json` (`creatureBones`, `creatureHandTargets`).

In SexLab scenes with such a two-legged creature, the distance within which a guessed contact counts as real grows with the creature's leg length (40 % of it, at most 55; never below `[SexLab] fContactDistance`), because big creatures' parts sit further apart than a human's.

**SexLab (experimental):** SexLab only tags whole animations (Vaginal, Oral, Kissing, Handjob…) and doesn't say who does what in which stage. With `[SexLab] bEnabled = 1` (default) the rules are guessed from the tags and the genders of the positions (`sexlabTags` in `anchors.json`). Each guess is tried for every pair of actors, and only the pairing whose body parts the animation really brings together (within `fContactDistance` at reference height, default 20) is used, per stage. `bHandRules = 0` turns off arm IK for hand tags. SexLab animations carry no heights, so animations made for a height difference (Petite packs: small actor 0.8, partner 1.0) would be corrected twice; scenes with a tag listed in `sSkipHeightTags` (default `petite`, since 0.12.1) keep the actors' own heights as the reference: no height alignment there (hands, floor and furniture still work), while other scenes running at the same time are aligned as usual. No ESP is needed: the plugin reads SexLab's thread scripts directly when SexLab sends its stage events.

**SexLab P+:** P+ scenes carry role tags per position and stage (`aVaginal` = penetrates, `pVaginal` = is penetrated, `bKissing`, `aOral`/`pOral`, ...), so on P+ the rules come from who does what (`sexlabPositionTags` in `anchors.json`) instead of being guessed; the nearest-contact check still applies. Stages without role tags fall back to the stage's tags. P+ keeps the scene state in its DLL, so the plugin asks for it through Papyrus calls (a frame or two later) and re-checks running scenes every 0.4 s, because P+ announces a new stage before it switches to it.

**Flower Girls (experimental, since 0.13.20):** Flower Girls has no framework API and says nothing about its scenes except the animation names it plays (`Dx_<animation>_A<actor>_S<stage>`). With `[FlowerGirls] bEnabled = 1` (default) the plugin catches those animation events, groups the actors that play the same animation and stage into one scene, and guesses the kind of contact from the animation name (Blowjob, Cunni, Kissing, Doggy, 69, anal ...; two-actor animations with no known word count as vaginal; solo ones get no rules). From there it is handled like a SexLab scene, including `[SexLab]` `bHandRules`, `fContactDistance` and `sSkipHeightTags`: only the pairing whose body parts the animation really brings together is used, per stage. `flowerGirlsGroups` in `anchors.json` sets the tags of an animation by hand (`"cunni_1": "cunnilingus"`). It only runs while `FlowerGirls SE.esm` is loaded. Scenes show as *Flower Girls* on the page *2. Running scenes*; overrides are remembered as `flowergirls:<animation>`.

**Test scene:** the menu's *Test scene* section (page *4. Exceptions & tests*) spawns a peaceful creature in front of you and starts an OStim or SexLab scene with it, and removes it afterwards. *Start on furniture* starts the OStim scene on the furniture under the crosshair (else the nearest one within ~10 m). The partner is the actor selected in the console, else the actor under the crosshair, else the creature spawned last, else the nearest creature, else the nearest NPC. For SexLab you can load the animations (P+: the scenes that fit you and the partner) and pick one by name or tag. Useful for checking creature scenes without finding a partner. *Start this OStim scene* starts OStim directly at a scene id (the scene file name without `.json`; presets for kisses during sex), with the male in the male slot; if OStim navigates away right after the start, the plugin stops auto mode and warps back.

`SKSE/Plugins/OStimAnchorAlign.ini` is re-read on every scene change, so you can edit it in game.
The log is `Documents/My Games/Skyrim Special Edition/SKSE/OStimAnchorAlign.log` (VR: `Documents/My Games/Skyrim VR/SKSE/OStimAnchorAlign.log`).

## Troubleshooting

- When reporting a problem, send the log right after the session where it happened (it is overwritten on every game start), the scene or animation and stage, what you saw (a screenshot helps a lot), and whether it also happens with `bEnabled = 0` under `[General]` or with the pause hotkey. Since 0.9.2 the log starts with your setup (game runtime, SKSE, framework versions, loaded SKSE plugins, body / skeleton related plugin files, settings) and lists each actor (name, race, scale, skeleton, missing anchor bones), so you don't need to describe your load order. Set `bVerboseLog = 1` under `[Debug]` for a more detailed log.
- Since 0.5.0 the per-frame work runs in the game's main loop. If that causes problems on your game version, `iUpdateHook = 0` under `[Debug]` switches back to the old method (0.4.0 and earlier). The plugin also falls back to it on its own if the main-loop hook can't be installed.

## Compatibility

- **PPA - Procedural Penis Animations**: tested and recommended. Anchor Align brings the hips together, and PPA does the final penis bending. Since 0.10.3, with PPA loaded, the penis is measured from its base bone, which PPA doesn't bend (`[PPA] bPenisBase`), and penis rules guessed for SexLab only use the hole PPA set or confirmed (`[PPA] bFollowTargets`; since 0.13.12 a confirmed contact only chooses between holes the animation's tags allow).
- **NSFW Scene Tilt** (since 0.11.0): when NST (4.0+) tilts a player scene onto a slope, Anchor Align aligns inside NST's tilted stage and hands its offset to NST through NST's Stage API, so the two no longer overwrite each other. Furniture surface probes are skipped while a scene is tilted; `bKeepFeetOnFloor` then takes the stage (the scene center's height) as the floor instead of probing (since 0.13.4). `[NST] bEnabled = 0` ignores NST's stage. Tested on AE 1.6.1170 with NST 4.0.1 (OStim standing kiss on 6.5° and 25.7° slopes, SexLab P+ 2.18.1 Billyy kissing on 25.7°). How the actors lean on steep slopes is NST's own design; whether to use NST is up to you.
- **Open Shaders snow terrain deformation** and other mods that move the skeleton's `NPC` node: work together on SE/AE since 0.13.8 (before, actors could sink deep into snowy ground and stay there; found and tested by accher). Since 0.13.9 Anchor Align writes the `NPC` node and moves an actor to `NPC Root` only when another mod keeps rewriting its `NPC` node, so PPA still sees the correction. In VR Anchor Align always writes the `NPC` node.
- **GT-Soft Body / CBPC / SMP physics**: tested. Physics follows the corrected pose.
- **Fabulous Poser** and other skeleton editors: since 0.5.0 everything runs on the main thread in a fixed order, which should stop jitter and snapping back (untested with Fabulous Poser). The pause hotkey turns all corrections off.
- **SLHandGuard**: with its `SizeFix` and `IncludePlayer` settings on, hands can end up far away from the partner even where little alignment is needed. Setting `SizeFix=0` and `IncludePlayer=0` in SLHandGuard's settings solved it for a user (reported by maxwell9999999999999).
- **OStim Alignment Heel Fix**: not needed since 0.5.0. Running both would probably correct heels twice; if you keep it, set `bHeelAware = 0` and `bRestoreHeels = 0`.
- **SexLab** (experimental): SexLab Framework 1.66 since 0.7.0 (rules guessed from animation tags, so less precise than with OStim; stages without fitting tags are left alone; tested in game with Billyy packs; SexLab 1.63 on SE 1.5.97 tested with 0.10.2 (doggy style and standing from behind)), SexLab P+ since 0.8.0 (rules from position role tags; tested in game with P+ 2.18.1 and Billyy 10.4 SLSB conversions, 2-actor human scenes; a user confirmed 0.9.3 on P+ 2.15.6, where the rules come from stage tags because 2.15 has no position role tags; 3P and creature scenes on P+ are untested). On P+, mods that replace `sslActorAlias.pex` with an SLSO build break P+'s scene start.
- Tested on AE 1.6.1170, XPMSE, OStim Standalone 7.5.1b; reported working on 1.7.104 by a user, and in VR with OStim Standalone 7.3.5 by a user. OARE Size Difference (scenes made for a height difference) confirmed fixed with 0.9.4 by a user. Not tested: SE 1.5.97, skeletons other than XPMSE. Creature scenes were tested with wolf, horse and Falmer (OCreatures 1.4, BakaFactory skeletons); others are untested.
- **Flower Girls SE** (experimental, 0.13.20): tested with Flower Girls SE 3.0.2 on AE 1.6.1170 (Pandora), 2-actor scenes with a female player (kissing, `cunni_1`, `milky_cunnilingus1`). 3-actor and creature scenes are untested.
- Group-scene fallback (`bGroupFallback`, 0.13.19): Open Animations 3PP "3P Standing Rear Sex F2 Hold F1" in OStim on AE 1.6.1170. Scenes with four or more actors are untested.
- Two-legged creature IK (`bBipedIK`, 0.13.18): troll and werewolf in OStim on AE 1.6.1170; werewolf, giant, lurker and riekling in SexLab with PPA (tested by Unitek1). Not tested in VR or on SE 1.5.97 / AE 1.7.104.
- **Skyrim VR (experimental, since 0.6.1)**: the same DLL works on VR 1.4.15 with OStim Standalone VR. Confirmed: it loads and runs every frame on the main thread, and a first in-game test by a user looks right. Since 0.11.1 the VR player is measured from the visible skeleton (`NPC Root`) instead of the headset-driven 3D root, and by default the player is never moved: only the partner is aligned. Leg IK in VR (`[VR] bLegIK`) is off by default; since 0.12.4 the legs are bent after the animation update, so with `bLegIK = 1` the knee bend shows in live play and standing height differences are corrected. Since 0.12.5 `[VR] bMovePlayer = 1` (experimental, off by default) moves the player too, through VRIK's locked body position. It needs VRIK build 80123+ with `lockPosition = 2` during the scene, which SexLab P+'s VR patch sets; otherwise (possibly with OStim VR) the player stays in place and the log says why. It moves your body, not your view, which some players find uncomfortable. Tested by users with VRIK, HIGGS and SexLab P+ 2.19.0 (VR patch); Since 0.13.3 `bMovePlayer = 1` also gives the player the arm, neck and leg IK. VR leg IK and `bMovePlayer` were tested by unitek1 with SexLab P+ only. Keep OStim's **Disable Scaling ON** in VR too, or OStim rescales the actors anyway. The in-game menu works in VR with SKSE Menu Framework (which needs ImGui VR Helper there). Still little tested, especially scenes with the player. Reports (log + stage name) are very welcome.

## Limits

- Arms that can't reach stop fully extended. Fingers keep their animated shape.
- Furniture: only bones are moved, so thighs or arms can still clip into armrests or headboards a little, and furniture whose
  collision differs a lot from its mesh can still look off. A seat placed under a table can't be fixed (lifting would push the
  body into the table top). Tested with vanilla beds, chairs, benches and wardrobes (walls); tables and modded furniture are untested.
- With several conflicting rules the result is a weighted compromise.
- If you already hand-aligned a scene for a given height combination in OStim's alignment menu,
  the corrections add up. Reset that alignment, or lower `fStrength`.
- Height is taken from the skeleton's overall scale. Proportion changes (e.g. longer legs at the same
  overall scale via Mu Skeleton Editor) aren't counted as a height difference, so some offset may remain.

## Building

You need:

- Visual Studio 2022 (built with MSVC 14.44) with *Desktop development with C++*, including the C++ CMake tools (CMake and Ninja)
- Git
- CommonLibSSE-NG: [alandtse's fork](https://github.com/alandtse/CommonLibVR), branch `ng`, version 12.2.0 (commit `67b201b6f`); other forks or older versions may not compile
- [vcpkg](https://github.com/microsoft/vcpkg): a full clone (not `--depth 1`); the library versions are pinned in `vcpkg.json`

Open *x64 Native Tools Command Prompt for VS 2022* and run (change `Community` if you have another edition):

```bat
mkdir C:\skse
cd /d C:\skse

git clone https://github.com/microsoft/vcpkg.git
call vcpkg\bootstrap-vcpkg.bat

git clone -b ng https://github.com/alandtse/CommonLibVR.git
git -C CommonLibVR checkout 67b201b6fe45241ac5c1e4630ecf847523775b66
git -C CommonLibVR submodule update --init --recursive

git clone https://github.com/BluishCat/OStimAnchorAlign.git

set VCPKG_ROOT=C:\skse\vcpkg
set COMMONLIB_SSE_FOLDER=C:\skse\CommonLibVR
set VCPKG_VISUAL_STUDIO_PATH=C:\Program Files\Microsoft Visual Studio\2022\Community
set PATH=%VCPKG_VISUAL_STUDIO_PATH%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin;%VCPKG_VISUAL_STUDIO_PATH%\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja;%PATH%

cd OStimAnchorAlign
cmake --preset release
cmake --build build/release
```

The result is `build\release\OStimAnchorAlign.dll`. To test it, replace the DLL (and the `.pdb`) in the installed mod.

- The `set` lines only last for that window. Run them after opening the VS prompt, because it sets its own `VCPKG_ROOT`.
- With a newer Visual Studio installed too, vcpkg may pick it and fail on fmt; `VCPKG_VISUAL_STUDIO_PATH` prevents that.
- After a failed attempt, delete the `build` folder before running cmake again.

## Changelog

- **0.13.24**: Standing on a bed whose top is higher than OStim's marker (modded beds): the actors no longer go on tiptoe through the mattress. The lift onto the bed top was counted as a tiptoe rise, so the heels came up and the balls of the feet went down to the floor under the mattress; tiptoe now starts from the bed top. Stage switches: a stage already seen in the running scene starts from its last offsets the moment it is entered (then it is measured again), instead of keeping the previous stage's offsets until the new one is measured and then sliding over. OStim goes back and forth between the same stages a lot, so on beds the lift no longer changes late on every switch. Reported by Berkman13.
- **0.13.23**: Kneeling kiss on a bed: the actors no longer bob up and down or float above the bed. While the taller kneeler sat back, the mod kept measuring how far to lift her out of the mattress from her own lowered knees, so the lift grew with every thrust and was passed on to everyone in the scene; the lift is now kept as it was when she started to sit back. Standing vaginal and anal sex: the shorter actor now rises on tiptoe as in a kiss, so the taller one bends less ([LegIK] bTiptoeSex, on by default; menu: Leg IK > Tiptoe in standing sex too). Test scene: "Start on furniture" takes the 3rd actor along. Reported by SanuraG.
- **0.13.22**: Kneeling kiss: the faces now meet. When the taller kneeler sits back, the upper body leans forward exactly far enough to bring the head forward by as much as the hips went back; before, a torso already leaning toward the partner came only about half the way and the faces stayed apart. Actors on all fours no longer spread their feet (the legs switched between spread and closed with every thrust). Both reported by SanuraG.
- **0.13.21**: Kneeling kiss: a taller kneeler whose only contact is a kiss (or another mouth contact) now comes down to a shorter kneeling partner, sitting back toward the heels with the knees planted and leaning the upper body forward ([LegIK] fKneelSink, 12 x scale, 0 = off; menu: Leg IK > Kneeling kiss: max lowering). Before, the taller one stayed upright (Open Animations 3PP "3P Back And Kissing", reported by SanuraG).
- **0.13.20**: Experimental support for **Flower Girls SE** 3.x: its scenes are found from the animations it plays, the contact is guessed from the animation name and aligned like a SexLab scene ([FlowerGirls] bEnabled; `flowerGirlsGroups` in anchors.json). Two actors lying (oral while both lie, 69): each may now leave the floor a little to meet the other ([LegIK] fLyingMeet); with a big height gap the mouth stayed above the part. 69 with a height difference: the mouth on the penis wins, so the penis no longer goes down her throat. Oral: the lips go onto the shaft ([NeckIK] fLipDrop), so a shorter actor's chin no longer takes the penis. Holding a leg (OStim missionary): the hands reach thigh to shin and no longer stay inside a shorter partner's legs. Group-scene fallback: the chosen pair no longer flips on frames without rules. New optional key `[General] iMarkKey` (off by default) writes a MARK line with the running stages to the log, for pointing at a moment in a report.
- **0.13.19**: Scenes with three or more actors: when the scene file declares nothing between one actor and the others (e.g. Open Animations 3PP "3P Standing Rear Sex F2 Hold F1": the third woman is only leaned on), that actor got no correction and a taller one stood upright. Such an actor now keeps her nearest body contact from the animation (head, chest, hips or hands) at the reference-height relation, so she bends down too ([General] bGroupFallback, menu: Align actors a group scene leaves out). Test menu: the console-selected actor can be set as the third actor for 3-actor scene ids. Reported by SanuraG.
- **0.13.18**: New, off by default: two-legged creatures (giants, trolls, werewolves, lurkers, rieklings ...) can share the height correction and use leg, arm and neck IK instead of staying fixed ([Creatures] bBipedIK = 1; menu: 3. Advanced > Creatures > Biped IK). In SexLab scenes with such a creature, the contact distance grows with the creature's leg length. Contributed by Unitek1.
- **0.13.17**: With NSFW Scene Tilt, a lying scene started directly (e.g. OAR "Missionary Hug Kiss") could stay uncorrected for the whole stage while the player wore heels: OStim takes the heels off, NST then lets go of the player until the next scene change, and Anchor Align kept waiting for it. After 1 second Anchor Align now aligns that actor itself and hands it back to NST at the next scene change.
- **0.13.16**: OStim's default standing stages that only declare hands on the partner (Standing Holding, Holding From Behind, Spank: no body contact) got no height correction, so a taller actor stood upright over a shorter partner and only the arms reached down. They now keep the chests together as in an embrace, so the taller actor bends down (`[General] bHoldFallback`, menu: *Align standing holds without body contact*). OStim's `hug` action (Standing Hug and many other scenes) was missing from the rules and is aligned now (chest to chest). Reported by SanuraG.
- **0.13.15**: chair scenes with a shorter actor on the lap (e.g. Billyy "Chair Rev Lotus"): no more rubber-banding or floating. Whether a pelvis rests on the seat is now judged at the animation's own height instead of the actor's scale (a short actor bouncing on the lap came close to the seat on every stroke and flipped between sitting and standing), an actor straddling a partner who sits on the seat counts as on the lap, and a back rest under a leaning chest no longer lifts the body. Test scene: "Warp to it" also stops OStim's auto mode. Reported by SanuraG.
- **0.13.14**: hands resting on the actor's own knees or legs now follow them. When the leg IK changes how far the knees bend (high heels, height difference), the hands used to stay with the upper body, so the knees went through them (e.g. OARE "Cowgirl Squatting Let Go" with heels). Hands touching a partner work as before. On by default: `[ArmIK] bFollowOwnLegs` (menu: "Hands on own knees follow them"). Not in Skyrim VR yet. Reported by L44keri.
- **0.13.13**: oral scenes with a taller partner sitting or kneeling: the standing actor now also rises on tiptoe (knees first, then the heels), as in kisses. The partner can't come down there, and straightening the knees alone gave little height or none, so the mouth stayed too high. Up to `[LegIK] fTiptoeMax` (menu: "Kiss / oral: max tiptoe") and what the legs and feet can reach; not with high heels. Reported by SanuraG.
- **0.13.12**: fix: with PPA (Penetration Physics), a SexLab / SexLab P+ stage could get no height correction ("0 rules" in the log): when PPA detected contact with a hole that the animation's tags don't include, the stage's only penis rule was dropped. A contact PPA detects by itself now only chooses between holes the tags allow; a target set in PPA (its menu or tags) still decides. The "candidates in use" log line now says why a rule was not used. Reported by Unitek1.
- **0.13.11**: fix: when a stage was announced but its animation didn't start (OStim, entering a scene right after a menu hub: the actors keep standing apart), the idle pose was measured, so an actor was lowered while standing apart and the wrong offset stayed after the animation started. Now nothing is corrected while the parts that should touch are far apart (`[General] fApartDistance`, default 40, 0 = off), and the stage is measured once the actors have come together. Creature scenes are not affected.
- **0.13.10**: fix: creature scenes were skipped with "actor 0 has no 'NPC' node" when the creature's skeleton has no `NPC` node (vanilla, More Nasty Critters and OCreatures falmer/wolf/dog skeletons; there `NPC Root [Root]` hangs under `_` or `Canine_`). Anchor Align now uses the parent of `NPC Root [Root]` in that case. Reported by Unitek1.
- **0.13.9**: fix: since 0.13.8, PPA (Penetration Physics) could miss the hole: 0.13.8 wrote the height correction into `NPC Root`, which the animation overwrites every frame, so PPA read the skeleton before the correction. The correction goes into the `NPC` node again (as up to 0.13.7), so PPA and other mods that read the skeleton see the aligned pose. Only when another mod keeps rewriting an actor's `NPC` node (5 frames in a row, e.g. Open Shaders' snow terrain deformation) does that actor switch to `NPC Root`, so the 0.13.8 sinking fix stays (SE/AE; VR always uses the `NPC` node). New `[Debug] iWriteNode` (0 auto, 1 `NPC` node, 2 `NPC Root`). Reported by merrorlagi.
- **0.13.8**: fixes actors sinking deep into outdoor ground (and staying there after the scene) when another mod also moves the skeleton's `NPC` node, such as Open Shaders' snow terrain deformation, which lowers characters into the snow. Both mods took the other's change as their own starting point every frame, so the offsets piled up. On SE/AE the correction is now written to `NPC Root` instead, which no other mod edits (VR unchanged). A warning is logged if the `NPC` node ever ends up far from the actor, and the verbose log shows the skeleton's node positions. Reported and tested by accher.
- **0.13.7**: leg IK and neck IK can be turned off per actor in a running scene: menu page *2. Running scenes*, *Legs* and *Neck* > *As animated* under each actor (next to *Hands*). Without leg IK the actor is handled as with leg IK off (stays at floor height, no knee bend, no tiptoe); without neck IK the head eases back to the animation and a kissing partner bends alone. Saved in `overrides.json` with the rest of the override when Remember is ticked.
- **0.13.6**: an actor's pose can be set by hand per running scene: menu page *2. Running scenes*, *Pose* under each actor (Standing / Kneeling / Lying or sitting / Lifted). Otherwise the pose is read from bone heights scaled by the actor's height, so the same scene could be classed differently with other heights; the pose decides which way the actor may move (standing only goes down, lying is not moved up or down, lifted takes the height difference). Saved in `overrides.json` with the rest of the override when Remember is ticked. The test-scene buttons stay greyed out until a scene id is chosen. Requested by merrorlagi.
- **0.13.5**: an actor's arm IK can be turned off per running scene: menu page *2. Running scenes*, *Hands* > *As animated* under each actor. The hands ease back to the animation; it is saved in `overrides.json` with the rest of the override when Remember is ticked. For scenes where a bent arm goes into a body. Requested by merrorlagi.
- **0.13.4**: an actor raised with OStim's alignment menu (or SexLab's position adjust) reaches down to the floor on tiptoe instead of floating: the floor below the planted feet is found and the heels come up, up to `[LegIK] fTiptoeMax` (raised further, the feet leave the floor). Part of `bKeepFeetOnFloor`, which now works both ways. With NSFW Scene Tilt, `bKeepFeetOnFloor` (raised and lowered) now works on the tilted stage too, taking the scene center's height as the floor. Requested by accountfor4ktextinagame.
- **0.13.3**: Skyrim VR: with `[VR] bMovePlayer = 1` the player also gets the arm/hand IK, neck IK, leg IK, kiss tiptoe and knee rise, each following its own setting (VRIK or SexLab P+ hand/head tracking may still override the arms and head). With `bMovePlayer = 0` (default) and on SE/AE nothing changes. Contributed and tested by unitek1 (PR #4).
- **0.13.2**: standing scenes on a bed no longer sink the feet into it: actors standing or crouching on the furniture are lifted onto its top too, and two standing actors still align their heights from there. The surface probe finds a mattress that a foot or pelvis sank into, and a stage is sampled again when a pose class or lift changes while it is measured. Reported by Berkman13.
- **0.13.1**: fixes the player sinking into the bed: partners touching a body that is lifted out of a bed, seat or table top (lying on top, kneeling or crouching on it) go up with it (`[Furniture] bLiftPartners`). A pose left over from the previous stage right after a scene change (lying, kneeling) now makes the stage be measured again. Reported by Berkman13.
- **0.13.0**: the menu is split into four pages: *1. Basic* (everyday settings), *2. Running scenes*, *3. Advanced* (fine-tuning, closed headings) and *4. Exceptions & tests*. Page names follow the menu language. No settings or INI keys changed.
- **0.12.8**: fixes a CTD in OStim auto mode on furniture (double bed): the scene listener no longer asks the game for reference handles on OStim's worker thread; it records form ids and the handles are made on the main thread. Reported by GennyWoo.
- **0.12.7**: manual override can be remembered per height combination (menu: *Running scenes* → *Remember only for these heights*), like OStim's alignment: `overrides.json` key `<animation>@<heights>` (skeleton scale × 100 per position), looked up before the animation-wide entry, which stays the fallback for other heights. Requested by merrorlagi.
- **0.12.6**: manual override per running scene (menu: *Running scenes*): per actor *Auto* / *Stays in place* / *Takes the whole correction*, *No correction in this scene*, the rules in use, and *Remember for this animation* (`overrides.json`, per SexLab animation or OStim scene id). The *Who moves* help and the `iMoveMode` comment now say that it mainly decides the sideways split. Requested by Hatcher36.
- **0.12.5**: princess carry (one actor held off the floor by a standing partner; `[General] bCarryFallback`, menu: *Align carried actors in stages without contact*). Stages with no contact at all (OARE Princess Carry Embrace / HandOnFace declare no actions) got no correction, so a taller carried actor floated above a shorter carrier's arms; the carried body is now aligned to the carrier's forearms and hands. In stages whose only contact is a kiss (Princess Carry Kiss / NeckKiss) the carried actor was pulled down to the shorter carrier's mouth and his arms went into her; she now keeps the arms' height and the neck IK closes the kiss. The carrier's hands reach around the back and under the knees with the arm IK (without leaning, so the kiss stays), so they don't sink into a bigger body. Test scene presets for these stages. Reported by SanuraG. Also a known issue note for SLHandGuard (`SizeFix=0` / `IncludePlayer=0`) and a startup log warning when it is loaded (reported by maxwell9999999999999). Skyrim VR: optional player alignment through VRIK (`[VR] bMovePlayer`, experimental, off by default; needs VRIK `lockPosition = 2`, which SexLab P+'s VR patch sets during scenes; tested with SexLab P+ only; #3 by unitek1).
- **0.12.4**: fixed an intermittent crash (`std::bad_function_call` in OStim's `Thread::ChangeNode`) during OStim scene changes, most likely when a scene changes through Papyrus `WarpTo` while it ends. The OStim listeners now only copy the scene data and return; the work (settings, scene files, alignment) runs on the main thread on the next frame. The INI is re-read only when the file changed. Test scene: "Warp to it (Papyrus)" and "Warp and end at once" buttons. VR: NPC leg IK is applied after the post-animation callback (#2 by unitek1). Reported by AGMagyar.
- **0.12.3**: handjob also lowers the taller partner (body rule chest ↔ penis, weight 0.6, next to the arm IK): with a large height gap the arms alone had to reach up to the penis, so the hands floated far above the kneeling actor (~27 units with a 1.44 partner). Reported by maxwell9999999999999.
- **0.12.2**: wider stance: a lowered standing actor also spreads its feet outward instead of only bending the knees (`[LegIK] fSpreadShare` 0.4, `fSpreadMaxAngle` 20, `fSpreadMinDrop` 2; menu: Leg IK > Spread the feet). Keeps clear of the partners' feet and calves; off when one foot is lifted.
- **0.12.1**: a standing or squatting actor whose partner can't move up or down (lying on the floor, a creature) straightens the knees to go up, feet kept flat (`[LegIK] fStandRiseMax` 15, 0 = off; menu: Leg IK > Max rise toward a partner who can't move): a shorter actor squatting over a lying partner (cowgirl, e.g. Billyy Crab Under) sank into the hips because neither actor could go up. Reported by JayJeffJackson. The test scene button retries with the actors swapped when OStim refuses the order, and checks the scene id first (OStim crashed on an unknown id). Also: SexLab scenes with a tag in `[SexLab] sSkipHeightTags` (default `petite`; comma separated, empty = off) get no height alignment: Petite animations are made for the height difference already, and correcting it again put the taller actor far too low. Per scene, so other scenes running at the same time keep being aligned. Suggested by MalicoVuckovic.
- **0.12.0**: tiptoe: in a kiss between two standing actors the shorter one rises on tiptoe (knees straighten, heels come up, balls of the feet stay on the floor) and the taller one bends less (`[LegIK] fTiptoeMax` 8, `fTiptoeShare` 0.35; menu: Leg IK > Kiss: max tiptoe / shorter actor's share). How far is limited by what the legs and feet can carry (about 4 for a 0.82 partner of a 1.03 actor). Touching hands follow the partner when you move an actor with OStim's alignment menu (Y) or SexLab's position adjust, instead of letting go (`[ArmIK] bFollowManualMove`, menu: "Hands follow manual alignment"). OStim: the move is measured against the scene's own actor offsets, so saved alignments re-applied on a later visit count too; SexLab: moves made during the stage. Beyond `fMaxShift` the hand lets go as before.
- **0.11.2**: Skyrim VR: leg IK is off by default (`[VR] bLegIK = 0`), because the knee bend doesn't show during live play yet and the feet sank into the floor. When the VR player is lifted, the grounded partner may now go down (with VR leg IK on). All runtimes: OAA's stage clock and sampling stop while the game is paused by a menu, so a scene started from a pausing menu is no longer measured in the previous animation's pose (standing actors classed as lying/kneeling). Reported and tested by Unitek1.
- **0.11.1**: Skyrim VR fixes (reported and tested by Unitek1 with VRIK). The player is never moved in VR and is measured from the skeleton's `NPC Root` instead of the 3D root, which follows the headset; before, a standing player could be classed as kneeling or lying and the partner barely lowered. Leg IK now shows in VR: the legs are bent again in Main::Draw, right before drawing (new `[VR]` section, `bLegIK`, `iLegIKReapply`); without that hook leg IK stays off in VR. SE/AE unchanged.
- **0.11.0**: NSFW Scene Tilt support: when NST (4.0+) tilts a scene onto a slope, the alignment is solved inside NST's tilted stage and handed to NST through its Stage API instead of both mods writing the same skeleton node (`[NST] bEnabled`). Floor probes are skipped on a tilted stage. Without NST nothing changes. Tested on AE 1.6.1170 with NST 4.0.1 (OStim standing kiss on 6.5° and 25.7° slopes, SexLab P+ 2.18.1 Billyy kissing on 25.7°). Thanks to cashboxs for the Stage API.
- **0.10.5**: fix: with PPA, handjob hands didn't grip the shaft since 0.10.2 (the shaft stuck out of the side of the hand, usually to the right): the special PPA handling from 0.10.2 is removed and hands aim at the shaft bones again like 0.10.1; PPA still bends the shaft into the hand, and the hand and shaft no longer chase each other. `[ArmIK] bYieldPenisToPPA` is gone (ignored if still in your INI). Tested on AE 1.6.1170 with OStim + PPA (Billyy Femdom Handjob Standing).
- **0.10.4**: a standing actor lowered with OStim's alignment menu (or SexLab's position adjust) keeps its feet on the floor: the floor under the feet is probed and the leg IK bends the knees instead of letting the feet sink in, up to `fMaxDrop` together with the plugin's own lowering (`[LegIK] bKeepFeetOnFloor`, on by default; menu: Leg IK > Keep feet on the floor). Only the amount the actor was placed below its partner is made up for, so slopes and uneven ground look as before. Tested on AE 1.6.1170 with OStim on flat ground and on a slope.
- **0.10.3**: PPA (Penetration Physics) coexistence: penis rules guessed from SexLab tags or P+ roles only use the hole PPA set (its menu or tags) or confirmed contact with, so the alignment no longer pulls toward another hole (`[PPA] bFollowTargets`); with PPA loaded, the penis is measured from its base bone (`NPC GenitalsBase`), which PPA doesn't bend, also in OStim scenes (`[PPA] bPenisBase`). Both switches are on the SKSE Menu Framework page. Tested on AE 1.6.1170 with SexLab 1.66 and OStim. Menu translations from files (`lang/<name>.json`, picked automatically by game language or chosen in the menu; `_template.json` for translators).
- **0.10.2**: fix: arm IK stretched and tore the forearm and fingers on the vanilla male body, vanilla hands and many vanilla outfits (they skin the arm through bones arm IK can't move): such arms are now left as animated (`bSkipUnfollowableMeshes`); fix: with PPA (Penetration Physics), the penis wandered about during handjobs (arm IK and PPA chased each other): the hand now only moves onto the shaft line and PPA bends the shaft to it (`bYieldPenisToPPA`); fix: knees could turn inward in deep / reverse squats (0.10.1 discarded the animation's knee direction when it disagreed with the toes); a touching hand now either touches or follows the animation (no hand stopping halfway, e.g. at the neck; `fReleaseDistance`); the hand no longer keeps the animation's wrist twist (`fWristTwist`)
- **0.10.1**: fix: a lowered standing actor's knees could stay bent backward for the whole stage (the 0.10.0 knee fix looked for the wrong toe bone name and fell back to the actor's facing, which OStim can turn away from the body; reported with an Amorous Adventures standing kiss)
- **0.10.0**: neck IK (`[NeckIK]`, menu: *Neck IK*): the neck and head turn so mouths meet where the body offset can't line them up (kisses during sex; standing, sitting and missionary kisses tested); fix: the knee of a lowered standing actor could flip backward for a moment when squatting down or standing up; test scene: start OStim directly at a scene id; OStim 7.3.5 listed as supported (confirmed in VR by a user)
- **0.9.4**: OStim scenes made for a height difference keep it: the per-actor `"scale"` in the scene file (e.g. OARE Size Difference, 0.833) is used as the reference height (`bSceneScale`, menu: *Respect heights set by the scene*); scenes that give the male 1.03 (most OARE scenes) now also lower a 1.0-scaled partner slightly, which matches what OStim intends; set `bSceneScale = 0` for the old behaviour
- **0.9.3**: fix: on SexLab P+ older than 2.16 (e.g. 2.15.x) every SexLab scene start crashed the game, because the plugin called a P+ function (`SexLabRegistry.GetPositionTags`) those versions don't have; Papyrus functions are now looked up before they are called, and missing ones are skipped with a warning in the log (rules then come from stage tags)
- **0.9.2**: better logs for reports: the log starts with the setup (game runtime, SKSE, versions of OStim / SexLab / RaceMenu / TNG / OBody and similar DLLs, all loaded SKSE plugins, body / skeleton / scene related plugin files, custom skeleton, settings; settings are logged again when changed) and lists each actor when a scene starts (name, player, race, sex, scale, skeleton, anchor bones that fell back or are missing); README: what to send with a report
- **0.9.1**: safety fix: the plugin never writes invalid (NaN / infinite) values into the skeleton, so a broken bone or a degenerate hand target can no longer make an actor's hands or body vanish; such cases keep the animated pose and are logged once (`non-finite ...` warning in `OStimAnchorAlign.log`)
- **0.9.0**: furniture scenes (OStim): beds, chairs, benches, tables and walls are recognized and the surface under the body is measured with the game's collision; actors sitting or lying on a seat / bed / table are no longer pushed into it or knee-bent, sunk bodies and knees are lifted out; `[Furniture]` settings and menu section, per-type settings in `anchors.json` (`furniture`), *Start on furniture* in the test scene
- **0.8.0**: SexLab P+ 2.x support (experimental): role rules from P+ position tags (`sexlabPositionTags` in `anchors.json`), stage-tag fallback, stage re-check every 0.4 s, P+ scene list and start in the test scene; test-scene partner can also be the actor under the crosshair or the nearest NPC
- **0.7.2**: mouth rules (kissing, blowjob, cunnilingus, ...) are aligned at the mouth instead of the head bone at the neck, which fixes kisses drifting apart in some stages; nipple sucking/licking is aligned at the breast instead of the spine, which removes the gap between mouth and breast with a smaller partner
- **0.7.0**: SexLab Framework support (experimental): rules guessed from animation tags and position genders, nearest-contact selection per stage (each body part in at most one rule), `[SexLab]` settings and menu section, SexLab test scene with an animation picker

- **0.6.1**: Skyrim VR support (experimental): one DLL for SE, AE and VR; no changes for SE/AE
- **0.6.0**: creature scene support (the creature stays put, humans adapt; built-in bone names for vanilla creature skeletons and BakaFactory / MNC genital bones); test-scene tools in the menu
- **0.5.0**: all corrections run on the main thread (fixes jitter with CBPC/SMP physics and other skeleton editors); high-heel lift counts as part of the height difference; heels no longer sink into the floor in standing scenes; adjustable hand position on breasts
- **0.4.0**: optional in-game settings page (SKSE Menu Framework, English/Japanese); pause hotkey; the skeleton is left untouched when there is nothing to correct
- **0.3.0**: arm IK, hip raise for kneeling actors, lying-pose detection
- **0.2.0**: first release

## License

GPL-3.0-or-later. Contains OStim Standalone's plugin interface headers (GPL-3.0, VersuchDrei and contributors) and the SKSE Menu Framework header (MIT), and statically links CommonLibSSE-NG (GPL-3.0-or-later with exceptions). See THIRD_PARTY_NOTICES.txt.
