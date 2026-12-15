

﻿![Karma Control](assets/banner.png)

https://github.com/user-attachments/assets/6928aa0b-3060-40ff-ad86-dbd5a9da8094

# Karma Control

A **VISE** mod, tested on **Larpcity**.

Karma Control lets you see your karma/sanity level and edit it directly from the VISE menu, and
keeps the on-screen karma UI notification accurate when a mode changes how karma counts.

## Features

- **See your current standing:** a meter shows where you are between the tiers, plus your tier
  name and exact score.
- **Change karma directly:** raise or lower it in steps of 1, 5, 10 or 25, jump straight to any
  tier, set the best or worst possible score, or undo back to what you had when you loaded in.
- **Lock it:** karma stays fixed, whatever you do.
- **Choose how karma counts** by switching between **Normal**, **Halted**, **Psycho** and
  **Inverted** modes.

  | Mode | Effect |
  |---|---|
  | **Normal** | vanilla karma gain and loss |
  | **Halted** | no karma gain or loss |
  | **Psycho** | **raise** karma when you would normally lose it |
  | **Inverted** | **raise** karma for **negative** acts, **lower** it for **positive** ones |

  In Psycho and Inverted, the game's on-screen karma notice shows the change as it really
  happened: a crime that raises your karma shows a gain.

- **Irredeemable warnings:** below the lowest tier there is a hidden scale with 3 steps: 1st
  warning, 2nd warning, then **Irredeemable**, which freezes your karma in the negative. The menu
  shows which step you are on and lets you change it (including back to none).

## The menu

Open the VISE menu (**F4** or **Insert**) > **Extensions** > **Karma**

```
Character: HARDENED (score -25)          <- your tier and score
Bad [------|------|---O--|---] Good      <- | = tier borders, O = you
Mode: Normal  (press to change)          <- Normal / Halted / Psycho / Inverted
Step size: 10  (press to change)         <- 1 / 5 / 10 / 25
Raise karma (+10)
Lower karma (-10)
Jump to: Hardened  (press to pick)       <- pick a target...
Go to Hardened (score -25)               <- ...then press this to go there
Lock karma where it is                   <- on/off
Irredeemable: none  (press to change)    <- none / 1st warning / 2nd warning / IRREDEEMABLE
```

Jump targets: Professional, Hardened, Violent, Psycho, Best possible (+10),
Worst possible (-100), and Score at load.

## How karma works

- Karma is a score from **-100** (worst) to **+10** (best). Each playable character has their own.
- Your tier comes from the score alone:

  | Score | Tier |
  |---|---|
  | above -11 | Professional |
  | -41 to -11 | Hardened |
  | -71 to -41 | Violent |
  | -100 to -71 | Psycho |

- If you keep committing crimes at -100, the hidden warning scale starts climbing. At
  **Irredeemable**, karma stops changing at all, so the raise and lower buttons do nothing until
  you set the warnings back to none.
- Good deeds count, but because the best score is +10, there is little room above zero. Most of
  the scale is about **how far you have fallen.**

## Requirements

- **VISE 0.4.0** with `vise-luau.asi`, `vise-menu.asi`, and the `scripts\lib\menu_bridge.luau`
  library that comes with VISE.
- Tested on **Larpcity**, game version **1.0.2.1**. Other loaders and game versions are untested.
  The mod does not block them: it looks for the exact game code it needs, and if that code is
  not found it logs it in `karma_control.log` and does nothing.
- Single player.

## Install

1. Close the game.
2. Copy the `bin` folder from this zip over your runner's `bin` folder, so that you have:
   - `bin\plugins\karma_control.asi`
   - `bin\scripts\karma_adjust.luau`
3. Start the game, load a save, then open **F4 > Extensions > Karma**.

A fresh install starts in **Normal** mode, so nothing changes until you choose something.

**Back up your save before experimenting.** Irredeemable is meant to be permanent. This mod can
undo it, but story content may react to it in ways that were not tested.

## Uninstall

Delete these files:

- `bin\plugins\karma_control.asi`
- `bin\plugins\karma.ini`
- `bin\plugins\karma_control.log`
- `bin\scripts\karma_adjust.luau`
- `bin\scripts\.data\karma_adjust.json`

Your karma level is saved once it's set here, as it runs through the same karma systems as your
actions do.

## Settings file

`bin\plugins\karma.ini` is created the first time the game starts with the mod. The menu's mode
button writes it for you. By hand, you can also switch individual karma events off, using the
event id shown in `karma_control.log`:

```
[events]
483D975D=0     ; this event no longer changes karma
```

When a mode or a negative multiplier flips a change (a loss that now counts as a gain, or the
other way round), the mod hands it to the game as a karma event of the new sign, so the notice
matches. To get the game's own notice back, add:

```
[hud]
reroute=0
```

Set `debug=1` under `[debug]` to log the full karma event list each time a save loads.

## Troubleshooting

- `bin\vise.log`: lines starting with `[karma-adjust]` record every button press and what it did.
- `bin\plugins\karma_control.log`: records every karma event, with its id, amount, and the score
  before and after.
- **The Karma page is missing:** the script did not load. Look in `vise.log` for an error
  mentioning `karma_adjust.luau`.
- **Raise and Lower do nothing and the page says IRREDEEMABLE:** press the Irredeemable line until
  it says none.
- **`!! karma_control.asi did not handle the change`:** the plugin is missing, did not load, or
  did not find the game code it needs (see `karma_control.log`). The script puts your karma back
  as it was.

## Known limits

- Partner reactions to your crimes are unchanged.
- The game identifies karma events only by id, not by name, so switching single events off is
  done by id for now.
- The plugin patches three small game functions in memory when it starts, and only after checking
  their exact bytes. It skips any that differ. Nothing on disk is modified.

## Credits

- Made with **Claude Code** (Anthropic, Claude Opus 5.5). The AI agent reverse engineered the
  karma system and wrote the plugin and the script under the direction of the author, who tested
  everything in game.

## License

MIT. See [LICENSE](LICENSE). Use it, change it and build your own mods on it; keep the license
and copyright notice in copies. It covers this mod's own code only.

## Building the plugin

The source is in `source\karma_control.cpp`. Build it with Visual Studio 2022 (x64) by running
`source\build.cmd`. If your Visual Studio is not the Community edition, edit the `vcvars64.bat`
path in that file first.
