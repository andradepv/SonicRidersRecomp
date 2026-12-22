# Sonic Riders Recomp (unofficial)

[🇧🇷 Português](README.md) · 🇺🇸 English

Native Windows version of **Sonic Riders for PlayStation 2 (USA, SLUS-21331)**, made by static recompilation: the program on the disc is translated to C++ and compiled for your PC.

> **This repository does not contain the game.** There is no ISO, BIOS, music, video, artwork, model or game code here. You must own Sonic Riders and use an ISO made from your own disc. Do not ask where to download it.

## Rights

**Sonic Riders**, Sonic the Hedgehog, and their characters, names, music, artwork and code belong to **SEGA** (© SEGA). PlayStation and PlayStation 2 are trademarks of Sony Interactive Entertainment.

This is a non-profit fan project, **not affiliated with or endorsed by SEGA, Sonic Team or Sony**. The names are used only to say which game the project works with. This repository's licence covers the code written for the project and grants no rights over the game. If you represent the rights holder and have an objection, please open an issue.

## Building the game

1. Download this repository (**Code > Download ZIP**) and extract it to a short path without accents, such as `C:\SonicRiders`.
2. Drag your ISO onto **`SonicRidersBuilder.exe`**, or start it and choose the ISO.
3. If a build tool is missing, it lists what is needed and asks before installing.
4. Wait: about 30 minutes on a 6-core computer.
5. Play with **`SonicRiders\Jogar.bat`**.

Windows may warn about an unknown publisher because the `.exe` is not signed. Its source is in [`builder/`](builder/builder.cpp), and `cmake -S builder -B build/builder -G Ninja -DCMAKE_BUILD_TYPE=Release` builds it.

You need Windows 10 or 11 (64-bit), 16 GB of memory recommended, 12 GB of free disk space (plus about 7 GB if you do not have Microsoft's compiler), and a graphics card with Vulkan 1.3 (the game falls back to the slower CPU drawing without it). Only the American disc works for now.

Everything happens on your computer; the ISO is not sent anywhere.

> **Do not share what it produces.** The `SonicRiders`, `generated` and `build` folders, including `SonicRidersRecomp.exe`, hold SEGA's code and files.

## Status

**Work in progress**, playable. All modes open; races run at 60 frames per second with sound on the test computer (Ryzen 5 5500). There is 2-player support, up to 4x internal resolution, widescreen races, native saves, gamepad and keyboard support, and an in-game menu (**Esc**).

Not yet: 3 and 4 players, more than 60 frames per second, the European version, DLSS, FSR, HDR and ray tracing. Little or not tested: unlockable tracks and characters, Story and Grand Prix to the end, physical gamepads and rumble, other computers and graphics cards.

If the build fails, see `build\builder.log`; running the `.exe` again continues where it stopped. If the compiler runs out of memory, use `SonicRidersBuilder.exe YourISO.iso --jobs 1`.

## Licence and credits

[GPL-3.0](LICENSE), like [PS2Recomp](https://github.com/ran-j/PS2Recomp) by **ran-j** and contributors, on which this project depends. Other libraries: [THIRD_PARTY.md](THIRD_PARTY.md).
