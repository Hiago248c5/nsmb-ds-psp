# New Super Mario Bros. DS on PSP

An unofficial port of *New Super Mario Bros.* (Nintendo DS, USA version) to the PSP, made by **static recompilation**: a program reads your ROM and translates the code for the DS main processor (ARM9) to C. That C is then compiled for the PSP together with a runtime that stands in for the DS graphics, sound and controls.

**Made by Claude Opus 5.6**, from Anthropic, in Claude Code: the recompiler, the runtime, the tests and this README. The idea, the requests and the play testing came from [@Hiago248c5](https://github.com/Hiago248c5).

> **There is no ROM, no ready-made `EBOOT.PBP` and no game code here.** You build your own from your own copy of the game. The `EBOOT.PBP` you build contains Nintendo's code: do not publish it.

## Status

Tested only in the PPSSPP emulator. **Not yet tested on a real PSP**, where it is expected to run slower.

| What | Result |
|---|---|
| Levels | 185 of the 190 areas run in the automatic test (about 15 seconds each). The other 5 (`J06_1` to `J10_1`) have never loaded and crash |
| Minigames | all 18 single-player ones open and run in the automatic test |
| World map in PPSSPP at 333 MHz | 99 to 100% speed, about 42 frames per second |
| Sound, saving and touch | working |
| The whole game, start to finish | not tested |
| Microphone and multiplayer | not working |

## How to build your own `EBOOT.PBP`

You need:

- your ROM of *New Super Mario Bros.*, **USA, revision 0** (code `A2DE`), dumped from your own cartridge. Other versions do not work. The one used here has SHA-1 `a554741ca273ee8795537c39eff6efc9423b8f7c`;
- 64-bit Ubuntu or Debian. On Windows 10/11, use WSL: open PowerShell as administrator, run `wsl --install -d Ubuntu`, restart the PC and open "Ubuntu" from the Start menu;
- about 2 GB of free space.

**1. Get the project** (in the Ubuntu terminal):

```sh
sudo apt update && sudo apt install -y git
git clone https://github.com/Hiago248c5/nsmb-ds-psp.git
cd nsmb-ds-psp
```

**2. Install the PSP compiler** (first time only, downloads about 175 MB from [pspdev](https://github.com/pspdev/pspdev)):

```sh
sudo sh psp/setup.sh
```

**3. Copy your ROM** into the project folder as `nsmb.nds`. In WSL, your Windows files are under `/mnt/c`:

```sh
cp "/mnt/c/Users/YOUR_NAME/Downloads/YOUR_ROM.nds" nsmb.nds
```

**4. Translate the game to C** (about a minute and a half):

```sh
python3 tools/recomp.py nsmb.nds build/gen
```

**5. Compile** (about 6 minutes or more on an old i3):

```sh
sh psp/build.sh all
```

The game is now in `out/PSP/GAME/NSMB/EBOOT.PBP`.

## How to play

Put both files in the same folder of the memory card, or of the folder PPSSPP uses as its memory card:

```
PSP/GAME/NSMB/EBOOT.PBP
PSP/GAME/NSMB/nsmb.nds     <- your ROM, with this name
```

Your save shows up there as `nsmb.sav`. A real PSP needs custom firmware and must be a **2000 or newer** (the 1000 does not have enough memory).

| PSP | DS |
|---|---|
| D-pad | D-pad |
| Circle / Cross | A / B |
| Triangle / Square | X / Y |
| L / R | L / R |
| Start | Start |
| Analog stick | moves the stylus |
| Select | touches the screen with the stylus |

## Windows version

For development and testing. It needs Python 3 and [w64devkit](https://github.com/skeeto/w64devkit/releases) extracted to `toolchain\w64devkit`:

```powershell
.\run.ps1 -Rom "C:\path\to\your\ROM.nds" -Play
```

Arrow keys move, `X` = A, `Z` = B, `S` = X, `A` = Y, `Q`/`W` = L/R, Enter = Start, Backspace = Select, mouse = stylus.

## What is in each folder

- `tools/`: reads the ROM, finds the functions and writes the C (`recomp.py` is the main one)
- `runtime/`: the "DS" in C: memory, 2D, 3D, sound and the ARM7 processor's part
- `psp/`: the PSP's screen, buttons and sound, and the build
- `tests/`: tests for the recompiler, the levels and the minigames. The PSP scripts expect PPSSPP in `toolchain/ppsspp`

## Disclaimer

A fan project, not affiliated with or endorsed by Nintendo. *New Super Mario Bros.* and Mario are trademarks of Nintendo.
