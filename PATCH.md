# 8BitDo Ultimate 2C support for Snes9x GX on the Wii

Branch `8bitdo-2c`, based on the 5.0.7 release.

## What it adds

Snes9x GX already reads wired Xbox 360 pads over USB, but only Microsoft's own id (045E:028E) and only one pad. This branch adds the 8BitDo id and lets up to four pads play at once, one per player.

- Pads matched: Xbox 360 wired (045E:028E) and the 8BitDo Ultimate 2C Wireless on its 2.4G dongle (2DC8:310A).
- Each pad takes the first free player slot when it connects. The first is player 1, the second is player 2.
- The Home button maps to HOME. Pushing the right stick left also opens the menu, as before.

## Use it

1. Set the controller's mode switch to 2.4G. The dongle only reports as 2DC8:310A while a controller is connected to it.
2. Plug the dongle into a Wii USB port. The Wii has two. A USB drive plus two dongles needs a powered hub, and some setups handle hubs poorly.
3. Start the app from the Homebrew Channel. A pad that connects after the app starts is picked up within about half a second.

## Status

It builds with the project's own CI container (ghcr.io/extremscorner/libogc2). It has not been tested on a Wii yet.

## Build

Same as upstream: `make -f Makefile.wii` in the libogc2 container, after installing libsmb2.
