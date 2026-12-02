# Outcast Labs for VCV Rack 2

## MIDI-Adapter

![MIDI-Adapter panel](docs/panel.png)

Patches saved on someone else's rig point at their MIDI controller and audio interface, so you end up
re-picking devices in every module. MIDI-Adapter fixes that in one place: pick your MIDI input, MIDI output
and audio output once, press **APPLY**, and the patch's Audio module and every MIDI module use them.

### Quick start
1. Add MIDI-Adapter to your patch.
2. Pick your keyboard under **MIDI INPUT** and your interface under **AUDIO OUTPUT**.
3. Press **APPLY**. The patch's Audio module and every ticked module in **CONTROLLED DEVICES** now use them.

Save the patch with the adapter in it, and it travels with the patch.

### Top buttons
| Button | What it does |
|---|---|
| Power | Bypass the adapter (same as Cmd+E / Ctrl+E). While bypassed it does nothing and shows no warnings. |
| Reset | Clear the adapter's picks. It glows until you press APPLY. Press it again, or undo, to get your picks back. Picking a new device cancels the reset. Greyed out when there is nothing to reset. |
| i | Version, author and support link. |
| ? | Built-in help. Scroll with the mouse wheel; Esc or a click outside closes it. |

### Panel sections
- **MIDI INPUT:** the device and channel for modules that receive MIDI, like MIDI to CV. "All channels" listens to every channel.
- **MIDI OUTPUT:** the device for modules that send MIDI, like CV to MIDI. "Modules Default" leaves each module's own channel as it is.
- **AUDIO OUTPUT:** the device for the patch's Audio module. Only the first adapter in a patch sets audio.
- **CONTROLLED DEVICES:** the MIDI modules this adapter drives. Click a row to tick or untick it, and scroll if the list is long. The small number after a name tells identical modules apart.
- **Save as defaults:** new adapters start with these picks.
- **APPLY:** glows when the panel differs from the modules. Nothing in the patch changes until you press it, and it can be undone.

### Warnings
A warning line under APPLY shows when a device goes missing or audio stops (for example, an interface was
switched off). Several warnings take turns, with a dot for each. "restart Rack" means the operating system
lost track of the audio device: switch it on or plug it in, then restart Rack.

### Two controllers
Add a second adapter, pick the second controller, and tick the modules it should drive in its CONTROLLED DEVICES
list. A module belongs to one adapter at a time.

### Troubleshooting
- **The device is shown but the keys do nothing:** unplug the controller, plug it back in, and restart Rack if needed.

## Install

Once listed in the [VCV Library](https://library.vcvrack.com), install it from there. Until then, build it from source:

1. Set up a build environment and download the Rack 2 SDK for your platform, as described in VCV's
   [Plugin Development Tutorial](https://vcvrack.com/manual/PluginDevelopmentTutorial).
2. Build and install:
   ```sh
   git clone https://github.com/pwaugh/OutcastLabs-VCV.git
   cd OutcastLabs-VCV
   make RACK_DIR=<path to Rack-SDK> install
   ```
3. Restart Rack. MIDI-Adapter appears under **Outcast Labs** in the module browser.

## License
GPL-3.0-or-later. See [LICENSE](LICENSE).

## Support
Made by Outcast Studios & Claude AI. If it saves you time, you can [support it on Ko-fi](https://ko-fi.com/OutcastLabs).
