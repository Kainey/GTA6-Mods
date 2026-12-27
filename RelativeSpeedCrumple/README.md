**RelativeSpeedCrumple (BETA)**

**The faster you crash, the more your car crumples.**

RelativeSpeedCrumple is a VISE plugin for GTA VI (game build 1.0.2.1). Body damage depends on the **relative speed** of the impact: two cars hitting head-on at 50 km/h each count as a 100 km/h crash.


**Features**


**Crashes**
- Speed-based body deformation for your car and the cars around you
- Hitting walls and objects counts too, and the angle matters
- Wheels can bend and break off (on by default)
- Bumpers, doors and bonnet can detach (off by default, as it makes crashes look less impressive; off does not fully stop parts from coming off, they just come off less)


**People**
- People in other cars die in crashes above about 100 km/h (on by default)
- Your passengers can die too (off by default)
- Jason, Lucia and mission characters are spared (on by default; turn it off for hardcore mode)


**Engine**
- A damaged engine (under 75 % health) keeps wearing down until it dies (on by default)
- A crash above 150 km/h can kill the engine outright (off by default), with a separate option for mission vehicles


**Other options**
- Halved damage multiplier for your car (off by default, not tested yet)
- Mission vehicles, including races (off by default)


**Debug tools**

All three are in the `[Debug]` section of the ini and are off by default.

- `CrashLog=1`: writes every crash to `RelativeSpeedCrumple.log` (time, your car or another, speed, damage multiplier, deaths)
- `CrashDisplay=1`: shows your last crashes in a small window in game
- `CrashTestMode=1`: lets you set up repeatable crash tests with the numpad (NumLock on)

- Numpad 1, 2, 3: a car appears 100 m ahead (same direction, side on, or facing you)
- Numpad 0: speed limiter on / off (100 km/h to start with)
- Numpad 6 / 4: speed +10 / -10 km/h

The spawned car is a new one of the same model as yours, or a Vapid Stanier if you are on foot.


**Settings**

Everything is in `RelativeSpeedCrumple.ini`, created on first launch next to the plugin, with each option explained.


**Known issues**

- This is a beta: expect bugs, and many options have not been fully tested in game
- A car you jump out of while it is moving may not deform
- Only the 20 closest cars are handled
- Made for game build 1.0.2.1 only


**Credits**

- Based on **RealisticDamage** by **LoronsoDev** (MIT License). The original work is theirs.
- Modifications by **Kainey**, made with the help of **Claude** (AI assistant by Anthropic).
