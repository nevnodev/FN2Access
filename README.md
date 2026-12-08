# fn2access

Screen reader support for the [Fight Night Round 2 PC recomp](https://github.com/hk21x/fightnight2-recomp). The game's
menus are spoken through NVDA, or through the Windows voice when NVDA isn't running.

It is a single `version.dll` that you drop next to `FightNight2.exe`. It changes no game file, config or generated
code: delete `version.dll` and the game is exactly as before. It contains no game code or assets.

## What it reads

- Each menu screen's name and the highlighted item when it opens, for example "Main menu. PLAY NOW".
- The item you reach each time you move.
- Settings rows as "label, value", for example "ROUND LENGTH, 3 MINUTES", and the new value when you change one.
- Popups: the question, then the buttons, and the button you move to.
- Corner select: the side ("Blue corner", "Not playing", "Red corner") and the controller profile.
- Boxer select: the weight class and the boxer. Venue select: the venue.
- The in-fight pause menu: "Game paused" with the highlighted row, then each row as you move.
- My Gym training:
  - Heavy bag: a high tone when the head lights up, a low tone for the body (an octave down), and a soft lower tone
    when the light goes out and it's time to rest. The game's own light tone is replaced.
  - Combo dummy: while a combo is shown, each target gets a tone, high for the head and low for the body, panned to
    the side of the hand to throw it with.
  - The instructions before a session, the score after the heavy bag (and the combo dummy), and the end and "throw
    in the towel" popups.
- The cutman minigame between rounds: which area is cut or swollen, and how much work it still needs (still being
  checked in play).
- The on-screen keyboard: the key you move to, and each letter typed or deleted. When the game itself speaks a typed
  letter (the fork's PC keyboard typing), it isn't read twice.
- Create Champ: each row with its value and description, including height, physique, hair and the ratings screen with
  the points left.
- Career: Career Central (starting on Schedule), the schedule with your account balance, the fight's pay and the
  opponent, and the rewards screens.
- Yes/no popups in the right order, with the question, and "X selected" as you move.
- EA Trax: each song with its ON or OFF. Help screens.
- The pause menu's settings with their values, the Select Controller screen ("Player 1, CONFIG: 1"), and after a fight
  the judges' scores and fight totals headings (the numbers in those tables are still read in a rough order).
- `fn2access_Speak` is exported for the recomp itself, so the fork's settings window (Ctrl+F1) can speak through the
  same voice.

Keys: **Ctrl+Shift+R** repeats the last announcement. **Ctrl+Shift+M** writes a numbered marker in the log, handy
for reporting something that wasn't read correctly.

Not read yet: what each controller profile's buttons do, slider levels, the fight totals and judges' tables as a proper
table, instant replays, weight lifting and sparring.

## Install

1. Have the recomp working (`FightNight2.exe` and its first start finished).
2. Download the zip from the [releases](../../releases) and copy `version.dll` and `nvdaControllerClient64.dll`
   into the folder with `FightNight2.exe`.

With NVDA running the menus are spoken through NVDA; otherwise the Windows SAPI voice speaks instead. To remove it,
delete both files.

`nvdaControllerClient64.dll` in the zip is NV Access's [NVDA Controller Client](https://github.com/nvaccess/nvda)
(the signed x64 `nvdaControllerClient.dll` from NVDA's `nvda_*_controllerClient.zip`, renamed and otherwise
unchanged). It is licensed under the GNU LGPL 2.1, included in the zip.

Logs go to `logs\fn2-access.log` next to the game. An empty `fn2-access-debug.txt` next to `FightNight2.exe` turns on
full logging of the menu functions, which makes the menus slow: only for tracking down a problem. An empty
`fn2-access-trace.txt` turns on a call tracer for every game function (also slow), used to find what a screen or
minigame does.

Tested with the EU (En, Fr, De) disc on recomp v1.0. The add-on finds the game's functions by their addresses in
that version, so other discs or builds may need changes.

## Build

```powershell
.\build.ps1 -Compiler <recomp folder>\compiler
```

It uses the clang and lld-link that ship in the recomp's `compiler` folder and the Windows 10/11 SDK headers and
libraries. No Visual C++ or C runtime is needed. The output is `build\version.dll`.

## How it works

- `FightNight2.exe` imports `version.dll`, so a copy next to the exe loads first. `src/main.c` forwards the real
  version.dll functions to the system copy, then waits for `FightNight2.dll` (the recompiled game code).
- Every recompiled guest function `sub_XXXXXXXX` is exported from FightNight2.dll as `__imp__sub_XXXXXXXX`, with
  the signature `void(X86Context&, uint8_t* base)`. Guest memory is `base + address`, arguments are on the guest
  stack at `ctx.esp+4` and up. `src/hook.c` patches a jump over the start of a function and keeps the moved
  instructions in a trampoline that the detour calls as the original.
- `src/logging_hooks.c` holds the hook targets. The front-end menus are EA APT movies: the text callback (0x0CCCE0)
  turns a field's string ID (`$1000`) into its text (`PLAY NOW`) at `[field+0x54]`, and the command callback
  (0x0CCA00) receives `FeInitScreen?screen_id=MAINMENU`, `PlayFeSfx?id=updown` and the like.
- The in-fight menus are game code, not APT: their labels come from `GetString` (0x160710) and
  `SetText` (0x0E0100), the pause menu object is built at 0x0ED260 and keeps the highlighted row at `+0x68`.
- `src/menu.c` turns those texts and commands into speech: screen titles, the row a move reached (the redrawn row
  that isn't the one left), changed values, popups and the picker screens. `src/speech.c` speaks through NVDA's
  controller client or SAPI on its own thread.

## License

MIT, see [LICENSE](LICENSE). The NVDA Controller Client bundled in releases is LGPL 2.1, © NV Access. Fight Night Round 2 is © its respective rights holders; this project is unofficial and
not affiliated with them.
