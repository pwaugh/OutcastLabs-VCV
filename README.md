# Outcast Labs for VCV Rack 2

## MIDI-Adapter

<a href="https://ko-fi.com/OutcastLabs"><img align="right" alt="Support on Ko-fi" src="https://img.shields.io/badge/Ko--fi-Support%20Outcast%20Labs-FF5E5B?logo=ko-fi&amp;logoColor=white"></a>
<img alt="MIDI-Adapter Panel" src="docs/MIDI-Adapter.png">

MIDI-Adapter is a brand new module that is for the user wanting to setup patches from others that must be configured before they can be used.  Instead of having to search through the module to find and set one or more MIDI controllers, and the Audio Output device, MIDI-Adapter allows you to just select them in the adapter once, and then "push" them to the modules in the patch.  It saves you a lot of time!  And, if you have a need, you can add two or more MIDI-Adapters to configure two or more different MIDI controllers and it allows you to select which it is controlling!  You might need this if a patch has a keyboard controller, and a drum pad controller, for example.And developers, it's for you too!  You can add it to your patches so your users have a very easy way to configure them when they open them for the first time!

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

1. Go to the [latest release](https://github.com/pwaugh/OutcastLabs-VCV/releases/latest) and download the
   `.vcvplugin` file for your computer:
   - Mac with Apple Silicon (M1 or later): `mac-arm64`
   - Mac with Intel: `mac-x64`
   - Windows: `win-x64`
   - Linux: `lin-x64`
2. Put the file in Rack's plugins folder. In Rack, choose **Help > Open user folder**, then open the
   `plugins-<your platform>` folder inside it (for example `plugins-mac-arm64`) and drop the file there.
   Don't unzip it; Rack does that itself.
3. Restart Rack. MIDI-Adapter appears under **Outcast Labs** in the module browser.

To update, drop the new `.vcvplugin` in the same folder and restart Rack.

### Build from source
1. Set up a build environment and download the Rack 2 SDK for your platform, as described in VCV's
   [Plugin Development Tutorial](https://vcvrack.com/manual/PluginDevelopmentTutorial).
2. Build and install:
   ```sh
   git clone https://github.com/pwaugh/OutcastLabs-VCV.git
   cd OutcastLabs-VCV
   make RACK_DIR=<path to Rack-SDK> install
   ```

## License
GPL-3.0-or-later. See [LICENSE](LICENSE).

## Support
Made by Outcast Labs with Claude AI. If it saves you time, you can [support it on Ko-fi](https://ko-fi.com/OutcastLabs).
