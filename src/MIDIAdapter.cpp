// MIDI-Adapter
//
// One place to choose your MIDI input, MIDI output and audio output. Every
// Audio / MIDI module this adapter controls gets switched to those devices, so a
// patch saved with someone else's devices plays on yours without hunting through it.
//
// How it changes other modules: it edits the target module's saved state
// (e.g. data.midi.deviceName) and reloads it with Engine::moduleFromJson, the
// same path Rack uses for patch loading and undo.
//
// Nothing changes until the user presses APPLY, which pushes exactly what the
// panel shows ("Select Device" clears the device on controlled modules).
//
// Ownership: the CONTROLS list on the panel shows each Audio/MIDI module; click a
// row to control it (bright) or not (dim). The first adapter in a patch controls
// every VCV Audio/MIDI module by default and is the only one with an audio output.
// A second adapter starts with nothing; taking a module there releases it from
// the other.

#include "plugin.hpp"
#include "HelpText.hpp"
#include <algorithm>
#include <atomic>
#include <cctype>
#include <map>
#include <set>

// ---------------------------------------------------------------------------
// Device choice and opt-in user-wide defaults

struct DeviceChoice {
	bool set = false;
	int driver = -1;
	std::string device;

	json_t* toJson() const {
		json_t* j = json_object();
		json_object_set_new(j, "set", json_boolean(set));
		json_object_set_new(j, "driver", json_integer(driver));
		json_object_set_new(j, "deviceName", json_string(device.c_str()));
		return j;
	}
	void fromJson(json_t* j) {
		if (!j)
			return;
		json_t* s = json_object_get(j, "set");
		json_t* d = json_object_get(j, "driver");
		json_t* n = json_object_get(j, "deviceName");
		set = s ? json_boolean_value(s) : false;
		if (d)
			driver = json_integer_value(d);
		if (n)
			device = json_string_value(n);
	}
};

/** Settings a new adapter starts with. Only used when the user ticked "Save as defaults". */
struct Defaults {
	bool enabled = false;
	DeviceChoice midiIn, midiOut, audio;
	int midiInChannel = -1;
	int midiOutChannel = -1;
	bool loaded = false;

	std::string path() {
		return asset::user("MIDI-Adapter.json");
	}
	void load() {
		if (loaded)
			return;
		loaded = true;
		FILE* f = std::fopen(path().c_str(), "r");
		if (!f)
			return;
		json_error_t err;
		json_t* rootJ = json_loadf(f, 0, &err);
		std::fclose(f);
		if (!rootJ)
			return;
		// Files written by 2.0.1.x have no "enabled" key: treat them as off.
		json_t* eJ = json_object_get(rootJ, "enabled");
		enabled = eJ && json_boolean_value(eJ);
		midiIn.fromJson(json_object_get(rootJ, "midiIn"));
		midiOut.fromJson(json_object_get(rootJ, "midiOut"));
		audio.fromJson(json_object_get(rootJ, "audio"));
		json_t* j;
		if ((j = json_object_get(rootJ, "midiInChannel")))
			midiInChannel = json_integer_value(j);
		if ((j = json_object_get(rootJ, "midiOutChannel")))
			midiOutChannel = json_integer_value(j);
		json_decref(rootJ);
	}
	void save() {
		json_t* rootJ = json_object();
		json_object_set_new(rootJ, "enabled", json_boolean(enabled));
		json_object_set_new(rootJ, "midiIn", midiIn.toJson());
		json_object_set_new(rootJ, "midiOut", midiOut.toJson());
		json_object_set_new(rootJ, "audio", audio.toJson());
		json_object_set_new(rootJ, "midiInChannel", json_integer(midiInChannel));
		json_object_set_new(rootJ, "midiOutChannel", json_integer(midiOutChannel));
		FILE* f = std::fopen(path().c_str(), "w");
		if (f) {
			json_dumpf(rootJ, f, JSON_INDENT(2));
			std::fclose(f);
		}
		json_decref(rootJ);
	}
};

static Defaults defaults;

static bool midiInputAvailable(const DeviceChoice& c) {
	midi::Driver* driver = midi::getDriver(c.driver);
	if (!driver)
		return false;
	try {
		for (int id : driver->getInputDeviceIds())
			if (driver->getInputDeviceName(id) == c.device)
				return true;
	}
	catch (Exception& e) {
	}
	return false;
}

static bool midiOutputAvailable(const DeviceChoice& c) {
	midi::Driver* driver = midi::getDriver(c.driver);
	if (!driver)
		return false;
	try {
		for (int id : driver->getOutputDeviceIds())
			if (driver->getOutputDeviceName(id) == c.device)
				return true;
	}
	catch (Exception& e) {
	}
	return false;
}

static bool audioOutputAvailable(const DeviceChoice& c) {
	audio::Driver* driver = audio::getDriver(c.driver);
	if (!driver)
		return false;
	try {
		for (int id : driver->getDeviceIds())
			if (driver->getDeviceName(id) == c.device)
				return true;
	}
	catch (Exception& e) {
	}
	return false;
}

// ---------------------------------------------------------------------------
// Targets: a device setting inside some other module's saved state

enum TargetKind { TARGET_AUDIO, TARGET_MIDI_IN, TARGET_MIDI_OUT };

struct Target {
	int64_t moduleId;
	std::vector<std::string> path; // keys under the module's "data" object
	TargetKind kind;
	bool core; // VCV Core module (ticked by default on the primary adapter)
	std::string label;

	std::string key() const {
		std::string k = string::f("%lld", (long long) moduleId);
		for (const std::string& p : path)
			k += "/" + p;
		return k;
	}
};

static bool isCoreAudio(const std::string& slug) {
	return slug == "AudioInterface" || slug == "AudioInterface2" || slug == "AudioInterface16";
}
static bool isCoreMidiIn(const std::string& slug) {
	return slug == "MIDIToCVInterface" || slug == "MIDICCToCVInterface"
		|| slug == "MIDITriggerToCVInterface" || slug == "MIDI-Map";
}
static bool isCoreMidiOut(const std::string& slug) {
	return slug == "CV-MIDI" || slug == "CV-CC" || slug == "CV-Gate";
}

static bool containsOut(const std::string& s) {
	return string::lowercase(s).find("out") != std::string::npos;
}

struct FoundPort {
	std::vector<std::string> path;
	bool output;
};

/** Finds MIDI ports saved by non-Core modules: objects with a "driver" key plus
"deviceName" or "channel", and no audio fields. A key containing "out" on the
way down marks it as an output. */
static void findThirdPartyMidi(json_t* obj, std::vector<std::string>& path, int depth,
	std::vector<FoundPort>& found) {
	if (!json_is_object(obj) || depth > 4)
		return;
	if (json_object_get(obj, "driver")
		&& (json_object_get(obj, "deviceName") || json_object_get(obj, "channel"))
		&& !json_object_get(obj, "sampleRate") && !json_object_get(obj, "blockSize")) {
		if (!path.empty()) {
			FoundPort p;
			p.path = path;
			p.output = false;
			for (const std::string& k : path)
				if (containsOut(k))
					p.output = true;
			found.push_back(p);
		}
		return;
	}
	const char* k;
	json_t* v;
	json_object_foreach(obj, k, v) {
		if (!json_is_object(v))
			continue;
		path.push_back(k);
		findThirdPartyMidi(v, path, depth + 1, found);
		path.pop_back();
	}
}

/** -1 means "All channels" for inputs and "Modules Default" (leave each module's own channel) for outputs. */
static std::string channelName(int c, bool input = true) {
	if (c < 0)
		return input ? "All channels" : "Modules Default";
	return string::f("Channel %d", c + 1);
}

/** Reads the device settings object of a target inside a module's JSON (may be NULL). */
static json_t* targetNode(json_t* modJ, const std::vector<std::string>& path) {
	json_t* node = json_object_get(modJ, "data");
	for (const std::string& k : path)
		node = json_object_get(node, k.c_str());
	return node;
}

static std::string nodeDevice(json_t* node) {
	json_t* devJ = json_object_get(node, "deviceName");
	return json_is_string(devJ) ? json_string_value(devJ) : "";
}

// ---------------------------------------------------------------------------

struct MIDIAdapter : Module {
	enum ParamId { APPLY_PARAM, PARAMS_LEN };
	enum InputId { INPUTS_LEN };
	enum OutputId { OUTPUTS_LEN };
	enum LightId { APPLY_LIGHT, LIGHTS_LEN };

	DeviceChoice midiIn, midiOut, audioOut;
	int midiInChannel = -1; // -1 = all channels
	int midiOutChannel = -1; // -1 = keep each module's own channel; 0-15 = force that channel
	/** When on, every device/channel change is also written to the defaults file. */
	bool saveAsDefaults = false;
	/** First adapter in the patch: controls all Core targets by default and owns audio. */
	bool primary = true;
	bool initialized = false; // false until set up (fresh) or loaded from a patch
	/** Explicit on/off per target, keyed by Target::key(). Missing = default. */
	std::map<std::string, bool> claims;

	// UI-thread state (not saved)
	std::vector<Target> targets;
	std::set<int64_t> knownIds;
	/** Targets this adapter pushed a device into during this session (for the disconnect warning). */
	std::set<std::string> appliedKeys;
	/** Device each target was set to by the last APPLY. */
	std::map<std::string, std::string> appliedDevice;
	/** Device the controlled Audio module actually uses right now. */
	std::string actualAudio;
	std::string status;
	std::string warning;
	/** All current warnings, most important first. The panel takes turns showing them. */
	std::vector<std::string> warnings;
	/** When each non-audio problem was first seen (they must hold steady before showing). */
	std::map<std::string, double> seenSince;
	bool pending = false; // panel differs from what controlled modules use
	float flash = 0.f;
	float refreshTimer = 0.f;
	float audioTimer = 0.f;
	bool audioMissing = false;
	bool resetPending = false;
	bool needsRefresh = true;
	/** Counts engine frames. If it stops moving, the audio device that drives Rack has gone quiet. */
	std::atomic<uint64_t> frames{0};
	uint64_t lastFrames = 0;
	bool audioStalled = false;
	/** Seconds after APPLY during which a stall isn't counted (the device needs time to start). */
	float stallGrace = 0.f;
	/** Time since the last engine-frame sample. */
	float sampleTimer = 0.f;
	/** Consecutive silent samples; the warning needs two in a row. */
	int stallCount = 0;
	/** The device that stopped (not whatever is picked now). */
	std::string stalledDevice;
	/** APPLY was pressed while stalled; if audio still doesn't flow, Rack needs a restart. */
	bool retryPending = false;
	bool restartNeeded = false;
	/** Audio device APPLY tried to reconnect (named in "restart Rack"). */
	std::string retryDevice;
	/** Audio device the Audio module dropped (it was applied, now it's on something else or nothing). */
	std::string audioLost;
	/** Non-audio warnings must hold steady for a while before they show (devices flicker when one is switched off). */
	std::string candidate;
	double candidateSince = 0.0;

	MIDIAdapter() {
		config(PARAMS_LEN, INPUTS_LEN, OUTPUTS_LEN, LIGHTS_LEN);
		configButton(APPLY_PARAM, "Apply");
	}

	// Nothing on this module should be randomized.
	void onRandomize(const RandomizeEvent& e) override {}

	void process(const ProcessArgs& args) override {
		frames++;
	}
	// Keep counting when the user bypasses this module, so bypass isn't mistaken for a stalled device.
	void processBypass(const ProcessArgs& args) override {
		frames++;
	}

	/** Initialize: back to "Select Device" and default channels, Save as defaults off.
	Controlled modules are not touched until APPLY is pressed. */
	void onReset(const ResetEvent& e) override {
		// Keep the picks from before the first unapplied reset, so pressing the lit reset again can bring them back.
		if (!resetUnapplied) {
			if (preReset)
				json_decref(preReset);
			preReset = dataToJson();
		}
		Module::onReset(e);
		midiIn = DeviceChoice();
		midiOut = DeviceChoice();
		audioOut = DeviceChoice();
		midiInChannel = -1;
		midiOutChannel = -1;
		saveAsDefaults = false;
		resetPending = true;
		touched = true;
		resetUnapplied = true;
	}
	/** Reset was pressed and not yet APPLYed: the reset icon glows. Saved in the module state, so undoing the reset clears it. */
	bool resetUnapplied = false;
	/** Panel state from just before the unapplied reset (owned; NULL when not armed). */
	json_t* preReset = NULL;
	~MIDIAdapter() {
		if (preReset)
			json_decref(preReset);
	}
	void clearPreReset() {
		resetUnapplied = false;
		if (preReset)
			json_decref(preReset);
		preReset = NULL;
	}
	/** Nothing to reset: no devices or channels picked and Save as defaults off. */
	bool isInitial() {
		return !midiIn.set && !midiOut.set && !audioOut.set && midiInChannel < 0 && midiOutChannel < 0 && !saveAsDefaults;
	}
	/** Second press on a lit reset: put back the picks from before the reset. */
	void disarmReset() {
		json_t* j = preReset;
		preReset = NULL;
		resetUnapplied = false;
		if (j) {
			dataFromJson(j);
			json_decref(j);
		}
		refresh(true);
	}
	/** The panel was edited (or reset) since the last APPLY, so APPLY should glow even if it would just clear devices. */
	bool touched = false;

	DeviceChoice& choiceFor(TargetKind k) {
		return (k == TARGET_AUDIO) ? audioOut : (k == TARGET_MIDI_IN) ? midiIn : midiOut;
	}

	json_t* dataToJson() override {
		json_t* rootJ = json_object();
		json_object_set_new(rootJ, "midiIn", midiIn.toJson());
		json_object_set_new(rootJ, "midiInChannel", json_integer(midiInChannel));
		json_object_set_new(rootJ, "midiOut", midiOut.toJson());
		json_object_set_new(rootJ, "midiOutChannel", json_integer(midiOutChannel));
		json_object_set_new(rootJ, "audio", audioOut.toJson());
		json_object_set_new(rootJ, "saveAsDefaults", json_boolean(saveAsDefaults));
		json_object_set_new(rootJ, "primary", json_boolean(primary));
		json_object_set_new(rootJ, "resetUnapplied", json_boolean(resetUnapplied));
		if (resetUnapplied && preReset)
			json_object_set(rootJ, "preReset", preReset);
		json_t* claimsJ = json_object();
		for (auto& kv : claims)
			json_object_set_new(claimsJ, kv.first.c_str(), json_boolean(kv.second));
		json_object_set_new(rootJ, "claims", claimsJ);
		return rootJ;
	}

	void dataFromJson(json_t* rootJ) override {
		json_t* j;
		// "midi"/"channel" are the 2.0.1.x names for the MIDI input.
		if ((j = json_object_get(rootJ, "midiIn")) || (j = json_object_get(rootJ, "midi")))
			midiIn.fromJson(j);
		if ((j = json_object_get(rootJ, "midiInChannel")) || (j = json_object_get(rootJ, "channel")))
			midiInChannel = json_integer_value(j);
		midiOut.fromJson(json_object_get(rootJ, "midiOut"));
		if ((j = json_object_get(rootJ, "midiOutChannel")))
			midiOutChannel = json_integer_value(j);
		audioOut.fromJson(json_object_get(rootJ, "audio"));
		if ((j = json_object_get(rootJ, "saveAsDefaults")))
			saveAsDefaults = json_boolean_value(j);
		if ((j = json_object_get(rootJ, "primary")))
			primary = json_boolean_value(j);
		j = json_object_get(rootJ, "resetUnapplied");
		bool armed = j && json_boolean_value(j);
		json_t* pre = armed ? json_object_get(rootJ, "preReset") : NULL;
		if (pre)
			json_incref(pre);
		clearPreReset();
		resetUnapplied = armed;
		preReset = pre;
		claims.clear();
		json_t* claimsJ = json_object_get(rootJ, "claims");
		const char* k;
		json_t* v;
		json_object_foreach(claimsJ, k, v) {
			claims[k] = json_boolean_value(v);
		}
		initialized = true;
		needsRefresh = true;
	}

	/** All adapters in the patch, the primary first, then by module order. */
	static std::vector<MIDIAdapter*> allAdapters() {
		std::vector<MIDIAdapter*> out;
		for (int64_t id : APP->engine->getModuleIds()) {
			MIDIAdapter* a = dynamic_cast<MIDIAdapter*>(APP->engine->getModule(id));
			if (a)
				out.push_back(a);
		}
		std::stable_sort(out.begin(), out.end(), [](MIDIAdapter* a, MIDIAdapter* b) {
			return a->primary && !b->primary;
		});
		return out;
	}

	/** 1-based position among the patch's adapters (primary is 1). */
	int adapterNumber() {
		std::vector<MIDIAdapter*> all = allAdapters();
		for (size_t i = 0; i < all.size(); i++)
			if (all[i] == this)
				return (int) i + 1;
		return 1;
	}

	/** Targets shown on the CONTROLS list: MIDI only. Audio always follows the primary adapter. */
	bool visible(const Target& t) {
		return t.kind != TARGET_AUDIO;
	}

	bool ticked(const Target& t) {
		if (t.kind == TARGET_AUDIO)
			return primary && t.core;
		auto it = claims.find(t.key());
		if (it != claims.end())
			return it->second;
		return primary && t.core;
	}

	MIDIAdapter* otherOwner(const Target& t) {
		for (MIDIAdapter* a : allAdapters()) {
			if (a != this && a->ticked(t))
				return a;
		}
		return NULL;
	}

	void writeDefaults() {
		defaults.enabled = true;
		defaults.midiIn = midiIn;
		defaults.midiOut = midiOut;
		defaults.audio = audioOut;
		defaults.midiInChannel = midiInChannel;
		defaults.midiOutChannel = midiOutChannel;
		defaults.save();
	}

	void setSaveAsDefaults(bool on) {
		saveAsDefaults = on;
		if (on) {
			writeDefaults();
		}
		else {
			defaults.enabled = false;
			defaults.save();
		}
	}

	/** Call after any device or channel change. Nothing is pushed until APPLY. */
	void choicesChanged() {
		touched = true;
		// A new pick after a reset abandons the reset: the light goes off, the cleared picks stay cleared.
		clearPreReset();
		if (saveAsDefaults)
			writeDefaults();
		refresh(true);
	}

	/** Called once on the UI thread when the module first appears. */
	void setup() {
		defaults.load();
		if (!initialized) {
			// Freshly added: start at "Select Device" unless the user saved defaults.
			initialized = true;
			primary = true;
			for (MIDIAdapter* a : allAdapters())
				if (a != this && a->primary)
					primary = false;
			if (defaults.enabled) {
				midiIn = defaults.midiIn;
				midiOut = defaults.midiOut;
				audioOut = defaults.audio;
				midiInChannel = defaults.midiInChannel;
				midiOutChannel = defaults.midiOutChannel;
			}
		}
		else if (primary && defaults.enabled) {
			// Loaded from a patch. If its devices aren't on this computer, show the saved defaults
			// (still nothing changes until APPLY).
			if (midiIn.set && defaults.midiIn.set && !midiInputAvailable(midiIn))
				midiIn = defaults.midiIn;
			if (midiOut.set && defaults.midiOut.set && !midiOutputAvailable(midiOut))
				midiOut = defaults.midiOut;
			if (audioOut.set && defaults.audio.set && !audioOutputAvailable(audioOut))
				audioOut = defaults.audio;
		}
	}

	/** Rebuilds the target list. Called when the set of modules changes. */
	void scan() {
		targets.clear();
		std::map<std::string, int> counts;
		for (int64_t id : APP->engine->getModuleIds()) {
			Module* m = APP->engine->getModule(id);
			if (!m || !m->model || !m->model->plugin || dynamic_cast<MIDIAdapter*>(m))
				continue;
			const std::string& plug = m->model->plugin->slug;
			const std::string& slug = m->model->slug;
			if (plug == "Core") {
				Target t;
				t.moduleId = id;
				t.core = true;
				if (isCoreAudio(slug)) {
					t.kind = TARGET_AUDIO;
					t.path.push_back("audio");
				}
				else if (isCoreMidiIn(slug)) {
					t.kind = TARGET_MIDI_IN;
					t.path.push_back("midi");
				}
				else if (isCoreMidiOut(slug)) {
					t.kind = TARGET_MIDI_OUT;
					t.path.push_back("midi");
				}
				else
					continue;
				int n = ++counts[plug + "/" + slug];
				t.label = m->model->name + string::f(" %d", n);
				targets.push_back(t);
				continue;
			}
			// Third-party modules with their own MIDI ports.
			// moduleToJson takes the engine lock, so this can't race with process().
			json_t* modJ = APP->engine->moduleToJson(m);
			if (!modJ)
				continue;
			std::vector<std::string> path;
			std::vector<FoundPort> found;
			findThirdPartyMidi(json_object_get(modJ, "data"), path, 0, found);
			json_decref(modJ);
			if (found.empty())
				continue;
			int n = ++counts[plug + "/" + slug];
			for (const FoundPort& p : found) {
				Target t;
				t.moduleId = id;
				t.core = false;
				t.kind = p.output ? TARGET_MIDI_OUT : TARGET_MIDI_IN;
				t.path = p.path;
				t.label = m->model->name + string::f(" %d", n);
				targets.push_back(t);
			}
		}
	}

	/** Pushes what the panel shows into one target. "Select Device" clears its device.
	Returns true if it changed something. */
	bool applyTarget(const Target& t, history::ComplexAction* hist, bool force = false) {
		const DeviceChoice& c = choiceFor(t.kind);
		Module* m = APP->engine->getModule(t.moduleId);
		if (!m)
			return false;
		int channel = (t.kind == TARGET_MIDI_IN) ? midiInChannel : (t.kind == TARGET_MIDI_OUT) ? midiOutChannel : -1;
		bool setChannel = c.set && (t.kind == TARGET_MIDI_IN || (t.kind == TARGET_MIDI_OUT && channel >= 0));

		json_t* oldJ = APP->engine->moduleToJson(m);
		if (!oldJ)
			return false;
		json_t* newJ = json_deep_copy(oldJ);
		json_t* node = json_object_get(newJ, "data");
		if (!node) {
			node = json_object();
			json_object_set_new(newJ, "data", node);
		}
		for (const std::string& k : t.path) {
			json_t* next = json_object_get(node, k.c_str());
			if (!json_is_object(next)) {
				next = json_object();
				json_object_set_new(node, k.c_str(), next);
			}
			node = next;
		}

		if (c.set) {
			json_object_set_new(node, "driver", json_integer(c.driver));
			json_object_set_new(node, "deviceName", json_string(c.device.c_str()));
		}
		else {
			// No device: an empty name matches nothing, so the module ends up on "(No device)".
			json_object_set_new(node, "deviceName", json_string(""));
		}
		if (setChannel)
			json_object_set_new(node, "channel", json_integer(channel));

		if (!force && json_equal(oldJ, newJ)) {
			json_decref(oldJ);
			json_decref(newJ);
			return false;
		}
		APP->engine->moduleFromJson(m, newJ);

		if (hist) {
			history::ModuleChange* h = new history::ModuleChange;
			h->moduleId = t.moduleId;
			h->oldModuleJ = oldJ;
			h->newModuleJ = newJ;
			hist->push(h);
		}
		else {
			json_decref(oldJ);
			json_decref(newJ);
		}
		return true;
	}

	/** APPLY: push the panel to every controlled module. Must run on the UI thread. */
	void applyNow() {
		touched = false;
		clearPreReset();
		bool force = audioStalled || !audioLost.empty();
		if (force) {
			retryPending = true;
			retryDevice = audioStalled ? stalledDevice : audioLost;
		}
		restartNeeded = false;
		// Start fresh: give the (possibly new) device time to start before checking for a stall.
		audioStalled = false;
		stallCount = 0;
		stallGrace = 3.f;
		sampleTimer = 0.f;
		lastFrames = frames.load();
		scan();
		history::ComplexAction* hist = new history::ComplexAction;
		hist->name = "MIDI-Adapter apply";
		for (const Target& t : targets) {
			if (!ticked(t))
				continue;
			// While audio is stalled, re-send the audio device even if unchanged so Rack reopens it.
			applyTarget(t, hist, force && t.kind == TARGET_AUDIO);
			if (choiceFor(t.kind).set) {
				appliedKeys.insert(t.key());
				appliedDevice[t.key()] = choiceFor(t.kind).device;
			}
			else {
				appliedKeys.erase(t.key());
				appliedDevice.erase(t.key());
			}
		}
		if (hist->isEmpty())
			delete hist;
		else
			APP->history->push(hist);
		flash = 0.3f;
		refresh(true);
	}

	/** Is the target currently using this adapter's device (ignoring channel)? */
	bool usesOurDevice(const Target& t, json_t* node) {
		const DeviceChoice& c = choiceFor(t.kind);
		if (!c.set)
			return false;
		json_t* drvJ = json_object_get(node, "driver");
		return drvJ && json_integer_value(drvJ) == c.driver && nodeDevice(node) == c.device;
	}

	/** Would APPLY leave this target unchanged? */
	bool matchesPanel(const Target& t, json_t* node) {
		const DeviceChoice& c = choiceFor(t.kind);
		if (!c.set)
			return nodeDevice(node).empty();
		if (!usesOurDevice(t, node))
			return false;
		int channel = (t.kind == TARGET_MIDI_IN) ? midiInChannel : midiOutChannel;
		if (t.kind == TARGET_MIDI_IN || (t.kind == TARGET_MIDI_OUT && channel >= 0)) {
			json_t* chJ = json_object_get(node, "channel");
			return chJ && json_integer_value(chJ) == channel;
		}
		return true;
	}

	/** Recomputes the status line, the APPLY glow and the warning. */
	void refresh(bool checkAudio) {
		int a = 0, mi = 0;
		bool differs = false;
		std::string lost;
		std::string audioDev;
		std::string lostAudio;
		for (const Target& t : targets) {
			if (!ticked(t))
				continue;
			Module* m = APP->engine->getModule(t.moduleId);
			if (!m)
				continue;
			json_t* modJ = APP->engine->moduleToJson(m);
			json_t* node = targetNode(modJ, t.path);
			bool ours = usesOurDevice(t, node);
			std::string dev = nodeDevice(node);
			if (t.kind == TARGET_AUDIO && audioDev.empty())
				audioDev = dev;
			if (ours) {
				if (t.kind == TARGET_AUDIO)
					a++;
				else
					mi++;
			}
			// Lost: the module dropped the device APPLY gave it (compare with what was applied,
			// not the panel, so picking a new device doesn't fake a disconnect).
			if (lost.empty() && appliedKeys.count(t.key())) {
				auto it = appliedDevice.find(t.key());
				if (it != appliedDevice.end() && !it->second.empty() && dev != it->second)
					lost = it->second;
			}
			if (t.kind == TARGET_AUDIO && lostAudio.empty() && appliedKeys.count(t.key())) {
				auto it = appliedDevice.find(t.key());
				if (it != appliedDevice.end() && !it->second.empty() && dev != it->second)
					lostAudio = it->second;
			}
			if (!matchesPanel(t, node))
				differs = true;
			json_decref(modJ);
		}
		actualAudio = audioDev;
		if (primary)
			status = string::f("Updated: %d MIDI \xc2\xb7 %d audio", mi, a);
		else
			status = string::f("Updated: %d MIDI", mi);
		// Only glow when there's something to push; a blank panel would just clear devices.
		pending = differs && (touched || midiIn.set || midiOut.set || (primary && audioOut.set));
		// A reset that leaves nothing for APPLY to push (it only threw away unapplied picks) isn't armed.
		if (resetUnapplied && !differs)
			clearPreReset();

		if (checkAudio)
			audioMissing = primary && audioOut.set && !audioOutputAvailable(audioOut);
		audioLost = lostAudio;

		// After an APPLY that tried to reconnect audio: once the grace period is over, if the
		// Audio module still isn't playing that device, Rack itself has to be restarted.
		bool audioProblem = audioStalled || !audioLost.empty();
		if (stallGrace <= 0.f) {
			if (audioProblem && retryPending)
				restartNeeded = true;
			if (!audioProblem) {
				retryPending = false;
				restartNeeded = false;
			}
		}

		std::vector<std::string> w;
		// Audio first: when the audio interface drops, other devices often flicker too.
		if (restartNeeded)
			w.push_back(retryDevice + ": restart Rack");
		else if (audioStalled)
			w.push_back(stalledDevice + " disconnected");
		else if (!audioLost.empty())
			w.push_back(audioLost + " disconnected");

		// Other problems must hold steady for 3.5 s, and aren't counted while audio is
		// stopping or restarting (devices flicker then).
		std::vector<std::string> c;
		if (midiIn.set && !midiInputAvailable(midiIn))
			c.push_back(midiIn.device + " not found");
		if (midiOut.set && !midiOutputAvailable(midiOut))
			c.push_back(midiOut.device + " not found");
		if (audioMissing)
			c.push_back(audioOut.device + " not found");
		if (!lost.empty())
			c.push_back(lost + " disconnected");
		double now = system::getTime();
		bool settling = (stallCount > 0 && !audioStalled) || stallGrace > 0.f;
		std::map<std::string, double> seen;
		for (const std::string& x : c) {
			auto it = seenSince.find(x);
			double since = (it != seenSince.end()) ? it->second : now;
			seen[x] = since;
			if (!settling && now - since >= 3.5 && std::find(w.begin(), w.end(), x) == w.end())
				w.push_back(x);
		}
		seenSince = seen;
		warnings = w;
		warning = w.empty() ? "" : w[0];
	}

	void setTicked(const Target& t, bool on) {
		claims[t.key()] = on;
		if (on) {
			for (MIDIAdapter* a : allAdapters()) {
				if (a != this) {
					a->claims[t.key()] = false;
					a->appliedKeys.erase(t.key());
					a->appliedDevice.erase(t.key());
					a->needsRefresh = true;
				}
			}
		}
		else {
			appliedKeys.erase(t.key());
			appliedDevice.erase(t.key());
		}
		refresh(false);
	}

	/** Is a controlled audio module set to our audio device? */
	bool appliedAudio() {
		for (const Target& t : targets)
			if (t.kind == TARGET_AUDIO && ticked(t) && appliedKeys.count(t.key()))
				return true;
		return false;
	}

	/** Called every frame from the widget. */
	bool wasBypassed = false;

	void uiStep() {
		// Bypassed: no checks, no warnings. Settings stay; a fresh check starts when it's turned back on.
		if (isBypassed()) {
			wasBypassed = true;
			warnings.clear();
			warning = "";
			audioStalled = false;
			stallCount = 0;
			seenSince.clear();
			retryPending = false;
			restartNeeded = false;
			return;
		}
		if (wasBypassed) {
			wasBypassed = false;
			needsRefresh = true;
			stallGrace = 3.f;
			sampleTimer = 0.f;
			lastFrames = frames.load();
		}
		if (resetPending) {
			resetPending = false;
			setSaveAsDefaults(false);
			needsRefresh = true;
		}
		// If the primary adapter was deleted, the first remaining adapter takes over.
		if (!primary) {
			std::vector<MIDIAdapter*> all = allAdapters();
			bool anyPrimary = false;
			for (MIDIAdapter* a : all)
				anyPrimary = anyPrimary || a->primary;
			if (!anyPrimary && !all.empty() && all[0] == this) {
				primary = true;
				needsRefresh = true;
			}
		}
		std::vector<int64_t> ids = APP->engine->getModuleIds();
		std::set<int64_t> idSet(ids.begin(), ids.end());
		if (idSet != knownIds) {
			// Modules added or removed: rescan, but never push anything automatically.
			knownIds = idSet;
			scan();
			needsRefresh = true;
		}
		float dt = APP->window->getLastFrameDuration();
		refreshTimer += dt;
		sampleTimer += dt;
		if (stallGrace > 0.f)
			stallGrace -= dt;
		audioTimer += dt;
		if (needsRefresh || refreshTimer > 1.5f) {
			// Listing audio devices can be slow, so that part runs every 5 s.
			bool checkAudio = needsRefresh || audioTimer > 5.f;
			if (checkAudio)
				audioTimer = 0.f;
			// Engine frames stop when the audio device driving Rack goes silent.
			// Sample at most every ~1.4 s, and only warn after two silent samples in a row.
			if (sampleTimer >= 1.4f) {
				uint64_t f = frames.load();
				bool silent = primary && stallGrace <= 0.f && f == lastFrames && !actualAudio.empty();
				lastFrames = f;
				sampleTimer = 0.f;
				stallCount = silent ? stallCount + 1 : 0;
				bool wasStalled = audioStalled;
				audioStalled = stallCount >= 2;
				if (audioStalled && !wasStalled)
					stalledDevice = actualAudio;
				if (audioStalled != wasStalled)
					checkAudio = true;
			}
			needsRefresh = false;
			refreshTimer = 0.f;
			refresh(checkAudio);
		}
		if (flash > 0.f)
			flash -= dt;
	}
};

// ---------------------------------------------------------------------------
// Panel widgets (styled after VCV MIDI-CV)

static const NVGcolor TEXT_BRIGHT = nvgRGB(0xed, 0xed, 0xed);
static const NVGcolor TEXT_DIM = nvgRGB(0x9a, 0x9a, 0x9a);
static const NVGcolor TEXT_OFF = nvgRGB(0x5a, 0x5a, 0x5a);
static const NVGcolor TEXT_FAINT = nvgRGB(0x77, 0x77, 0x77);
static const NVGcolor TEXT_WARN = nvgRGB(0xf0, 0xa0, 0x40);
static const NVGcolor LED_YELLOW = nvgRGB(0xff, 0xd7, 0x14);
static const NVGcolor LED_DIM = nvgRGB(0x6e, 0x63, 0x20);

/** Rack's own panel fonts. Fonts must be loaded inside draw(), not cached.
Note: a valid NanoVG font handle can be 0 (DejaVu is Rack's first font), so test handle < 0. */
static std::shared_ptr<window::Font> panelFont(bool bold) {
	return APP->window->loadFont(asset::system(bold ? "res/fonts/Nunito-Bold.ttf" : "res/fonts/DejaVuSans.ttf"));
}
static std::shared_ptr<window::Font> ledFont() {
	return APP->window->loadFont(asset::system("res/fonts/ShareTechMono-Regular.ttf"));
}

struct PanelLabel : TransparentWidget {
	std::string text;
	float size = 8.5f;
	NVGcolor color = TEXT_DIM;
	bool bold = true;
	bool left = false;
	/** If set, drawn greyed out on a non-primary adapter (the audio header). */
	MIDIAdapter* primaryOnly = NULL;

	void draw(const DrawArgs& args) override {
		std::shared_ptr<window::Font> font = panelFont(bold);
		if (!font || font->handle < 0)
			return;
		nvgFontFaceId(args.vg, font->handle);
		nvgFontSize(args.vg, size);
		nvgTextLetterSpacing(args.vg, 0.4f);
		nvgFillColor(args.vg, (primaryOnly && !primaryOnly->primary) ? TEXT_OFF : color);
		nvgTextAlign(args.vg, (left ? NVG_ALIGN_LEFT : NVG_ALIGN_CENTER) | NVG_ALIGN_MIDDLE);
		nvgText(args.vg, left ? 0.f : box.size.x / 2, box.size.y / 2, text.c_str(), NULL);
	}
};

/** "MIDI ▸ ADAPTER" title. The arrow is drawn as a shape so it doesn't depend on font glyphs. */
struct TitleLabel : TransparentWidget {
	void draw(const DrawArgs& args) override {
		std::shared_ptr<window::Font> font = panelFont(true);
		if (!font || font->handle < 0)
			return;
		const char* a = "MIDI";
		const char* b = "ADAPTER";
		float size = 12.f, gap = 4.f, arrow = 5.f;
		nvgFontFaceId(args.vg, font->handle);
		nvgFontSize(args.vg, size);
		nvgTextLetterSpacing(args.vg, 0.6f);
		float bounds[4];
		float wa = nvgTextBounds(args.vg, 0, 0, a, NULL, bounds);
		float wb = nvgTextBounds(args.vg, 0, 0, b, NULL, bounds);
		float total = wa + gap + arrow + gap + wb;
		// Scale so the title spans about 78% of the panel width.
		float k = (box.size.x * 0.78f) / total;
		size *= k;
		gap *= k;
		arrow *= k;
		nvgFontSize(args.vg, size);
		nvgTextLetterSpacing(args.vg, 0.6f * k);
		wa = nvgTextBounds(args.vg, 0, 0, a, NULL, bounds);
		wb = nvgTextBounds(args.vg, 0, 0, b, NULL, bounds);
		total = wa + gap + arrow + gap + wb;
		float x = (box.size.x - total) / 2, y = box.size.y / 2;
		nvgFillColor(args.vg, TEXT_BRIGHT);
		nvgTextAlign(args.vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
		nvgText(args.vg, x, y, a, NULL);
		float ax = x + wa + gap;
		nvgBeginPath(args.vg);
		nvgMoveTo(args.vg, ax, y - arrow * 0.6f);
		nvgLineTo(args.vg, ax + arrow, y);
		nvgLineTo(args.vg, ax, y + arrow * 0.6f);
		nvgClosePath(args.vg);
		nvgFill(args.vg);
		nvgText(args.vg, ax + arrow + gap, y, b, NULL);
	}
};

/** Status count (always shown) + warning line under the APPLY button. */
struct StatusText : TransparentWidget {
	MIDIAdapter* module = NULL;

	void draw(const DrawArgs& args) override {
		std::shared_ptr<window::Font> font = panelFont(false); // DejaVu has the · and ⚠ glyphs
		if (!font || font->handle < 0)
			return;
		nvgFontFaceId(args.vg, font->handle);
		nvgTextAlign(args.vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
		nvgFontSize(args.vg, 7.f);
		std::string status = module ? module->status : "Updated: 0 MIDI \xc2\xb7 0 audio";
		nvgFillColor(args.vg, TEXT_DIM);
		nvgText(args.vg, box.size.x / 2, box.size.y / 2, status.c_str(), NULL);
	}
};

/** Warning line: fixed spot between CONTROLS and MISC, blank when all is well. */
struct WarningText : TransparentWidget {
	MIDIAdapter* module = NULL;

	void draw(const DrawArgs& args) override {
		std::shared_ptr<window::Font> font = panelFont(false);
		if (!font || font->handle < 0)
			return;
		nvgFontFaceId(args.vg, font->handle);
		nvgTextAlign(args.vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
		nvgFontSize(args.vg, 7.f);
		if (module && !module->warnings.empty()) {
			// Several problems: take turns every 3 s, with a dot per problem underneath.
			size_t n = module->warnings.size();
			size_t cur = (size_t) (system::getTime() / 3.0) % n;
			if (n > 1) {
				for (size_t i = 0; i < n; i++) {
					nvgBeginPath(args.vg);
					nvgCircle(args.vg, box.size.x / 2 + ((float) i - (n - 1) / 2.f) * 5.f, 13.5f, 1.2f);
					nvgFillColor(args.vg, i == cur ? TEXT_WARN : nvgRGB(0x5a, 0x4a, 0x30));
					nvgFill(args.vg);
				}
			}
			nvgFillColor(args.vg, TEXT_WARN);
			// Trim long device names so the line fits the panel.
			std::string w = "\xe2\x9a\xa0 " + module->warnings[cur];
			float bounds[4];
			while (w.size() > 8 && nvgTextBounds(args.vg, 0, 0, w.c_str(), NULL, bounds) > box.size.x) {
				w.pop_back();
				while (!w.empty() && (w.back() & 0xC0) == 0x80)
					w.pop_back(); // don't cut a UTF-8 character in half
			}
			// Centered between APPLY and the Updated line: the text alone, or text + dots as a block.
			nvgText(args.vg, box.size.x / 2, n > 1 ? 5.5f : 8.75f, w.c_str(), NULL);
		}
	}
};

/** "Save as defaults" checkbox. */
struct DefaultsCheckbox : OpaqueWidget {
	MIDIAdapter* module = NULL;

	void draw(const DrawArgs& args) override {
		bool on = module && module->saveAsDefaults;
		nvgBeginPath(args.vg);
		nvgRoundedRect(args.vg, 0.5f, 1.f, 10.f, 10.f, 2.f);
		nvgFillColor(args.vg, on ? LED_YELLOW : nvgRGB(0x11, 0x11, 0x11));
		nvgFill(args.vg);
		nvgStrokeColor(args.vg, nvgRGB(0x77, 0x77, 0x77));
		nvgStrokeWidth(args.vg, 1.f);
		nvgStroke(args.vg);
		if (on) {
			nvgBeginPath(args.vg);
			nvgMoveTo(args.vg, 2.8f, 6.f);
			nvgLineTo(args.vg, 5.f, 8.3f);
			nvgLineTo(args.vg, 9.f, 3.8f);
			nvgStrokeColor(args.vg, nvgRGB(0x11, 0x11, 0x11));
			nvgStrokeWidth(args.vg, 1.5f);
			nvgStroke(args.vg);
		}
		std::shared_ptr<window::Font> font = panelFont(false);
		if (font && font->handle >= 0) {
			nvgFontFaceId(args.vg, font->handle);
			nvgFontSize(args.vg, 8.f);
			nvgFillColor(args.vg, TEXT_BRIGHT);
			nvgTextAlign(args.vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
			nvgText(args.vg, 15.f, 6.f, "Save as defaults", NULL);
		}
	}

	void onButton(const ButtonEvent& e) override {
		if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_LEFT && module) {
			module->setSaveAsDefaults(!module->saveAsDefaults);
			e.consume(this);
		}
		OpaqueWidget::onButton(e);
	}
};

/** APPLY: a wide pill button. Glows amber while the panel has changes not yet applied. */
struct ApplyButton : OpaqueWidget {
	MIDIAdapter* module = NULL;
	bool pressed = false;
	bool hover = false;

	void draw(const DrawArgs& args) override {
		bool off = module && module->isBypassed();
		bool pending = module && module->pending && !off;
		bool lit = !off && (pressed || (module && module->flash > 0.f));
		float r = box.size.y / 2;
		nvgBeginPath(args.vg);
		nvgRoundedRect(args.vg, 0.8f, 0.8f, box.size.x - 1.6f, box.size.y - 1.6f, r);
		nvgFillColor(args.vg, nvgRGB(0x2b, 0x2b, 0x2b));
		nvgFill(args.vg);
		nvgStrokeColor(args.vg, pending ? TEXT_WARN : (hover ? nvgRGB(0xaa, 0xaa, 0xaa) : nvgRGB(0x88, 0x88, 0x88)));
		nvgStrokeWidth(args.vg, 1.6f);
		nvgStroke(args.vg);
		nvgBeginPath(args.vg);
		nvgRoundedRect(args.vg, 3.f, 3.f, box.size.x - 6.f, box.size.y - 6.f, r - 3.f);
		nvgFillColor(args.vg, lit ? nvgRGB(0xe8, 0xe8, 0xe8) : pending ? nvgRGB(0x3a, 0x2a, 0x10) : nvgRGB(0x3a, 0x3a, 0x3a));
		nvgFill(args.vg);
		std::shared_ptr<window::Font> font = panelFont(true);
		if (font && font->handle >= 0) {
			nvgFontFaceId(args.vg, font->handle);
			nvgFontSize(args.vg, 8.5f);
			nvgTextLetterSpacing(args.vg, 0.8f);
			nvgFillColor(args.vg, lit ? nvgRGB(0x11, 0x11, 0x11) : pending ? TEXT_WARN : off ? TEXT_OFF : TEXT_BRIGHT);
			nvgTextAlign(args.vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
			nvgText(args.vg, box.size.x / 2, box.size.y / 2 + 0.5f, "APPLY", NULL);
		}
	}
	void onEnter(const EnterEvent& e) override {
		hover = true;
	}
	void onLeave(const LeaveEvent& e) override {
		hover = false;
		pressed = false;
	}
	void onButton(const ButtonEvent& e) override {
		if (e.button == GLFW_MOUSE_BUTTON_LEFT) {
			if (e.action == GLFW_PRESS) {
				if (module && module->isBypassed()) {
					e.consume(this);
					return; // bypassed: APPLY does nothing
				}
				pressed = true;
				if (module)
					module->applyNow();
			}
			else if (e.action == GLFW_RELEASE) {
				pressed = false;
			}
			e.consume(this);
		}
		OpaqueWidget::onButton(e);
	}
	void onDragEnd(const DragEndEvent& e) override {
		pressed = false;
	}
};

/** "OUTCAST LABS": opens the plugin's page (Ko-fi until there's a Library page). */
struct BrandLink : OpaqueWidget {
	bool hover = false;

	void draw(const DrawArgs& args) override {
		std::shared_ptr<window::Font> font = panelFont(true);
		if (!font || font->handle < 0)
			return;
		nvgFontFaceId(args.vg, font->handle);
		nvgFontSize(args.vg, 7.5f);
		nvgTextLetterSpacing(args.vg, 0.7f);
		nvgFillColor(args.vg, hover ? LED_YELLOW : nvgRGB(0xb0, 0xb0, 0xb0));
		nvgTextAlign(args.vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
		nvgText(args.vg, box.size.x / 2, box.size.y / 2, "OUTCAST LABS", NULL);
	}
	void onEnter(const EnterEvent& e) override {
		hover = true;
	}
	void onLeave(const LeaveEvent& e) override {
		hover = false;
	}
	void onButton(const ButtonEvent& e) override {
		if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_LEFT) {
			std::string url = pluginInstance->donateUrl.empty() ? pluginInstance->pluginUrl : pluginInstance->donateUrl;
			if (!url.empty())
				system::openBrowser(url);
			e.consume(this);
		}
		OpaqueWidget::onButton(e);
	}
};

/** Rack's LedDisplay look (copied from app/LedDisplay.cpp) so our list matches the device displays. */
static void drawLedDisplayBg(NVGcontext* vg, float w, float h) {
	nvgBeginPath(vg);
	nvgRect(vg, 0, 0, w, h);
	NVGcolor topColor = nvgRGB(0x22, 0x22, 0x22);
	NVGcolor bottomColor = nvgRGB(0x12, 0x12, 0x12);
	nvgFillPaint(vg, nvgLinearGradient(vg, 0.0, 0.0, 0.0, 25.0, topColor, bottomColor));
	nvgFill(vg);
	auto line = [&](float y, NVGcolor c) {
		nvgBeginPath(vg);
		nvgMoveTo(vg, 0.0, y);
		nvgLineTo(vg, w, y);
		nvgStrokeColor(vg, c);
		nvgStrokeWidth(vg, 1.0);
		nvgStroke(vg);
	};
	line(-0.5f, nvgRGBAf(0, 0, 0, 0.24f));
	line(h + 0.5f, nvgRGBAf(1, 1, 1, 0.25f));
	line(2.5f, nvgRGBAf(1, 1, 1, 0.20f));
	line(h - 2.5f, nvgRGBAf(1, 1, 1, 0.20f));
	nvgBeginPath(vg);
	nvgRect(vg, 1, 1, w - 2, h - 2);
	nvgStrokeColor(vg, bottomColor);
	nvgStrokeWidth(vg, 2.0);
	nvgStroke(vg);
}

/** Section header: a full-width band with its label centered. */
struct HeaderBand : TransparentWidget {
	std::string text;
	/** If set, the label is greyed out on a non-primary adapter (the audio header). */
	MIDIAdapter* primaryOnly = NULL;

	void draw(const DrawArgs& args) override {
		nvgBeginPath(args.vg);
		nvgRect(args.vg, 0, 0, box.size.x, box.size.y);
		nvgFillColor(args.vg, nvgRGB(0x34, 0x34, 0x35));
		nvgFill(args.vg);
		nvgBeginPath(args.vg);
		// Same faint light line Rack's LedDisplay draws under its bottom edge, so every
		// header looks identical whether or not a display sits right above it.
		nvgMoveTo(args.vg, 0, 0.5f);
		nvgLineTo(args.vg, box.size.x, 0.5f);
		nvgStrokeColor(args.vg, nvgRGBAf(1, 1, 1, 0.25f));
		nvgStrokeWidth(args.vg, 1.f);
		nvgStroke(args.vg);
		std::shared_ptr<window::Font> font = panelFont(true);
		if (!font || font->handle < 0)
			return;
		nvgFontFaceId(args.vg, font->handle);
		float fs = 9.5f, ls = 0.4f;
		float bounds[4];
		nvgFontSize(args.vg, fs);
		nvgTextLetterSpacing(args.vg, ls);
		float maxW = box.size.x - 6.f;
		// Long labels (CONTROLLED DEVICES): tighten the spacing first, shrink only if still too wide.
		if (nvgTextBounds(args.vg, 0, 0, text.c_str(), NULL, bounds) > maxW) {
			ls = 0.f;
			nvgTextLetterSpacing(args.vg, ls);
			float w = nvgTextBounds(args.vg, 0, 0, text.c_str(), NULL, bounds);
			if (w > maxW) {
				fs *= maxW / w;
				nvgFontSize(args.vg, fs);
			}
		}
		nvgFillColor(args.vg, (primaryOnly && !primaryOnly->primary) ? TEXT_OFF : nvgRGB(0xa8, 0xa8, 0xa8));
		nvgTextAlign(args.vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
		nvgText(args.vg, box.size.x / 2, box.size.y / 2 + 0.3f, text.c_str(), NULL);
	}
};

/** Face of the small raised square buttons (power, info). */
static void drawRaisedFace(NVGcontext* vg, float w, float h, bool hover) {
	float r = 2.5f;
	nvgBeginPath(vg);
	nvgRoundedRect(vg, 0.f, 0.8f, w, h, r);
	nvgFillColor(vg, nvgRGB(0x0c, 0x0c, 0x0c));
	nvgFill(vg);
	nvgBeginPath(vg);
	nvgRoundedRect(vg, 0.f, 0.f, w, h, r);
	nvgFillPaint(vg, nvgLinearGradient(vg, 0, 0, 0, h,
		hover ? nvgRGB(0x55, 0x55, 0x55) : nvgRGB(0x4a, 0x4a, 0x4a), nvgRGB(0x2a, 0x2a, 0x2a)));
	nvgFill(vg);
	nvgStrokeColor(vg, nvgRGB(0x11, 0x11, 0x11));
	nvgStrokeWidth(vg, 0.6f);
	nvgStroke(vg);
	nvgBeginPath(vg);
	nvgMoveTo(vg, r, 0.7f);
	nvgLineTo(vg, w - r, 0.7f);
	nvgStrokeColor(vg, nvgRGB(0x6a, 0x6a, 0x6a));
	nvgStrokeWidth(vg, 0.6f);
	nvgStroke(vg);
}

/** Small raised button with a hover tooltip. */
struct TopButton : OpaqueWidget {
	bool hover = false;
	ui::Tooltip* tooltip = NULL;
	virtual std::string tip() {
		return "";
	}
	void showTip(bool on) {
		if (on && !tooltip && !tip().empty() && settings::tooltips) {
			tooltip = new ui::Tooltip;
			tooltip->text = tip();
			APP->scene->addChild(tooltip);
		}
		else if (!on && tooltip) {
			APP->scene->removeChild(tooltip);
			delete tooltip;
			tooltip = NULL;
		}
	}
	~TopButton() {
		showTip(false);
	}
	void onEnter(const EnterEvent& e) override {
		hover = true;
		showTip(true);
	}
	void onLeave(const LeaveEvent& e) override {
		hover = false;
		showTip(false);
	}
};

/** Reset: same as right-click > Initialize (undoable). Only resets this adapter; APPLY pushes it. */
struct ResetButton : TopButton {
	ModuleWidget* mw = NULL;
	std::string tip() override {
		return tipIfOn();
	}
	MIDIAdapter* am() {
		return mw ? (MIDIAdapter*) mw->module : NULL;
	}
	bool lit() {
		MIDIAdapter* m = am();
		return m && !m->isBypassed() && m->resetUnapplied;
	}
	/** Disabled while bypassed, or when there's nothing to reset (unless lit, so it can be cancelled). */
	bool off() {
		MIDIAdapter* m = am();
		return m && (m->isBypassed() || (!m->resetUnapplied && m->isInitial()));
	}
	std::string tipIfOn() {
		return off() ? "" : lit() ? "Cancel reset" : "Reset adapter";
	}
	void draw(const DrawArgs& args) override {
		drawRaisedFace(args.vg, box.size.x, box.size.y, hover && !off());
		float cx = box.size.x / 2, cy = box.size.y / 2 + 0.3f, r = box.size.y * 0.29f;
		nvgStrokeColor(args.vg, off() ? nvgRGB(0x8a, 0x8a, 0x8a) : lit() ? LED_YELLOW : nvgRGB(0xd8, 0xd8, 0xd8));
		nvgStrokeWidth(args.vg, 1.1f);
		nvgLineCap(args.vg, NVG_ROUND);
		nvgLineJoin(args.vg, NVG_ROUND);
		// Circular arrow
		nvgBeginPath(args.vg);
		nvgArc(args.vg, cx, cy, r, -0.35f, -0.35f + 1.7f * M_PI, NVG_CW);
		nvgStroke(args.vg);
		float ex = cx + r * std::cos(-0.35f), ey = cy + r * std::sin(-0.35f);
		nvgBeginPath(args.vg);
		nvgMoveTo(args.vg, ex + 0.3f, ey - 2.6f);
		nvgLineTo(args.vg, ex, ey);
		nvgLineTo(args.vg, ex - 2.6f, ey - 0.6f);
		nvgStroke(args.vg);
		nvgLineCap(args.vg, NVG_BUTT);
		nvgLineJoin(args.vg, NVG_MITER);
	}
	void onButton(const ButtonEvent& e) override {
		if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_LEFT && mw && mw->module && !off()) {
			MIDIAdapter* m = am();
			if (m->resetUnapplied) {
				// Lit: cancel the reset (undoable, like Cmd+Z).
				history::ModuleChange* h = new history::ModuleChange;
				h->name = "cancel reset";
				h->moduleId = m->id;
				h->oldModuleJ = m->toJson();
				m->disarmReset();
				h->newModuleJ = m->toJson();
				APP->history->push(h);
			}
			else {
				mw->resetAction();
			}
			e.consume(this);
		}
		OpaqueWidget::onButton(e);
	}
};

/** "i": pops up the module info (name, version, author, license, Ko-fi). */
struct InfoButton : TopButton {
	MIDIAdapter* module = NULL;
	bool off() {
		return module && module->isBypassed();
	}
	std::string tip() override {
		return off() ? "" : "Info";
	}
	/** The popup this button opened; only compared by address, never dereferenced. */
	Menu* openMenu = NULL;
	bool menuOpen() {
		if (!openMenu)
			return false;
		for (Widget* w : APP->scene->children) {
			MenuOverlay* o = dynamic_cast<MenuOverlay*>(w);
			if (!o)
				continue;
			for (Widget* c : o->children)
				if (c == openMenu)
					return true;
		}
		openMenu = NULL;
		return false;
	}

	void draw(const DrawArgs& args) override {
		drawRaisedFace(args.vg, box.size.x, box.size.y, hover && !off());
		std::shared_ptr<window::Font> font = panelFont(true);
		if (!font || font->handle < 0)
			return;
		nvgFontFaceId(args.vg, font->handle);
		nvgFontSize(args.vg, 9.f);
		nvgFillColor(args.vg, off() ? nvgRGB(0x8a, 0x8a, 0x8a) : menuOpen() ? LED_YELLOW : nvgRGB(0xd8, 0xd8, 0xd8));
		nvgTextAlign(args.vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
		nvgText(args.vg, box.size.x / 2, box.size.y / 2 + 0.5f, "i", NULL);
	}
	void onButton(const ButtonEvent& e) override {
		if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_LEFT && !off()) {
			Plugin* p = pluginInstance;
			Menu* menu = createMenu();
			openMenu = menu;
			menu->addChild(createMenuLabel("MIDI-Adapter"));
			menu->addChild(createMenuLabel("Outcast Labs \xc2\xb7 v" + p->version));
			menu->addChild(new MenuSeparator);
			menu->addChild(createMenuLabel("Sets MIDI in/out and audio out"));
			menu->addChild(createMenuLabel("for the whole patch in one place."));
			menu->addChild(new MenuSeparator);
			menu->addChild(createMenuLabel("Author: " + p->author));
			if (!p->license.empty())
				menu->addChild(createMenuLabel("License: " + p->license));
			std::string url = p->donateUrl.empty() ? p->pluginUrl : p->donateUrl;
			if (!url.empty()) {
				menu->addChild(new MenuSeparator);
				menu->addChild(createMenuItem("\xe2\x99\xa5 Support on Ko-fi", "", [=]() {
					system::openBrowser(url);
				}));
			}
			e.consume(this);
		}
		OpaqueWidget::onButton(e);
	}
};


/** Wrapped help text; its height follows the text so the scroll range fits. */
struct HelpTextWidget : TransparentWidget {
	void draw(const DrawArgs& args) override {
		std::shared_ptr<window::Font> bold = panelFont(true);
		std::shared_ptr<window::Font> reg = panelFont(false);
		if (!bold || bold->handle < 0 || !reg || reg->handle < 0)
			return;
		nvgTextAlign(args.vg, NVG_ALIGN_LEFT | NVG_ALIGN_TOP);
		nvgTextLineHeight(args.vg, 1.3f);
		float y = 0.f, w = box.size.x;
		bool first = true;
		for (const HelpPara& p : HELP_TEXT) {
			if (p.heading && !first)
				y += 6.f;
			nvgFontFaceId(args.vg, p.heading ? bold->handle : reg->handle);
			nvgFontSize(args.vg, p.heading ? 11.f : 10.5f);
			nvgFillColor(args.vg, p.heading ? LED_YELLOW : nvgRGB(0xd8, 0xd8, 0xd8));
			float b[4];
			nvgTextBoxBounds(args.vg, 0, y, w, p.text, NULL, b);
			nvgTextBox(args.vg, 0, y, w, p.text, NULL);
			y = b[3] + (p.heading ? 2.f : 4.f);
			first = false;
		}
		box.size.y = y;
	}
};

/** The "?" popup: a framed, scrollable panel. Click outside or press Esc to close. */
struct HelpPanel : OpaqueWidget {
	ui::ScrollWidget* scroll;
	HelpTextWidget* text;
	HelpPanel() {
		box.size = Vec(300, 360);
		scroll = new ui::ScrollWidget;
		scroll->box.pos = Vec(10, 30);
		scroll->box.size = Vec(box.size.x - 14, box.size.y - 38);
		addChild(scroll);
		text = new HelpTextWidget;
		text->box.size = Vec(scroll->box.size.x - 12, 1000);
		scroll->container->addChild(text);
	}
	void step() override {
		// Stay on screen.
		if (parent)
			box = box.nudge(parent->box.zeroPos());
		OpaqueWidget::step();
	}
	void draw(const DrawArgs& args) override {
		nvgBeginPath(args.vg);
		nvgRoundedRect(args.vg, 2, 3, box.size.x, box.size.y, 4);
		nvgFillColor(args.vg, nvgRGBA(0, 0, 0, 90));
		nvgFill(args.vg);
		nvgBeginPath(args.vg);
		nvgRoundedRect(args.vg, 0, 0, box.size.x, box.size.y, 4);
		nvgFillColor(args.vg, nvgRGB(0x2d, 0x2d, 0x2f));
		nvgFill(args.vg);
		nvgStrokeColor(args.vg, nvgRGB(0x55, 0x55, 0x55));
		nvgStrokeWidth(args.vg, 1.f);
		nvgStroke(args.vg);
		std::shared_ptr<window::Font> font = panelFont(true);
		if (font && font->handle >= 0) {
			nvgFontFaceId(args.vg, font->handle);
			nvgFontSize(args.vg, 13.f);
			nvgFillColor(args.vg, nvgRGB(0xed, 0xed, 0xed));
			nvgTextAlign(args.vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
			nvgText(args.vg, 10, 16, "MIDI-Adapter help", NULL);
		}
		nvgBeginPath(args.vg);
		nvgMoveTo(args.vg, 10, 27.5f);
		nvgLineTo(args.vg, box.size.x - 10, 27.5f);
		nvgStrokeColor(args.vg, nvgRGB(0x44, 0x44, 0x44));
		nvgStroke(args.vg);
		OpaqueWidget::draw(args);
	}
};

/** "?": opens the help panel. */
struct HelpButton : TopButton {
	MIDIAdapter* module = NULL;
	/** The overlay this button opened; only compared by address, never dereferenced. */
	Widget* openOverlay = NULL;
	bool off() {
		return module && module->isBypassed();
	}
	bool helpOpen() {
		if (!openOverlay)
			return false;
		for (Widget* w : APP->scene->children)
			if (w == openOverlay)
				return true;
		openOverlay = NULL;
		return false;
	}
	std::string tip() override {
		return off() ? "" : "Help";
	}
	void draw(const DrawArgs& args) override {
		drawRaisedFace(args.vg, box.size.x, box.size.y, hover && !off());
		std::shared_ptr<window::Font> font = panelFont(true);
		if (!font || font->handle < 0)
			return;
		nvgFontFaceId(args.vg, font->handle);
		nvgFontSize(args.vg, 9.f);
		nvgFillColor(args.vg, off() ? nvgRGB(0x8a, 0x8a, 0x8a) : helpOpen() ? LED_YELLOW : nvgRGB(0xd8, 0xd8, 0xd8));
		nvgTextAlign(args.vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
		nvgText(args.vg, box.size.x / 2, box.size.y / 2 + 0.5f, "?", NULL);
	}
	void onButton(const ButtonEvent& e) override {
		if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_LEFT && !off()) {
			ui::MenuOverlay* overlay = new ui::MenuOverlay;
			APP->scene->addChild(overlay);
			HelpPanel* panel = new HelpPanel;
			panel->box.pos = APP->scene->getMousePos();
			overlay->addChild(panel);
			openOverlay = overlay;
			e.consume(this);
		}
		OpaqueWidget::onButton(e);
	}
};

/** Power: a small raised button. Lit = active, dim = bypassed. Click toggles bypass (like Cmd+E). */
struct PowerButton : TopButton {
	MIDIAdapter* module = NULL;
	std::string tip() override {
		return (module && module->isBypassed()) ? "Turn adapter on" : "Bypass adapter";
	}

	void draw(const DrawArgs& args) override {
		bool on = !module || !module->isBypassed();
		float w = box.size.x, h = box.size.y;
		drawRaisedFace(args.vg, w, h, hover);
		// Power symbol: open ring + bar
		float cx = w / 2, cy = h / 2 + 0.4f, rr = h * 0.28f;
		NVGcolor c = on ? LED_YELLOW : nvgRGB(0x8a, 0x8a, 0x8a);
		nvgStrokeColor(args.vg, c);
		nvgStrokeWidth(args.vg, 1.1f);
		nvgLineCap(args.vg, NVG_ROUND);
		nvgBeginPath(args.vg);
		nvgArc(args.vg, cx, cy, rr, -M_PI / 2 + 0.75f, 3 * M_PI / 2 - 0.75f, NVG_CW);
		nvgStroke(args.vg);
		nvgBeginPath(args.vg);
		nvgMoveTo(args.vg, cx, cy - rr - 1.f);
		nvgLineTo(args.vg, cx, cy - 0.6f);
		nvgStroke(args.vg);
		nvgLineCap(args.vg, NVG_BUTT);
	}
	void onButton(const ButtonEvent& e) override {
		if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_LEFT && module) {
			bool bypass = !module->isBypassed();
			history::ModuleBypass* h = new history::ModuleBypass;
			h->moduleId = module->id;
			h->bypassed = bypass;
			APP->history->push(h);
			APP->engine->bypassModule(module, bypass);
			if (tooltip)
				tooltip->text = tip();
			e.consume(this);
		}
		OpaqueWidget::onButton(e);
	}
};

/** CONTROLS: the patch's Audio/MIDI modules, two rows at a time, scrolls with the wheel.
Bright = this adapter controls it, dim = not. Click a row to toggle. */
struct ControlsList : OpaqueWidget {
	MIDIAdapter* module = NULL;
	int scroll = 0;
	static constexpr float ROW_H = 18.f;
	static const int ROWS = 2;

	std::vector<Target> rows() {
		std::vector<Target> out;
		if (!module)
			return out;
		for (const Target& t : module->targets)
			if (module->visible(t))
				out.push_back(t);
		return out;
	}

	void clampScroll(int n) {
		scroll = std::max(0, std::min(scroll, n - ROWS));
	}

	void draw(const DrawArgs& args) override {
		drawLedDisplayBg(args.vg, box.size.x, box.size.y);

		std::vector<Target> list = rows();
		clampScroll((int) list.size());
		std::shared_ptr<window::Font> led = ledFont();
		std::shared_ptr<window::Font> small = panelFont(false);
		float textRight = box.size.x - 9.f;

		if (list.empty() && small && small->handle >= 0) {
			nvgFontFaceId(args.vg, small->handle);
			nvgFontSize(args.vg, 7.f);
			nvgFillColor(args.vg, TEXT_FAINT);
			nvgTextAlign(args.vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
			nvgText(args.vg, box.size.x / 2, box.size.y / 2, module ? "No Audio/MIDI modules" : "MIDI-CV 1", NULL);
		}

		for (int i = 0; i < ROWS && scroll + i < (int) list.size(); i++) {
			const Target& t = list[scroll + i];
			float y = 1.f + i * ROW_H;
			bool on = module->ticked(t);
			if (i > 0) {
				nvgBeginPath(args.vg);
				nvgMoveTo(args.vg, 0, y);
				nvgLineTo(args.vg, box.size.x - 7.f, y);
				nvgStrokeColor(args.vg, nvgRGB(0x22, 0x22, 0x22));
				nvgStroke(args.vg);
			}
			// Right-hand tag: what it is, or who has it.
			std::string tag;
			if (on)
				tag = (t.kind == TARGET_AUDIO) ? "audio" : (t.kind == TARGET_MIDI_IN) ? "in" : "out";
			else if (MIDIAdapter* other = module->otherOwner(t))
				tag = string::f("adapter %d", other->adapterNumber());
			else
				tag = (t.kind == TARGET_AUDIO) ? "audio" : (t.kind == TARGET_MIDI_IN) ? "in" : "out";
			float tagW = 0.f;
			if (small && small->handle >= 0) {
				nvgFontFaceId(args.vg, small->handle);
				nvgFontSize(args.vg, 6.5f);
				nvgTextLetterSpacing(args.vg, 0.3f);
				float bounds[4];
				tagW = nvgTextBounds(args.vg, 0, 0, tag.c_str(), NULL, bounds);
				nvgFillColor(args.vg, on ? nvgRGB(0xbd, 0xbd, 0xbd) : nvgRGB(0x66, 0x66, 0x66));
				nvgTextAlign(args.vg, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
				nvgText(args.vg, textRight, y + ROW_H / 2, tag.c_str(), NULL);
			}
			if (led && led->handle >= 0) {
				nvgFontFaceId(args.vg, led->handle);
				nvgFontSize(args.vg, 9.5f);
				nvgTextLetterSpacing(args.vg, 0.f);
				nvgFillColor(args.vg, on ? LED_YELLOW : LED_DIM);
				nvgTextAlign(args.vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
				// Trim the name so it doesn't run into the tag.
				// "MIDI-CV 1" is drawn as MIDI-CV with a subscript 1.
				std::string name = t.label, num;
				size_t sp = name.rfind(' ');
				if (sp != std::string::npos && sp + 1 < name.size() && std::isdigit((unsigned char) name[sp + 1])) {
					num = name.substr(sp + 1);
					name = name.substr(0, sp);
				}
				float bounds[4];
				nvgFontSize(args.vg, 7.f);
				float numW = num.empty() ? 0.f : nvgTextBounds(args.vg, 0, 0, num.c_str(), NULL, bounds) + 0.5f;
				nvgFontSize(args.vg, 9.5f);
				float maxW = textRight - tagW - 5.f - 6.f - numW;
				while (name.size() > 1 && nvgTextBounds(args.vg, 0, 0, name.c_str(), NULL, bounds) > maxW)
					name.pop_back();
				float nameW = nvgTextBounds(args.vg, 0, 0, name.c_str(), NULL, bounds);
				nvgText(args.vg, 6.f, y + ROW_H / 2, name.c_str(), NULL);
				if (!num.empty()) {
					nvgFontSize(args.vg, 7.f);
					nvgText(args.vg, 6.f + nameW + 0.5f, y + ROW_H / 2 + 2.5f, num.c_str(), NULL);
				}
			}
		}

		// Scrollbar
		float trackY = 3.f, trackH = box.size.y - 6.f;
		nvgBeginPath(args.vg);
		nvgRoundedRect(args.vg, box.size.x - 5.f, trackY, 2.5f, trackH, 1.2f);
		nvgFillColor(args.vg, nvgRGB(0x1d, 0x1d, 0x1d));
		nvgFill(args.vg);
		if ((int) list.size() > ROWS) {
			float frac = (float) ROWS / list.size();
			float thumbH = std::max(6.f, trackH * frac);
			float thumbY = trackY + (trackH - thumbH) * scroll / (float) (list.size() - ROWS);
			nvgBeginPath(args.vg);
			nvgRoundedRect(args.vg, box.size.x - 5.f, thumbY, 2.5f, thumbH, 1.2f);
			nvgFillColor(args.vg, nvgRGB(0x66, 0x66, 0x66));
			nvgFill(args.vg);
		}
	}

	void onHoverScroll(const HoverScrollEvent& e) override {
		int n = (int) rows().size();
		if (n > ROWS) {
			scroll += (e.scrollDelta.y < 0) ? 1 : -1;
			clampScroll(n);
			e.consume(this);
		}
	}

	void onButton(const ButtonEvent& e) override {
		if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_LEFT && module) {
			std::vector<Target> list = rows();
			int i = scroll + (int) ((e.pos.y - 1.f) / ROW_H);
			if (e.pos.x < box.size.x - 7.f && i >= scroll && i < scroll + ROWS && i < (int) list.size()) {
				const Target& t = list[i];
				module->setTicked(t, !module->ticked(t));
			}
			e.consume(this);
		}
		OpaqueWidget::onButton(e);
	}
};

// --- Click-to-select display rows ------------------------------------------

/** Adds one driver's devices to a picker menu, with a heading if any exist. */
static void appendDeviceItems(Menu* menu, const std::string& driverName, int driverId,
	const std::vector<std::pair<int, std::string>>& devices, DeviceChoice* choice, MIDIAdapter* m) {
	if (devices.empty())
		return;
	menu->addChild(new MenuSeparator);
	menu->addChild(createMenuLabel(driverName));
	for (const auto& d : devices) {
		std::string name = d.second;
		menu->addChild(createCheckMenuItem(name, "",
			[=]() { return choice->set && choice->driver == driverId && choice->device == name; },
			[=]() {
				choice->set = true;
				choice->driver = driverId;
				choice->device = name;
				m->choicesChanged();
			}));
	}
}

/** Device/channel rows: smaller text than Rack's default 12 px, vertically centered. */
static const float DEV_ROW_H = 19.f;
static void drawRowText(LedDisplayChoice* c, const Widget::DrawArgs& args) {
	std::shared_ptr<window::Font> font = APP->window->loadFont(c->fontPath);
	if (!font || font->handle < 0)
		return;
	nvgFillColor(args.vg, c->color);
	nvgFontFaceId(args.vg, font->handle);
	nvgTextLetterSpacing(args.vg, 0.f);
	nvgFontSize(args.vg, 9.5f);
	nvgTextAlign(args.vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
	nvgScissor(args.vg, 0, 0, c->box.size.x - 4.f, c->box.size.y);
	nvgText(args.vg, 7.f, c->box.size.y / 2 + 0.5f, c->text.c_str(), NULL);
	nvgResetScissor(args.vg);
}

struct DeviceRow : LedDisplayChoice {
	MIDIAdapter* module = NULL;
	TargetKind kind = TARGET_MIDI_IN;

	bool disabled() {
		return module && kind == TARGET_AUDIO && !module->primary;
	}

	void drawLayer(const DrawArgs& args, int layer) override {
		if (layer == 1)
			drawRowText(this, args);
		Widget::drawLayer(args, layer);
	}

	void step() override {
		if (disabled()) {
			text = "Set on 1st";
			color = TEXT_OFF;
		}
		else {
			DeviceChoice* c = module ? &module->choiceFor(kind) : NULL;
			text = (c && c->set) ? c->device : "Select Device";
			color = LED_YELLOW;
		}
		LedDisplayChoice::step();
	}

	void onAction(const ActionEvent& e) override {
		if (!module || disabled())
			return;
		MIDIAdapter* m = module;
		DeviceChoice* choice = &m->choiceFor(kind);
		Menu* menu = createMenu();
		menu->addChild(createMenuLabel(kind == TARGET_AUDIO ? "Audio output device"
			: kind == TARGET_MIDI_IN ? "MIDI input device" : "MIDI output device"));

		if (kind == TARGET_AUDIO) {
			for (int driverId : audio::getDriverIds()) {
				audio::Driver* driver = audio::getDriver(driverId);
				if (!driver)
					continue;
				std::vector<std::pair<int, std::string>> devices;
				try {
					for (int id : driver->getDeviceIds()) {
						std::string name = driver->getDeviceName(id);
						if (!name.empty() && driver->getDeviceNumOutputs(id) > 0)
							devices.push_back(std::make_pair(id, name));
					}
				}
				catch (Exception& ex) {
				}
				appendDeviceItems(menu, driver->getName(), driverId, devices, choice, m);
			}
		}
		else {
			bool input = (kind == TARGET_MIDI_IN);
			for (int driverId : midi::getDriverIds()) {
				midi::Driver* driver = midi::getDriver(driverId);
				if (!driver)
					continue;
				std::vector<std::pair<int, std::string>> devices;
				try {
					std::vector<int> ids = input ? driver->getInputDeviceIds() : driver->getOutputDeviceIds();
					for (int id : ids) {
						std::string name = input ? driver->getInputDeviceName(id) : driver->getOutputDeviceName(id);
						if (!name.empty())
							devices.push_back(std::make_pair(id, name));
					}
				}
				catch (Exception& ex) {
				}
				appendDeviceItems(menu, driver->getName(), driverId, devices, choice, m);
			}
		}

		menu->addChild(new MenuSeparator);
		menu->addChild(createMenuItem("Select Device (APPLY sets modules to no device)", "", [=]() {
			choice->set = false;
			m->choicesChanged();
		}));
	}
};

struct ChannelRow : LedDisplayChoice {
	MIDIAdapter* module = NULL;
	bool input = true;

	void drawLayer(const DrawArgs& args, int layer) override {
		if (layer == 1)
			drawRowText(this, args);
		Widget::drawLayer(args, layer);
	}

	void step() override {
		if (module)
			text = channelName(input ? module->midiInChannel : module->midiOutChannel, input);
		else
			text = channelName(-1, input);
		LedDisplayChoice::step();
	}

	void onAction(const ActionEvent& e) override {
		if (!module)
			return;
		MIDIAdapter* m = module;
		int* ch = input ? &m->midiInChannel : &m->midiOutChannel;
		Menu* menu = createMenu();
		menu->addChild(createMenuLabel("MIDI channel"));
		// For outputs, -1 is "Modules Default": each module keeps the channel the patch author set.
		for (int c = -1; c < 16; c++) {
			menu->addChild(createCheckMenuItem(channelName(c, input), "",
				[=]() { return *ch == c; },
				[=]() {
					*ch = c;
					m->choicesChanged();
				}));
		}
	}
};

// ---------------------------------------------------------------------------

struct MIDIAdapterWidget : ModuleWidget {
	bool firstStep = true;

	PanelLabel* addLabel(float y, const std::string& text, float size, NVGcolor color, bool bold = true, bool left = false) {
		PanelLabel* l = createWidget<PanelLabel>(Vec(left ? 8 : 0, y - 8));
		l->box.size = Vec(box.size.x - (left ? 8 : 0), 16);
		l->left = left;
		l->text = text;
		l->size = size;
		l->color = color;
		l->bold = bold;
		addChild(l);
		return l;
	}

	HeaderBand* addBand(float y, const std::string& text) {
		HeaderBand* b = createWidget<HeaderBand>(Vec(0, y));
		b->box.size = Vec(box.size.x, 19);
		b->text = text;
		addChild(b);
		return b;
	}

	LedDisplay* addDisplay(float y, int rows) {
		LedDisplay* d = createWidget<LedDisplay>(Vec(0, y));
		d->box.size = Vec(box.size.x, rows * DEV_ROW_H);
		addChild(d);
		return d;
	}

	template <class T>
	T* addRow(LedDisplay* d, int index) {
		float rowH = DEV_ROW_H;
		if (index > 0) {
			LedDisplaySeparator* sep = createWidget<LedDisplaySeparator>(Vec(0, index * rowH));
			sep->box.size.x = box.size.x;
			d->addChild(sep);
		}
		T* row = createWidget<T>(Vec(0, index * rowH));
		row->box.size = Vec(box.size.x, rowH);
		d->addChild(row);
		return row;
	}

	MIDIAdapterWidget(MIDIAdapter* module) {
		setModule(module);
		setPanel(createPanel(asset::plugin(pluginInstance, "res/MIDIAdapter.svg")));

		addChild(createWidget<ThemedScrew>(Vec(RACK_GRID_WIDTH, 0)));
		addChild(createWidget<ThemedScrew>(Vec(box.size.x - 2 * RACK_GRID_WIDTH, 0)));
		addChild(createWidget<ThemedScrew>(Vec(RACK_GRID_WIDTH, RACK_GRID_HEIGHT - RACK_GRID_WIDTH)));
		addChild(createWidget<ThemedScrew>(Vec(box.size.x - 2 * RACK_GRID_WIDTH, RACK_GRID_HEIGHT - RACK_GRID_WIDTH)));

		TitleLabel* title = createWidget<TitleLabel>(Vec(0, 17));
		title->box.size = Vec(box.size.x, 20);
		addChild(title);

		// Top buttons: centered between the screws, 4 px apart (add more to the list and they stay centered).
		{
			std::vector<Widget*> btns;
			PowerButton* power = new PowerButton;
			power->module = module;
			btns.push_back(power);
			ResetButton* reset = new ResetButton;
			reset->mw = this;
			btns.push_back(reset);
			InfoButton* info = new InfoButton;
			info->module = module;
			btns.push_back(info);
			HelpButton* help = new HelpButton;
			help->module = module;
			btns.push_back(help);
			float bw = 11.f, gap = 4.f;
			float total = btns.size() * bw + (btns.size() - 1) * gap;
			float x = (box.size.x - total) / 2;
			for (Widget* b : btns) {
				b->box.pos = Vec(x, 2.f);
				b->box.size = Vec(bw, bw);
				addChild(b);
				x += bw + gap;
			}
		}

		// MIDI INPUT: device + channel
		addBand(40, "MIDI INPUT");
		LedDisplay* inD = addDisplay(59, 2);
		DeviceRow* inDev = addRow<DeviceRow>(inD, 0);
		inDev->module = module;
		inDev->kind = TARGET_MIDI_IN;
		ChannelRow* inCh = addRow<ChannelRow>(inD, 1);
		inCh->module = module;
		inCh->input = true;

		// MIDI OUTPUT: device + channel
		addBand(97, "MIDI OUTPUT");
		LedDisplay* outD = addDisplay(116, 2);
		DeviceRow* outDev = addRow<DeviceRow>(outD, 0);
		outDev->module = module;
		outDev->kind = TARGET_MIDI_OUT;
		ChannelRow* outCh = addRow<ChannelRow>(outD, 1);
		outCh->module = module;
		outCh->input = false;

		// AUDIO OUTPUT: device (first adapter only)
		HeaderBand* audioHeader = addBand(154, "AUDIO OUTPUT");
		audioHeader->primaryOnly = module;
		LedDisplay* audD = addDisplay(173, 1);
		DeviceRow* audDev = addRow<DeviceRow>(audD, 0);
		audDev->module = module;
		audDev->kind = TARGET_AUDIO;

		// CONTROLS: which modules this adapter drives, defaults, APPLY
		addBand(192, "CONTROLLED DEVICES");
		ControlsList* list = createWidget<ControlsList>(Vec(0, 211));
		list->box.size = Vec(box.size.x, 2 * ControlsList::ROW_H + 2);
		list->module = module;
		addChild(list);

		DefaultsCheckbox* cb = createWidget<DefaultsCheckbox>(Vec(10, 263));
		cb->box.size = Vec(100, 13);
		cb->module = module;
		addChild(cb);

		ApplyButton* apply = createWidget<ApplyButton>(Vec(30, 287));
		apply->box.size = Vec(60, 17);
		apply->module = module;
		addChild(apply);

		// Warning: fixed line under APPLY, blank when all is well.
		WarningText* warn = createWidget<WarningText>(Vec(2, 311.5f));
		warn->box.size = Vec(box.size.x - 4, 17);
		warn->module = module;
		addChild(warn);

		StatusText* status = createWidget<StatusText>(Vec(2, 334));
		status->box.size = Vec(box.size.x - 4, 10);
		status->module = module;
		addChild(status);

		BrandLink* brand = createWidget<BrandLink>(Vec(30, 347));
		brand->box.size = Vec(box.size.x - 60, 10);
		addChild(brand);

		addLabel(374, "v" + pluginInstance->version, 6.5f, TEXT_FAINT, false);
	}

	void step() override {
		MIDIAdapter* m = dynamic_cast<MIDIAdapter*>(module);
		if (m) {
			if (firstStep) {
				firstStep = false;
				m->setup();
			}
			m->uiStep();
		}
		ModuleWidget::step();
	}

	void appendContextMenu(Menu* menu) override {
		// Grey out standard items that make no sense here (no params to randomize, no cables).
		std::string randomize = string::translate("ModuleWidget.randomize");
		std::string disconnect = string::translate("ModuleWidget.disconnectCables");
		std::string dupCables = "\xe2\x94\x94 " + string::translate("ModuleWidget.duplicateWithCables");
		for (Widget* w : menu->children) {
			MenuItem* item = dynamic_cast<MenuItem*>(w);
			if (item && (item->text == randomize || item->text == disconnect || item->text == dupCables))
				item->disabled = true;
		}
	}
};

Model* modelMIDIAdapter = createModel<MIDIAdapter, MIDIAdapterWidget>("MIDIAdapter");
