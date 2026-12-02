# Outcast Labs for VCV Rack 2

## MIDI-Adapter

![MIDI-Adapter panel](docs/panel.png)

Patches saved on someone else's rig point at their MIDI controller and audio interface, so you end up
re-picking devices in every module. MIDI-Adapter fixes that in one place: pick your MIDI input, MIDI output
and audio output once, press **APPLY**, and it pushes them to the patch's Audio module and every MIDI module.

### Panel
- **Top buttons:** power (bypass the adapter, same as Cmd+E), reset (clear the adapter's picks), **i** (info and support link).
- **MIDI INPUT / MIDI OUTPUT:** device and channel. "Modules Default" leaves each module's own channel alone.
- **AUDIO OUTPUT:** the device for the patch's Audio module.
- **CONTROLLED DEVICES:** the MIDI modules this adapter drives. Click a row to tick or untick it.
- **Save as defaults:** new adapters start with these picks.
- **APPLY:** glows when the panel differs from the modules. Nothing changes in the patch until you press it,
  and every APPLY is undoable.
- **Warning line:** shows when a device disappears or audio stops (e.g. an interface was switched off).
  Several warnings take turns, with a dot for each. If macOS has lost track of an audio device, it tells you
  to restart Rack.

### Reset
Reset clears the adapter's picks and lights up until you APPLY. Press it again (or Cmd+Z) to get your picks
back. Picking a new device after a reset cancels it. Reset is greyed out when there is nothing to reset.

### Two controllers
The first adapter in a patch controls all VCV MIDI modules and the Audio module. Add a second adapter for a second controller
and tick the modules it should drive in its CONTROLLED DEVICES list.

### Tips
- A controller that shows in the menus but sends nothing: unplug it and plug it back in, then restart Rack if needed.

## Building
```sh
make RACK_DIR=<path to Rack-SDK> install
```

## License
GPL-3.0-or-later. See [LICENSE](LICENSE).

Made by Outcast Studios & Claude AI. If it saves you time, you can [support it on Ko-fi](https://ko-fi.com/OutcastLabs).
