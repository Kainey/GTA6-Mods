**RSC (Relative Speed Crumple) Rework: Improved crashes & deformation (Beta 1)**

**The faster you crash, the more your car crumples.**

RSC Rework is a VISE plugin for GTA VI (game build 1.0.2.1). It is a new version of **RelativeSpeedCrumple**, with a new way to measure crashes.

Body damage depends on the **EBS** (equivalent barrier speed): the speed at which your car would have to hit a solid wall to take the same crash. Two cars hitting head-on at 50 km/h each both get an EBS of 50 km/h.

**Why 50 and not 100?** The two cars do close in on each other at 100 km/h, but they share the crash. A wall does not move or crumple, so your car takes everything. Another car can move and crumple too, so it absorbs its own half. With two cars of the same mass, they stop each other: the point where they touch does not move, just like a solid wall. Each car goes from 50 to 0 km/h, exactly as if it had hit a wall at 50 km/h.

**The higher the EBS, the softer the body of the car.** A softer body crumples more in the same crash.

**Do not install it together with RelativeSpeedCrumple.** Use one or the other.


**What changes from RelativeSpeedCrumple**

- Two cars now share the crash, half each. The original gave each car the full relative speed
- Between cars, only the speed into the point of contact counts: scraping along another car is no longer a huge crash
- Cones, bins and other light objects (150 kg or less) barely damage the car
- Deaths and engine kills now use the EBS too
- Hitting a wall head-on does the same damage as before


**Features**

Every option is in `RelativeSpeedCrumpleRework.ini`, created next to the plugin on first launch. 1 = on, 0 = off. Restart the game after a change.

**Crashes**
- `IncludeMissionVehicles` (off by default): the mod affects mission vehicles too, including races
- `PartsBreakOff` (off by default): bumpers, doors and bonnet can detach. When off, they can still come off, just less often
- `WheelsCanBreak` (on by default): wheels can bend and break off

**People**
- `KillOtherCarPassengers` (on by default): people in other cars die above 60 km/h of EBS
- `KillYourPassengers` (off by default): your passengers can die too
- `SpareStoryCharacters` (on by default): Jason, Lucia and mission characters do not die. Turn it off for hardcore mode

**Engine**
- `EngineWearOn` (on by default): an engine under 75 % health keeps wearing down until it dies
- `CrashKillsEngine` (**off by default**): a crash above 100 km/h of EBS kills the engine
- `CrashKillsMissionEngine` (off by default): the same on mission vehicles. Needs `CrashKillsEngine=1`

**Experimental** (still being tested, your car only)
- `PlayerAdvantage` (off by default): halves the damage multiplier of your car
- `StuckWheelBurst` (off by default): a front wheel stuck for 2 seconds in the last minute while you accelerate gets a burst tyre
- `StuckWheelEject` (off by default): the stuck wheel comes off and rolls away instead. Needs `StuckWheelBurst=1`

**Debug**
- `CrashTestMode` (off by default): repeatable crash tests with the numpad (NumLock on)
  - Numpad 1, 2, 3: a car appears 100 m ahead (same direction, side on, or facing you). It is the same model as yours, or a Vapid Stanier if you are on foot
  - Numpad 0: speed limiter on / off (100 km/h to start with)
  - Numpad 6 / 4: speed +10 / -10 km/h


**Coming soon**

- Crashes between cars will be worked out from the **mass** of each car, instead of sharing the relative speed half each. A small car hit by a truck will take more of the crash than the truck


**Known issues**

- This is a beta: expect bugs, and many options have not been fully tested in game
- A car you jump out of while it is moving may not deform
- Made for game build 1.0.2.1 only


**Credits**

- Rework based on my first mod, **Relative Speed Crumple** (**Kainey**, with the help of **Claude**, AI assistant by Anthropic)
- That first mod is based on **RealisticDamage** by **LoronsoDev** (MIT License)
