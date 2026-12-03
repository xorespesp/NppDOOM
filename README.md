<h1 align="center">NppDOOM</h1>

<p align="center">
  <b>DOOM in a <a href="https://notepad-plus-plus.org/">Notepad++</a> tab. Every frame is text in a real document.</b><br>
  <i>Looks like you're editing a text file.</i>
</p>

<p align="center">
  <img src="assets/doom-e1m1.avif" width="880" alt="DOOM running as text inside a Notepad++ tab"><br>
  <sub>Playing DOOM.WAD, E1M1</sub>
</p>

## Quickstart

### 1. Install [Notepad++](https://notepad-plus-plus.org/downloads/)

Download the installer (64-bit recommended) and install it.

> [!NOTE]
> Notepad++ v8.4.8 or later is required.

### 2. Install NppDOOM

**From PowerShell**

```powershell
PS> irm https://raw.githubusercontent.com/xorespesp/NppDOOM/main/install.ps1 | iex
```

This downloads the latest release and puts it in your Notepad++ plugins folder.

> [!NOTE]
> It asks you to close Notepad++ first, and Windows may ask for permission to copy the files.

**Or manually**

1. From the [latest release](https://github.com/xorespesp/NppDOOM/releases/latest), download the zip for your Notepad++: `NppDOOM_plugin_x64.zip` for 64-bit, `NppDOOM_plugin_x86.zip` for 32-bit or `NppDOOM_plugin_arm64.zip` for ARM64. (`? > About Notepad++` shows which one you have.)
2. In Notepad++, click `Plugins > Open Plugins Folder...`, make a folder named `NppDOOM`, and extract the zip into it.
3. Restart Notepad++.

### 3. Play

Click `Plugins > NppDOOM > Run DOOM`. (Without a WAD file of your own, it runs the built-in Freedoom.)

The game opens in a new document tab. Switching to another tab pauses it, and closing the tab quits.

## Controls

| Key | Action | Key | Action |
|---|---|---|---|
| <kbd>W</kbd> <kbd>S</kbd> or <kbd>↑</kbd> <kbd>↓</kbd> | Move | <kbd>F</kbd> | Fire |
| <kbd>A</kbd> <kbd>D</kbd> | Strafe | <kbd>E</kbd> or <kbd>Space</kbd> | Use |
| <kbd>←</kbd> <kbd>→</kbd> | Turn | <kbd>Shift</kbd> | Run |
| <kbd>1</kbd> to <kbd>7</kbd> | Weapons | <kbd>Tab</kbd> | Map |
| <kbd>Esc</kbd> <kbd>Enter</kbd> | Menu | <kbd>-</kbd> <kbd>=</kbd> | View size |
| <kbd>.</kbd> <kbd>,</kbd> | Switch render mode | <kbd>F12</kbd> | Toggle G-buffer view |

Classic cheat codes like IDDQD work too.

<kbd>Ctrl</kbd> + mouse wheel zooms the editor, and the picture's resolution follows. Ctrl and Alt shortcuts stay with Notepad++.

<p align="center">
  <img src="assets/freedoom-e1m6.avif" width="880" alt="Built-in Freedoom in a Notepad++ tab, switching render modes and the G-buffer view"><br>
  <sub>Playing Freedoom, E1M6</sub>
</p>

## WAD files

NppDOOM has [Freedoom](https://freedoom.github.io/) built in and runs it whenever no other IWAD is found. To play the original games, click `Plugins > NppDOOM > Open IWAD Folder...`, copy `DOOM.WAD` or `DOOM2.WAD` from your copy of the game into the folder that opens, and run DOOM again. Other IWADs such as `PLUTONIA.WAD` and `TNT.WAD` work too. Mods (PWADs) are not loaded.

## Under the hood

To keep the scene as readable as possible in text, I modified DOOM's renderer to fill a G-buffer as it renders, so each character can be chosen from it.

For every pixel, the G-buffer keeps which surface was rendered, its light level and its orientation. Each character cell looks at the pixels it covers and picks a glyph by what they belong to, so shapes and outlines survive the drop in resolution. Colors come from the same data.

<p align="center">
  <img src="assets/gbuffer-to-text.png" width="880" alt="A frame, its G-buffer, and the text it becomes in Mono and Highlight"><br>
  <sub>Turning a frame into text through its G-buffer</sub>
</p>

Each frame then replaces the text of an ordinary Notepad++ tab, all on the CPU at about 30 fps.

## Build from source

Prerequisites:

- MSVC (C++20)
- CMake 3.28+
- Ninja

```powershell
PS> cmake --preset win64-rel    # or win32-rel, arm64-rel
PS> cmake --build --preset win64-rel --target install
```

## License

NppDOOM is licensed under the [GPL-3.0](LICENSE), running on a modified engine derived from Chocolate Doom.

DOOM is a registered trademark of id Software LLC, a ZeniMax Media company. NppDOOM is not affiliated with or endorsed by them.
