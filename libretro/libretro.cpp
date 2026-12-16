// SPDX-License-Identifier: GPL-2.0-or-later
//
// DOSBox Staging as a libretro core.
//
// The emulator runs unchanged on a libco coroutine of the frontend's thread:
// dosbox_main() (src/main.cpp) starts it as the program would, and each
// retro_run() lets it emulate one frame's worth of milliseconds
// (increase_ticks() in src/dosbox.cpp asks LIBRETRO_TakeTicks() and yields
// once the frame is used up). Frames come from SDL's software renderer on the
// off-screen video driver (SdlRenderer::EndFrame), sound from the mixer
// thread's final output, which retro_run() drains.

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

#include <libco.h>
#include <libretro.h>

#include "audio/mixer.h"
#include "dosbox.h"
#include "hardware/input/joystick.h"
#include "hardware/input/keyboard.h"
#include "hardware/input/mouse.h"
#include "libretro_bridge.h"
#include "zip_extract.h"
#include "misc/fs_utils_libretro.h"
#include "midi/midi.h"
#include "misc/savestate.h"

int dosbox_main(int argc, char* argv[]);

size_t MIXER_LibretroTakeFrames(std::vector<AudioFrame>& out, size_t max_frames);
int MIXER_LibretroSampleRate();

namespace {

retro_environment_t environ_cb             = nullptr;
retro_video_refresh_t video_cb             = nullptr;
retro_audio_sample_batch_t audio_batch_cb  = nullptr;
retro_input_poll_t input_poll_cb           = nullptr;
retro_input_state_t input_state_cb         = nullptr;
retro_log_printf_t log_cb                  = nullptr;

cothread_t main_thread = nullptr;
cothread_t emu_thread  = nullptr;

bool emu_finished      = false;
bool shutdown_reported = false;

std::string system_dir;
std::string save_dir;
std::string content_path;

// Emulated milliseconds the current frame still has.
double ms_budget = 0.0;
double frame_ms  = 1000.0 / 60.0;

// The last frame the renderer finished, kept for the frames in which the
// guest draws nothing new.
std::vector<uint32_t> frame;
int frame_width   = 640;
int frame_height  = 400;
int frame_pitch   = 640 * 4;
bool frame_new    = false;
double frame_aspect = 4.0 / 3.0;
bool geometry_dirty = false;

constexpr int MaxWidth  = 1280;
constexpr int MaxHeight = 1024;

// The core options: each sets DOSBox Staging settings (properties of
// dosbox-staging.conf), at start through --set and while running as the
// CONFIG command does. "config" leaves the config file's value.
struct Option {
	const char* key;
	const char* category;
	const char* label;
	const char* info;
	std::vector<const char*> properties;
	std::vector<std::pair<const char*, const char*>> values;
	const char* default_value;
};

const std::vector<Option>& options()
{
	static const std::vector<Option> list = {
	        {"dosbox_staging_machine", "system", "Machine",
	         "The emulated graphics adapter and machine. Applies when the content is restarted.",
	         {"machine"},
	         {{"svga_s3", "SVGA (S3 Trio64)"}, {"svga_et3000", "SVGA (Tseng ET3000)"},
	          {"svga_et4000", "SVGA (Tseng ET4000)"}, {"svga_paradise", "SVGA (Paradise PVGA1A)"},
	          {"vesa_nolfb", "VESA without LFB"}, {"vesa_oldvbe", "VESA 1.2"},
	          {"ega", "EGA"}, {"cga", "CGA"}, {"cga_mono", "CGA (monochrome)"},
	          {"tandy", "Tandy"}, {"pcjr", "PCjr"}, {"hercules", "Hercules"},
	          {"config", "Config file"}},
	         "svga_s3"},
	        {"dosbox_staging_memsize", "system", "Memory Size",
	         "Memory of the emulated machine in MB. Applies when the content is restarted.",
	         {"memsize"},
	         {{"1", "1 MB"}, {"2", "2 MB"}, {"4", "4 MB"}, {"8", "8 MB"}, {"16", "16 MB"},
	          {"32", "32 MB"}, {"64", "64 MB"}, {"config", "Config file"}},
	         "16"},
	        {"dosbox_staging_cpu_cycles", "cpu", "CPU Cycles",
	         "How many instructions the emulated CPU runs per millisecond. Max runs as many as the host manages in a frame; the numbers are fixed speeds, from a 286 (3000) up.",
	         {"cpu_cycles", "cpu_cycles_protected"},
	         {{"max", "Max"}, {"3000", "3000 (286)"}, {"8000", "8000 (386SX)"},
	          {"20000", "20000 (386DX)"}, {"30000", "30000"}, {"60000", "60000 (486)"},
	          {"100000", "100000"}, {"200000", "200000 (Pentium)"}, {"400000", "400000"},
	          {"config", "Config file"}},
	         "max"},
	        {"dosbox_staging_core", "cpu", "CPU Core",
	         "The CPU emulation: dynamic recompiles the guest's code, normal and simple interpret it. Applies when the content is restarted.",
	         {"core"},
	         {{"auto", "Auto"}, {"dynamic", "Dynamic"}, {"normal", "Normal"},
	          {"simple", "Simple"}, {"config", "Config file"}},
	         "auto"},
	        {"dosbox_staging_cputype", "cpu", "CPU Type",
	         "The emulated CPU's instruction set. Applies when the content is restarted.",
	         {"cputype"},
	         {{"auto", "Auto"}, {"386", "386"}, {"386-fast", "386 (fast)"},
	          {"386-prefetch", "386 (prefetch queue)"}, {"486", "486"},
	          {"pentium", "Pentium"}, {"pentium-mmx", "Pentium MMX"}, {"config", "Config file"}},
	         "auto"},
	        {"dosbox_staging_sbtype", "sound", "Sound Blaster Type",
	         "The emulated Sound Blaster. Applies when the content is restarted.",
	         {"sbtype"},
	         {{"sb16", "Sound Blaster 16"}, {"sbpro2", "Sound Blaster Pro 2"},
	          {"sbpro1", "Sound Blaster Pro"}, {"sb2", "Sound Blaster 2.0"},
	          {"sb1", "Sound Blaster 1.0"}, {"gb", "Game Blaster"},
	          {"ess", "ESS ES1688"}, {"none", "None"}, {"config", "Config file"}},
	         "sb16"},
	        {"dosbox_staging_oplmode", "sound", "OPL Mode",
	         "The FM synthesis chip beside the Sound Blaster. Applies when the content is restarted.",
	         {"oplmode"},
	         {{"auto", "Auto"}, {"opl2", "OPL2"}, {"dualopl2", "Dual OPL2"}, {"opl3", "OPL3"},
	          {"opl3gold", "OPL3 Gold"}, {"esfm", "ESFM"}, {"cms", "CMS"},
	          {"none", "None"}, {"config", "Config file"}},
	         "auto"},
	        {"dosbox_staging_gus", "sound", "Gravis UltraSound",
	         "Emulates a Gravis UltraSound; it needs its patches (ULTRASND) on a drive. Applies when the content is restarted.",
	         {"gus"},
	         {{"off", "Off"}, {"on", "On"}, {"config", "Config file"}},
	         "off"},
	        {"dosbox_staging_mididevice", "sound", "MIDI Device",
	         "Where the MPU-401's MIDI goes. FluidSynth needs a SoundFont and MT-32 its ROMs, in the soundfonts and mt32-roms folders of the core's system folder. Applies when the content is restarted.",
	         {"mididevice"},
	         {{"fluidsynth", "FluidSynth"}, {"mt32", "MT-32"}, {"none", "None"},
	          {"config", "Config file"}},
	         "fluidsynth"},
	        {"dosbox_staging_mpu401", "sound", "MPU-401",
	         "The MPU-401 MIDI interface's mode. Applies when the content is restarted.",
	         {"mpu401"},
	         {{"intelligent", "Intelligent"}, {"uart", "UART"}, {"none", "None"},
	          {"config", "Config file"}},
	         "intelligent"},
	        {"dosbox_staging_pcspeaker", "sound", "PC Speaker",
	         "The PC speaker's emulation model. Applies when the content is restarted.",
	         {"pcspeaker"},
	         {{"impulse", "Impulse"}, {"discrete", "Discrete"}, {"none", "None"},
	          {"config", "Config file"}},
	         "impulse"},
	        {"dosbox_staging_tandy", "sound", "Tandy Sound",
	         "The Tandy 3-voice sound and DAC. Auto turns it on for the Tandy machine. Applies when the content is restarted.",
	         {"tandy"},
	         {{"auto", "Auto"}, {"on", "On"}, {"psg", "PSG only"}, {"off", "Off"},
	          {"config", "Config file"}},
	         "auto"},
	        {"dosbox_staging_reverb", "sound", "Reverb",
	         "A reverb effect on the mixed sound. Applies when the content is restarted.",
	         {"reverb"},
	         {{"off", "Off"}, {"on", "On"}, {"tiny", "Tiny"}, {"small", "Small"},
	          {"medium", "Medium"}, {"large", "Large"}, {"huge", "Huge"},
	          {"config", "Config file"}},
	         "off"},
	        {"dosbox_staging_chorus", "sound", "Chorus",
	         "A chorus effect on the synthesizers. Applies when the content is restarted.",
	         {"chorus"},
	         {{"off", "Off"}, {"on", "On"}, {"light", "Light"}, {"normal", "Normal"},
	          {"strong", "Strong"}, {"config", "Config file"}},
	         "off"},
	        {"dosbox_staging_crossfeed", "sound", "Crossfeed",
	         "Mixes some of each stereo side into the other for OPL and CMS, for games that pan hard left and right. Applies when the content is restarted.",
	         {"crossfeed"},
	         {{"off", "Off"}, {"on", "On"}, {"light", "Light"}, {"normal", "Normal"},
	          {"strong", "Strong"}, {"config", "Config file"}},
	         "off"},
	        {"dosbox_staging_gamepad", "input", "Gamepad",
	         "Joystick: the gamepad is the PC's game port joystick (four axes, four buttons). Keyboard: it presses keys instead, for games played on the keyboard: the D-pad or left stick the arrow keys, A Enter, B Space, Y Ctrl, X Alt, L Shift, R Tab, Select Esc, Start Enter. Applies at once.",
	         {},
	         {{"joystick", "Joystick"}, {"keyboard", "Keyboard"}},
	         "joystick"},
	        {"dosbox_staging_xms", "dos", "XMS",
	         "Extended memory (XMS). Applies when the content is restarted.",
	         {"xms"},
	         {{"on", "On"}, {"off", "Off"}, {"config", "Config file"}},
	         "on"},
	        {"dosbox_staging_ems", "dos", "EMS",
	         "Expanded memory (EMS). Applies when the content is restarted.",
	         {"ems"},
	         {{"on", "On"}, {"emsboard", "EMS board"}, {"emm386", "EMM386"},
	          {"off", "Off"}, {"config", "Config file"}},
	         "on"},
	        {"dosbox_staging_umb", "dos", "UMB",
	         "Upper memory blocks. Applies when the content is restarted.",
	         {"umb"},
	         {{"on", "On"}, {"off", "Off"}, {"config", "Config file"}},
	         "on"},
	};
	return list;
}

// The options' values as the emulator was started with them, and the
// changes it is still to apply while running (only those whose setting can
// change at any time: the rest apply at the next start).
std::vector<std::string> option_values = {};
std::vector<std::pair<std::string, std::string>> setting_changes = {};

std::vector<AudioFrame> audio_in;
std::vector<int16_t> audio_out;

void log(retro_log_level level, const char* fmt, ...)
{
	char buf[1024];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	if (log_cb) {
		log_cb(level, "%s\n", buf);
	} else {
		fprintf(stderr, "[dosbox-staging] %s\n", buf);
	}
}

std::string get_option(const Option& option)
{
	retro_variable var = {option.key, nullptr};
	if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value) {
		return var.value;
	}
	return option.default_value;
}

void set_core_options()
{
	static std::vector<retro_core_option_v2_definition> definitions = {};
	static std::vector<retro_variable> variables = {};
	static std::vector<std::string> variable_texts = {};
	static retro_core_option_v2_category categories[] = {
	        {"system", "System", "The emulated machine and its memory."},
	        {"cpu", "CPU", "The emulated CPU and its speed."},
	        {"sound", "Sound", "Sound cards, MIDI and effects."},
	        {"dos", "DOS", "DOS memory settings."},
	        {"input", "Input", "The gamepad."},
	        {nullptr, nullptr, nullptr},
	};
	static retro_core_options_v2 options_v2 = {};

	if (definitions.empty()) {
		for (const auto& option : options()) {
			retro_core_option_v2_definition definition = {};
			definition.key          = option.key;
			definition.desc         = option.label;
			definition.info         = option.info;
			definition.category_key = option.category;
			size_t i = 0;
			for (const auto& [value, label] : option.values) {
				if (i + 1 >= RETRO_NUM_CORE_OPTION_VALUES_MAX) {
					break;
				}
				definition.values[i++] = {value, label};
			}
			definition.values[i]      = {nullptr, nullptr};
			definition.default_value = option.default_value;
			definitions.push_back(definition);

			// Legacy frontends: "Label; default|other|..."
			std::string text = std::string(option.label) + "; " + option.default_value;
			for (const auto& [value, _] : option.values) {
				if (std::string(value) != option.default_value) {
					text += std::string("|") + value;
				}
			}
			variable_texts.push_back(text);
		}
		definitions.push_back({});
		for (size_t i = 0; i < options().size(); ++i) {
			variables.push_back({options()[i].key, variable_texts[i].c_str()});
		}
		variables.push_back({nullptr, nullptr});
		options_v2 = {categories, definitions.data()};
	}

	unsigned version = 0;
	if (environ_cb(RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION, &version) &&
	    version >= 2) {
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2, &options_v2);
	} else {
		environ_cb(RETRO_ENVIRONMENT_SET_VARIABLES, variables.data());
	}
}

void check_options()
{
	bool updated = false;
	if (!environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE, &updated) || !updated) {
		return;
	}
	for (size_t i = 0; i < options().size(); ++i) {
		const auto& option = options()[i];
		const auto value   = get_option(option);
		if (value == option_values[i]) {
			continue;
		}
		option_values[i] = value;
		// "config" can't take back what was set: it applies at the
		// next start, as the settings that can only change then.
		if (value == "config") {
			continue;
		}
		for (const auto* property : option.properties) {
			setting_changes.emplace_back(property, value);
		}
	}
}

// ZIP content: unpacked once into <saves>/DOSBox-staging/<name of the zip>,
// where what the game writes stays between sessions. That folder is mounted
// as C:; when its top level has a single program (.exe, .com, .bat), that
// program is started. Empty when it cannot be unpacked.
std::string unpack_zip(const std::string& zip)
{
	namespace fs = std::filesystem;
	const auto u8 = [](const std::string& s) {
		return fs::path(std::u8string(s.begin(), s.end()));
	};
	const auto text = [](const fs::path& p) {
		const auto t = p.u8string();
		return std::string(t.begin(), t.end());
	};
	const fs::path zip_file = u8(zip);
	// The core's own folder, unless the frontend sorts saves by core already
	fs::path base = u8(save_dir.empty() ? system_dir : save_dir);
	if (base.filename() != "DOSBox-staging") {
		base /= "DOSBox-staging";
	}
	const fs::path dest = base / zip_file.stem();
	std::error_code ec;
	if (!fs::exists(dest, ec)) {
		// Into a folder of its own first, so an unpacking cut short is
		// not taken for the game next time
		fs::path partial = dest;
		partial += ".unpacking";
		fs::remove_all(partial, ec);
		std::string error;
		log(RETRO_LOG_INFO, "Unpacking %s into %s", zip.c_str(), text(dest).c_str());
		if (!ZIP_Extract(zip, text(partial), error)) {
			log(RETRO_LOG_ERROR, "Cannot unpack %s: %s", zip.c_str(), error.c_str());
			fs::remove_all(partial, ec);
			return {};
		}
		fs::rename(partial, dest, ec);
		if (ec) {
			log(RETRO_LOG_ERROR, "Cannot unpack %s: %s", zip.c_str(), ec.message().c_str());
			fs::remove_all(partial, ec);
			return {};
		}
	}
	std::vector<fs::path> programs;
	for (const auto& entry : fs::directory_iterator(dest, ec)) {
		std::string e = entry.path().extension().string();
		std::transform(e.begin(), e.end(), e.begin(), ::tolower);
		if (entry.is_regular_file(ec) && (e == ".exe" || e == ".com" || e == ".bat")) {
			programs.push_back(entry.path());
		}
	}
	return text(programs.size() == 1 ? programs.front() : dest);
}

void emu_thread_main()
{
	std::vector<std::string> args = {"dosbox"};

	// The core shows the frames; DOSBox draws them in software.
	args.insert(args.end(), {"--set", "output=texture"});
	// The frontend has the mouse already.
	args.insert(args.end(), {"--set", "mouse_capture=onstart"});
	for (size_t i = 0; i < options().size(); ++i) {
		if (option_values[i] == "config") {
			continue;
		}
		for (const auto* property : options()[i].properties) {
			args.insert(args.end(),
			            {"--set", std::string(property) + "=" + option_values[i]});
		}
	}

	if (!content_path.empty()) {
		std::string ext = content_path.substr(content_path.find_last_of('.') + 1);
		std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);
		if (ext == "zip") {
			const auto program = unpack_zip(content_path);
			if (!program.empty()) {
				args.push_back(program);
			}
		} else if (ext == "conf") {
			args.insert(args.end(), {"--conf", content_path});
		} else {
			// A folder, or a program to run: DOSBox mounts its folder as
			// C: and starts it.
			args.push_back(content_path);
		}
	}

	std::vector<char*> argv;
	for (auto& a : args) {
		argv.push_back(a.data());
	}
	argv.push_back(nullptr);

	const int rc = dosbox_main(static_cast<int>(args.size()), argv.data());
	log(RETRO_LOG_INFO, "DOSBox Staging exited (%d)", rc);

	emu_finished = true;
	// A coroutine must never return.
	for (;;) {
		co_switch(main_thread);
	}
}

// RetroArch's keys to the emulated keyboard's
KBD_KEYS map_key(const unsigned keycode)
{
	switch (keycode) {
	case RETROK_1: return KBD_1;
	case RETROK_2: return KBD_2;
	case RETROK_3: return KBD_3;
	case RETROK_4: return KBD_4;
	case RETROK_5: return KBD_5;
	case RETROK_6: return KBD_6;
	case RETROK_7: return KBD_7;
	case RETROK_8: return KBD_8;
	case RETROK_9: return KBD_9;
	case RETROK_0: return KBD_0;
	case RETROK_a: return KBD_a;
	case RETROK_b: return KBD_b;
	case RETROK_c: return KBD_c;
	case RETROK_d: return KBD_d;
	case RETROK_e: return KBD_e;
	case RETROK_f: return KBD_f;
	case RETROK_g: return KBD_g;
	case RETROK_h: return KBD_h;
	case RETROK_i: return KBD_i;
	case RETROK_j: return KBD_j;
	case RETROK_k: return KBD_k;
	case RETROK_l: return KBD_l;
	case RETROK_m: return KBD_m;
	case RETROK_n: return KBD_n;
	case RETROK_o: return KBD_o;
	case RETROK_p: return KBD_p;
	case RETROK_q: return KBD_q;
	case RETROK_r: return KBD_r;
	case RETROK_s: return KBD_s;
	case RETROK_t: return KBD_t;
	case RETROK_u: return KBD_u;
	case RETROK_v: return KBD_v;
	case RETROK_w: return KBD_w;
	case RETROK_x: return KBD_x;
	case RETROK_y: return KBD_y;
	case RETROK_z: return KBD_z;
	case RETROK_F1: return KBD_f1;
	case RETROK_F2: return KBD_f2;
	case RETROK_F3: return KBD_f3;
	case RETROK_F4: return KBD_f4;
	case RETROK_F5: return KBD_f5;
	case RETROK_F6: return KBD_f6;
	case RETROK_F7: return KBD_f7;
	case RETROK_F8: return KBD_f8;
	case RETROK_F9: return KBD_f9;
	case RETROK_F10: return KBD_f10;
	case RETROK_F11: return KBD_f11;
	case RETROK_F12: return KBD_f12;
	case RETROK_ESCAPE: return KBD_esc;
	case RETROK_TAB: return KBD_tab;
	case RETROK_BACKSPACE: return KBD_backspace;
	case RETROK_RETURN: return KBD_enter;
	case RETROK_SPACE: return KBD_space;
	case RETROK_LALT: return KBD_leftalt;
	case RETROK_RALT: return KBD_rightalt;
	case RETROK_LCTRL: return KBD_leftctrl;
	case RETROK_RCTRL: return KBD_rightctrl;
	case RETROK_LSUPER: return KBD_leftgui;
	case RETROK_RSUPER: return KBD_rightgui;
	case RETROK_LSHIFT: return KBD_leftshift;
	case RETROK_RSHIFT: return KBD_rightshift;
	case RETROK_CAPSLOCK: return KBD_capslock;
	case RETROK_SCROLLOCK: return KBD_scrolllock;
	case RETROK_NUMLOCK: return KBD_numlock;
	case RETROK_BACKQUOTE: return KBD_grave;
	case RETROK_MINUS: return KBD_minus;
	case RETROK_EQUALS: return KBD_equals;
	case RETROK_BACKSLASH: return KBD_backslash;
	case RETROK_LEFTBRACKET: return KBD_leftbracket;
	case RETROK_RIGHTBRACKET: return KBD_rightbracket;
	case RETROK_SEMICOLON: return KBD_semicolon;
	case RETROK_QUOTE: return KBD_quote;
	case RETROK_LESS: return KBD_oem102;
	case RETROK_OEM_102: return KBD_oem102;
	case RETROK_PERIOD: return KBD_period;
	case RETROK_COMMA: return KBD_comma;
	case RETROK_SLASH: return KBD_slash;
	case RETROK_PRINT: return KBD_printscreen;
	case RETROK_PAUSE: return KBD_pause;
	case RETROK_INSERT: return KBD_insert;
	case RETROK_HOME: return KBD_home;
	case RETROK_PAGEUP: return KBD_pageup;
	case RETROK_DELETE: return KBD_delete;
	case RETROK_END: return KBD_end;
	case RETROK_PAGEDOWN: return KBD_pagedown;
	case RETROK_LEFT: return KBD_left;
	case RETROK_UP: return KBD_up;
	case RETROK_DOWN: return KBD_down;
	case RETROK_RIGHT: return KBD_right;
	case RETROK_KP1: return KBD_kp1;
	case RETROK_KP2: return KBD_kp2;
	case RETROK_KP3: return KBD_kp3;
	case RETROK_KP4: return KBD_kp4;
	case RETROK_KP5: return KBD_kp5;
	case RETROK_KP6: return KBD_kp6;
	case RETROK_KP7: return KBD_kp7;
	case RETROK_KP8: return KBD_kp8;
	case RETROK_KP9: return KBD_kp9;
	case RETROK_KP0: return KBD_kp0;
	case RETROK_KP_DIVIDE: return KBD_kpdivide;
	case RETROK_KP_MULTIPLY: return KBD_kpmultiply;
	case RETROK_KP_MINUS: return KBD_kpminus;
	case RETROK_KP_PLUS: return KBD_kpplus;
	case RETROK_KP_ENTER: return KBD_kpenter;
	case RETROK_KP_PERIOD: return KBD_kpperiod;
	default: return KBD_NONE;
	}
}

// Keys come in from the frontend's thread while the emulator is parked, so
// they wait here until retro_run() hands them over.
struct KeyEvent {
	KBD_KEYS key;
	bool pressed;
};
std::mutex key_mutex;
std::vector<KeyEvent> key_events;

void RETRO_CALLCONV keyboard_cb(bool down, unsigned keycode, uint32_t, uint16_t)
{
	const auto key = map_key(keycode);
	if (key == KBD_NONE) {
		return;
	}
	std::lock_guard lock(key_mutex);
	key_events.push_back({key, down});
}

bool mouse_buttons[3] = {};

const std::string& option_value(const char* key);
void handle_gamepad_keys(bool on);
void handle_joystick();

void handle_input()
{
	input_poll_cb();

	{
		std::lock_guard lock(key_mutex);
		for (const auto& e : key_events) {
			KEYBOARD_AddKey(e.key, e.pressed);
		}
		key_events.clear();
	}

	const auto dx = input_state_cb(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_X);
	const auto dy = input_state_cb(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_Y);
	if (dx || dy) {
		static float abs_x = 0, abs_y = 0;
		abs_x = std::clamp(abs_x + dx, 0.0f, static_cast<float>(frame_width - 1));
		abs_y = std::clamp(abs_y + dy, 0.0f, static_cast<float>(frame_height - 1));
		MOUSE_EventMoved(static_cast<float>(dx), static_cast<float>(dy), abs_x, abs_y);
	}

	constexpr unsigned ids[3] = {RETRO_DEVICE_ID_MOUSE_LEFT,
	                             RETRO_DEVICE_ID_MOUSE_RIGHT,
	                             RETRO_DEVICE_ID_MOUSE_MIDDLE};
	constexpr MouseButtonId buttons[3] = {MouseButtonId::Left,
	                                      MouseButtonId::Right,
	                                      MouseButtonId::Middle};
	for (int i = 0; i < 3; ++i) {
		const bool down = input_state_cb(0, RETRO_DEVICE_MOUSE, 0, ids[i]) != 0;
		if (down != mouse_buttons[i]) {
			mouse_buttons[i] = down;
			MOUSE_EventButton(buttons[i], down);
		}
	}
	const bool keys = option_value("dosbox_staging_gamepad") == "keyboard";
	handle_gamepad_keys(keys);
	if (keys) {
		// The joystick left centred, its buttons up
		JOYSTICK_Move_X(0, 0);
		JOYSTICK_Move_Y(0, 0);
		JOYSTICK_Move_X(1, 0);
		JOYSTICK_Move_Y(1, 0);
		for (uint8_t stick = 0; stick < 2; ++stick) {
			JOYSTICK_Button(stick, 0, false);
			JOYSTICK_Button(stick, 1, false);
		}
	} else {
		handle_joystick();
	}
}

// The value of the core option with that key, as last read
const std::string& option_value(const char* key)
{
	static const std::string none;
	for (size_t i = 0; i < options().size() && i < option_values.size(); ++i) {
		if (!std::strcmp(options()[i].key, key)) {
			return option_values[i];
		}
	}
	return none;
}

// The RetroPad of port 1 as keys (Gamepad: Keyboard), each pressed and
// released as the buttons that press it are
void handle_gamepad_keys(const bool on)
{
	struct Mapping {
		KBD_KEYS key;
		std::vector<unsigned> buttons;
	};
	static const std::vector<Mapping> mappings = {
	        {KBD_left, {RETRO_DEVICE_ID_JOYPAD_LEFT}},
	        {KBD_right, {RETRO_DEVICE_ID_JOYPAD_RIGHT}},
	        {KBD_up, {RETRO_DEVICE_ID_JOYPAD_UP}},
	        {KBD_down, {RETRO_DEVICE_ID_JOYPAD_DOWN}},
	        {KBD_enter, {RETRO_DEVICE_ID_JOYPAD_A, RETRO_DEVICE_ID_JOYPAD_START}},
	        {KBD_space, {RETRO_DEVICE_ID_JOYPAD_B}},
	        {KBD_leftctrl, {RETRO_DEVICE_ID_JOYPAD_Y}},
	        {KBD_leftalt, {RETRO_DEVICE_ID_JOYPAD_X}},
	        {KBD_leftshift, {RETRO_DEVICE_ID_JOYPAD_L}},
	        {KBD_tab, {RETRO_DEVICE_ID_JOYPAD_R}},
	        {KBD_esc, {RETRO_DEVICE_ID_JOYPAD_SELECT}},
	};
	static std::vector<bool> down(mappings.size(), false);

	constexpr int16_t StickThreshold = 16384;
	const auto lx = input_state_cb(0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X);
	const auto ly = input_state_cb(0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_Y);
	for (size_t i = 0; i < mappings.size(); ++i) {
		bool pressed = false;
		if (on) {
			for (const auto id : mappings[i].buttons) {
				pressed = pressed || input_state_cb(0, RETRO_DEVICE_JOYPAD, 0, id) != 0;
			}
			switch (mappings[i].key) {
			case KBD_left: pressed = pressed || lx < -StickThreshold; break;
			case KBD_right: pressed = pressed || lx > StickThreshold; break;
			case KBD_up: pressed = pressed || ly < -StickThreshold; break;
			case KBD_down: pressed = pressed || ly > StickThreshold; break;
			default: break;
			}
		}
		if (pressed != down[i]) {
			down[i] = pressed;
			KEYBOARD_AddKey(mappings[i].key, pressed);
		}
	}
}

// The RetroPad of port 1 as the PC's game port, as a four-axis, four-button
// joystick (DOSBox's 4axis): the left stick, or the D-pad, is the first
// stick, the right stick the second; B and A the first stick's buttons, Y and
// X the second's. A game that asks for a two-button joystick takes the first.
void handle_joystick()
{
	// Each frame: the mapper disables the sticks when SDL finds no joystick
	JOYSTICK_Enable(0, true);
	JOYSTICK_Enable(1, true);
	const auto pressed = [](const unsigned id) {
		return input_state_cb(0, RETRO_DEVICE_JOYPAD, 0, id) != 0;
	};
	const auto axis = [](const unsigned index, const unsigned id) {
		return static_cast<int16_t>(
		        input_state_cb(0, RETRO_DEVICE_ANALOG, index, id));
	};

	int16_t x = axis(RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X);
	int16_t y = axis(RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_Y);
	if (pressed(RETRO_DEVICE_ID_JOYPAD_LEFT)) {
		x = -32768;
	} else if (pressed(RETRO_DEVICE_ID_JOYPAD_RIGHT)) {
		x = 32767;
	}
	if (pressed(RETRO_DEVICE_ID_JOYPAD_UP)) {
		y = -32768;
	} else if (pressed(RETRO_DEVICE_ID_JOYPAD_DOWN)) {
		y = 32767;
	}
	JOYSTICK_Move_X(0, x);
	JOYSTICK_Move_Y(0, y);
	JOYSTICK_Move_X(1, axis(RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_X));
	JOYSTICK_Move_Y(1, axis(RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_Y));
	JOYSTICK_Button(0, 0, pressed(RETRO_DEVICE_ID_JOYPAD_B));
	JOYSTICK_Button(0, 1, pressed(RETRO_DEVICE_ID_JOYPAD_A));
	JOYSTICK_Button(1, 0, pressed(RETRO_DEVICE_ID_JOYPAD_Y));
	JOYSTICK_Button(1, 1, pressed(RETRO_DEVICE_ID_JOYPAD_X));
}

void set_input_descriptors()
{
	static const retro_input_descriptor descriptors[] = {
	        {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT, "Joystick Left"},
	        {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_UP, "Joystick Up"},
	        {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_DOWN, "Joystick Down"},
	        {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT, "Joystick Right"},
	        {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B, "Button 1"},
	        {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A, "Button 2"},
	        {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_Y, "Button 3"},
	        {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_X, "Button 4"},
	        {0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X, "Joystick X"},
	        {0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_Y, "Joystick Y"},
	        {0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_X, "Second Stick X (Rudder, Throttle)"},
	        {0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_Y, "Second Stick Y"},
	        {0, 0, 0, 0, nullptr},
	};
	environ_cb(RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS,
	           const_cast<retro_input_descriptor*>(descriptors));
}

void send_audio()
{
	const auto rate = MIXER_LibretroSampleRate();
	// A little over a frame's worth, so a backlog drains.
	const auto max_frames = static_cast<size_t>(rate / 60.0 * 1.5) + 1;
	const auto n = MIXER_LibretroTakeFrames(audio_in, max_frames);
	if (n == 0) {
		return;
	}
	audio_out.resize(n * 2);
	for (size_t i = 0; i < n; ++i) {
		const auto l = std::lround(std::clamp(audio_in[i].left, -1.0f, 1.0f) * 32767.0f);
		const auto r = std::lround(std::clamp(audio_in[i].right, -1.0f, 1.0f) * 32767.0f);
		audio_out[i * 2]     = static_cast<int16_t>(l);
		audio_out[i * 2 + 1] = static_cast<int16_t>(r);
	}
	size_t done = 0;
	while (done < n) {
		done += audio_batch_cb(audio_out.data() + done * 2, n - done);
	}
}

} // namespace

// The bridge: called from the emulator

// Set once the machine has run: states can be taken from then on, at the
// points where the emulator hands the frontend its turn
static bool machine_running = false;

void LIBRETRO_Yield()
{
	machine_running = true;
	co_switch(main_thread);
}

int LIBRETRO_TakeTicks()
{
	if (ms_budget < 1.0) {
		return 0;
	}
	const int ms = static_cast<int>(ms_budget);
	ms_budget -= ms;
	return ms;
}

void LIBRETRO_SubmitFrame(const uint32_t* pixels, const int width,
                          const int height, const int pitch)
{
	if (width <= 0 || height <= 0) {
		return;
	}
	const int w = std::min(width, MaxWidth);
	const int h = std::min(height, MaxHeight);
	if (w != frame_width || h != frame_height) {
		frame_width    = w;
		frame_height   = h;
		geometry_dirty = true;
	}
	frame_pitch = w * 4;
	frame.resize(static_cast<size_t>(w) * h);
	for (int y = 0; y < h; ++y) {
		std::memcpy(frame.data() + static_cast<size_t>(y) * w,
		            reinterpret_cast<const uint8_t*>(pixels) + static_cast<size_t>(y) * pitch,
		            static_cast<size_t>(w) * 4);
	}
	frame_new = true;
}

void LIBRETRO_SetRenderSize(const int width, const int height,
                            const double pixel_aspect)
{
	if (width <= 0 || height <= 0) {
		return;
	}
	const double aspect = width * pixel_aspect / height;
	if (std::abs(aspect - frame_aspect) > 0.001) {
		frame_aspect   = aspect;
		geometry_dirty = true;
	}
}

double LIBRETRO_FrameMs()
{
	return frame_ms;
}

bool LIBRETRO_TakeSettingChange(std::string& property, std::string& value)
{
	if (setting_changes.empty()) {
		return false;
	}
	property = setting_changes.front().first;
	value    = setting_changes.front().second;
	setting_changes.erase(setting_changes.begin());
	return true;
}

std::string LIBRETRO_GetConfigDir()
{
	return system_dir + "/DOSBox-staging";
}

// The libretro API

RETRO_API void retro_set_environment(retro_environment_t cb)
{
	environ_cb = cb;

	bool no_game = true;
	environ_cb(RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME, &no_game);

	// Host files through the frontend's VFS (v3: with directories)
	retro_vfs_interface_info vfs_info = {3, nullptr};
	if (environ_cb(RETRO_ENVIRONMENT_GET_VFS_INTERFACE, &vfs_info) && vfs_info.iface) {
		LRVFS_SetInterface(vfs_info.iface, vfs_info.required_interface_version);
	} else {
		LRVFS_SetInterface(nullptr, 0);
	}

	set_core_options();
}

RETRO_API void retro_set_video_refresh(retro_video_refresh_t cb)
{
	video_cb = cb;
}

RETRO_API void retro_set_audio_sample(retro_audio_sample_t) {}

RETRO_API void retro_set_audio_sample_batch(retro_audio_sample_batch_t cb)
{
	audio_batch_cb = cb;
}

RETRO_API void retro_set_input_poll(retro_input_poll_t cb)
{
	input_poll_cb = cb;
}

RETRO_API void retro_set_input_state(retro_input_state_t cb)
{
	input_state_cb = cb;
}

RETRO_API unsigned retro_api_version()
{
	return RETRO_API_VERSION;
}

RETRO_API void retro_get_system_info(retro_system_info* info)
{
	std::memset(info, 0, sizeof(*info));
	info->library_name     = "DOSBox-staging";
#ifdef LR_VERSION
	info->library_version  = LR_VERSION;
#else
	info->library_version  = DOSBOX_VERSION;
#endif
	info->valid_extensions = "exe|com|bat|conf|zip";
	info->need_fullpath    = true;
	info->block_extract    = true;
}

RETRO_API void retro_get_system_av_info(retro_system_av_info* info)
{
	std::memset(info, 0, sizeof(*info));
	info->geometry.base_width   = static_cast<unsigned>(frame_width);
	info->geometry.base_height  = static_cast<unsigned>(frame_height);
	info->geometry.max_width    = MaxWidth;
	info->geometry.max_height   = MaxHeight;
	info->geometry.aspect_ratio = static_cast<float>(frame_aspect);
	info->timing.fps            = 1000.0 / frame_ms;
	info->timing.sample_rate    = 48000;
}

RETRO_API void retro_init()
{
	retro_log_callback logging = {};
	if (environ_cb(RETRO_ENVIRONMENT_GET_LOG_INTERFACE, &logging)) {
		log_cb = logging.log;
	}

	const char* dir = nullptr;
	if (environ_cb(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY, &dir) && dir) {
		system_dir = dir;
	}
	if (environ_cb(RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY, &dir) && dir) {
		save_dir = dir;
	}
	if (system_dir.empty()) {
		system_dir = ".";
	}

	retro_keyboard_callback kb = {keyboard_cb};
	environ_cb(RETRO_ENVIRONMENT_SET_KEYBOARD_CALLBACK, &kb);
	set_input_descriptors();
}

RETRO_API void retro_deinit() {}

RETRO_API void retro_set_controller_port_device(unsigned, unsigned) {}

RETRO_API void retro_reset() {}

RETRO_API bool retro_load_game(const retro_game_info* game)
{
	retro_pixel_format fmt = RETRO_PIXEL_FORMAT_XRGB8888;
	if (!environ_cb(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &fmt)) {
		log(RETRO_LOG_ERROR, "XRGB8888 is not supported");
		return false;
	}

	content_path = (game && game->path) ? game->path : "";
	option_values.clear();
	std::string signature = content_path;
	for (const auto& option : options()) {
		option_values.push_back(get_option(option));
		signature += "|" + option_values.back();
	}
	// A state loads only into the machine it was saved from
	SAVESTATE_SetSignature(signature);
	machine_running = false;

	frame.assign(static_cast<size_t>(frame_width) * frame_height, 0);

	main_thread = co_active();
	emu_thread  = co_create(16 * 1024 * 1024 * sizeof(void*) / 8, emu_thread_main);
	return emu_thread != nullptr;
}

RETRO_API bool retro_load_game_special(unsigned, const retro_game_info*, size_t)
{
	return false;
}

RETRO_API void retro_run()
{
	if (emu_finished) {
		if (!shutdown_reported) {
			shutdown_reported = true;
			environ_cb(RETRO_ENVIRONMENT_SHUTDOWN, nullptr);
		}
		video_cb(nullptr, static_cast<unsigned>(frame_width),
		         static_cast<unsigned>(frame_height), static_cast<size_t>(frame_pitch));
		return;
	}

	check_options();
	handle_input();

	ms_budget += frame_ms;
	co_switch(emu_thread);

	if (geometry_dirty) {
		geometry_dirty = false;
		retro_game_geometry geometry = {};
		geometry.base_width   = static_cast<unsigned>(frame_width);
		geometry.base_height  = static_cast<unsigned>(frame_height);
		geometry.max_width    = MaxWidth;
		geometry.max_height   = MaxHeight;
		geometry.aspect_ratio = static_cast<float>(frame_aspect);
		environ_cb(RETRO_ENVIRONMENT_SET_GEOMETRY, &geometry);
	}

	if (frame_new && !frame.empty()) {
		frame_new = false;
		video_cb(frame.data(), static_cast<unsigned>(frame_width),
		         static_cast<unsigned>(frame_height), static_cast<size_t>(frame_pitch));
	} else {
		video_cb(nullptr, static_cast<unsigned>(frame_width),
		         static_cast<unsigned>(frame_height), static_cast<size_t>(frame_pitch));
	}

	send_audio();
}

RETRO_API void retro_unload_game()
{
	if (emu_thread && !emu_finished) {
		// Let DOSBox shut down as it would on closing its window.
		DOSBOX_RequestShutdown();
		for (int i = 0; i < 600 && !emu_finished; ++i) {
			ms_budget += frame_ms;
			co_switch(emu_thread);
		}
	}
	if (emu_thread) {
		co_delete(emu_thread);
		emu_thread = nullptr;
	}
}

RETRO_API unsigned retro_get_region()
{
	return RETRO_REGION_NTSC;
}

RETRO_API void* retro_get_memory_data(unsigned)
{
	return nullptr;
}

RETRO_API size_t retro_get_memory_size(unsigned)
{
	return 0;
}

// The machine saved, with the mixer thread (which runs the sound devices)
// held still
static void show_error(const std::string& text)
{
	log(RETRO_LOG_ERROR, "%s", text.c_str());
	retro_message_ext message = {};
	message.msg      = text.c_str();
	message.duration = 4000;
	message.priority = 1;
	message.level    = RETRO_LOG_ERROR;
	message.target   = RETRO_MESSAGE_TARGET_OSD;
	message.type     = RETRO_MESSAGE_TYPE_NOTIFICATION;
	environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE_EXT, &message);
}

static bool save_machine(std::vector<uint8_t>& state, std::string& error)
{
	MIXER_LockMixerThread();
	const bool saved = SAVESTATE_Save(state, &error);
	MIXER_UnlockMixerThread();
	return saved;
}

// The largest state so far, with room to spare: the frontend sizes its
// buffers by it, and a state's size varies a little (queued bytes)
static size_t state_size_max = 0;
constexpr size_t StateSizeSlack = 256 * 1024;

RETRO_API size_t retro_serialize_size()
{
	if (!machine_running) {
		return 0;
	}
	std::vector<uint8_t> state;
	std::string error;
	if (!save_machine(state, error)) {
		return 0; // the frontend then offers no states
	}
	state_size_max = std::max(state_size_max, state.size() + StateSizeSlack);
	return state_size_max;
}

RETRO_API bool retro_serialize(void* data, size_t size)
{
	if (!machine_running || !data) {
		return false;
	}
	static std::vector<uint8_t> state;
	std::string error;
	if (!save_machine(state, error)) {
		show_error("Cannot save the state: " + error);
		return false;
	}
	if (state.size() > size) {
		log(RETRO_LOG_ERROR, "Save state: %zu bytes, the frontend gave %zu",
		    state.size(), size);
		return false;
	}
	std::memcpy(data, state.data(), state.size());
	std::memset(static_cast<uint8_t*>(data) + state.size(), 0, size - state.size());
	return true;
}

RETRO_API bool retro_unserialize(const void* data, size_t size)
{
	if (!machine_running || !data) {
		return false;
	}
	std::string error;
	MIXER_LockMixerThread();
	const bool loaded = SAVESTATE_Load(static_cast<const uint8_t*>(data), size, error);
	MIXER_UnlockMixerThread();
	if (loaded) {
		MIDI_AfterStateLoad();
	}
	if (!loaded) {
		show_error("Cannot load the state: " + error);
		return false;
	}
	return true;
}

RETRO_API void retro_cheat_reset() {}

RETRO_API void retro_cheat_set(unsigned, bool, const char*) {}
