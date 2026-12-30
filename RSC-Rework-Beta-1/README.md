**RSC (Relative Speed Crumple) Rework: Improved crashes & deformation (Beta 1)**

**The faster you crash, the more your car crumples.**

RSC Rework is a VISE plugin for GTA VI (game build 1.0.2.1).

This mod increases the game's base car deformation, based on speed, what you hit and at what angle. Compared to the original mod (Relative Speed Crumple), crashes against other cars now deal about half the damage, because each car absorbs part of the impact.

The EBS (equivalent barrier speed) is used as the damage scale instead of the relative speed. A crash between two cars does the same damage to each car as hitting a wall at half their relative speed. That wall speed is the EBS. Example: hitting a wall at 100 km/h = hitting a parked car at 200 km/h, or a head-on crash with both cars at 100 km/h. In the original mod, these car crashes counted as a 200 km/h impact for each car involved.

The 1.0 update will include a formula that takes mass into account, for a better split of the damage.

**Do not install it together with RelativeSpeedCrumple.** Use one or the other.


**What changes from RelativeSpeedCrumple**

- Two cars now share the crash, half each. The original gave each car the full relative speed
- Between cars, only the speed into the point of contact counts: scraping along another car is no longer a huge crash
- Cones, bins and other light objects (150 kg or less) barely damage the car
- Deaths and engine kills now use the EBS too
- Hitting a wall head-on does the same damage as before


**Features**
- Increased car deformation, especially at high speed
- Bonnet, doors and bumpers are better attached, for better-looking crashes (can be toggled)
- Wheels can bend and break off (on by default)
- Mission and race vehicles can be affected too (off by default)
- People in other cars can die in violent crashes (on by default)
- Your passengers can die too (off by default)
- Story characters are protected (can be toggled)
- A damaged engine (below 75% health) keeps wearing down until it dies (can be toggled)
- A violent crash can kill the engine instantaneously (off by default)

**Experimental** (off by default)
- Half damage for your car
- A stuck front wheel can burst its tyre (`StuckWheelBurst`)
- A stuck front wheel can come off (`StuckWheelBurst` must be on too)

**Debug** (off by default)
- Crash test mode with the numpad

Every option is in `RelativeSpeedCrumpleRework.ini`, created next to the plugin on first launch. Restart the game after a change.


**Coming soon**

- Crashes between cars will be worked out from the **mass** of each car, instead of sharing the relative speed half each. A small car hit by a truck will take more of the crash than the truck


**Known issues**

- This is a beta: expect bugs, and many options have not been fully tested in game
- A car you jump out of while it is moving may not deform
- Made for game build 1.0.2.1 only


**Credits**

- Rework based on my first mod, **Relative Speed Crumple** (**Kainey**, with the help of **Claude**, AI assistant by Anthropic)
- That first mod is based on **RealisticDamage** by **LoronsoDev** (MIT License)
