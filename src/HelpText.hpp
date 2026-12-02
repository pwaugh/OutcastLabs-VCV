#pragma once
// Text for the "?" help popup. Edit freely: one entry per paragraph; heading=true draws it as a heading.
#include <vector>

struct HelpPara {
	bool heading;
	const char* text;
};

static const std::vector<HelpPara> HELP_TEXT = {
	{true, "QUICK START"},
	{false, "1. Pick your keyboard under MIDI INPUT and your interface under AUDIO OUTPUT.\n2. Press APPLY. The patch's Audio module and every ticked module in CONTROLLED DEVICES now use them."},

	{true, "TOP BUTTONS"},
	{false, "Power: bypass the adapter (same as Cmd+E). While bypassed it does nothing and shows no warnings."},
	{false, "Reset: clear the adapter's picks. It glows until you press APPLY. Press it again, or Cmd+Z, to get your picks back. Picking a new device cancels the reset."},
	{false, "i: version, author and support link.    ?: this help."},

	{true, "MIDI INPUT"},
	{false, "The device and channel for modules that receive MIDI, like MIDI to CV. \"All channels\" listens to every channel."},

	{true, "MIDI OUTPUT"},
	{false, "The device for modules that send MIDI, like CV to MIDI. \"Modules Default\" leaves each module's own channel as it is."},

	{true, "AUDIO OUTPUT"},
	{false, "The device for the patch's Audio module. Only the first adapter in a patch sets audio."},

	{true, "CONTROLLED DEVICES"},
	{false, "The MIDI modules this adapter drives. Click a row to tick or untick it, and scroll if the list is long. The small number after a name tells identical modules apart."},

	{true, "SAVE AS DEFAULTS"},
	{false, "New adapters start with these picks."},

	{true, "APPLY"},
	{false, "Glows when the panel differs from the modules. Nothing in the patch changes until you press it, and Cmd+Z undoes it."},

	{true, "WARNINGS"},
	{false, "Shown under APPLY when a device goes missing or audio stops. Several warnings take turns, with a dot for each. \"restart Rack\" means macOS lost track of the audio device: switch it on or plug it in, then restart Rack."},

	{true, "TWO CONTROLLERS"},
	{false, "Add a second adapter, pick the second controller, and tick the modules it should drive. A module belongs to one adapter at a time."},

	{true, "TROUBLESHOOTING"},
	{false, "The device is shown but the keys do nothing: unplug the controller, plug it back in, and restart Rack if needed."},
};
