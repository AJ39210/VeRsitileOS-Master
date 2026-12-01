# Doom on VeRsitileOS

The classic Doom engine is built as `/bin/doom` with VeRsitileOS video,
keyboard, mouse, timing, filesystem, process, and Intel HD Audio adapters.
Launch **Doom** from the desktop Apps menu to open it in a draggable,
windowed display. Use the window's close button to return to the desktop.

To select a user-supplied IWAD, run the game with:

```text
doom -iwad /path/to/doom2.wad
```

The ISO includes the FreeDoom IWADs at `/usr/share/doom/freedoom1.wad` and
`/usr/share/doom/freedoom2.wad`; run `doom` without arguments to start with
the default FreeDoom content. Doom supports keyboard input and uses mouse input
when a mouse device is available. You can also select an IWAD explicitly:

```text
doom -iwad /usr/share/doom/freedoom2.wad
```

The engine looks for standard IWAD filenames in `/usr/share/doom` when
`-iwad` is omitted. Other IWADs can be supplied with `-iwad` if legally
obtained. The included FreeDoom game data is distributed under the BSD
license reproduced in `/usr/share/doom/COPYING.FREEDOOM`.

This port uses Doom's software renderer and VeRsitileOS framebuffer blits.
Sound effects are mixed in software and played through an initialized Intel
HD Audio controller. MIDI music and multiplayer networking are not
implemented.

The source and its included license are in
[`port/DOOM-master`](../../port/DOOM-master/). Preserve the upstream license
and copyright notices when modifying or redistributing the engine.
