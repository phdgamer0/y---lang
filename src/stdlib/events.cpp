#include <deque>
#include "ylang/vm.hpp"
#include "objects.hpp"
#include "types.hpp"
#include "ylang/stdlib_args.hpp"

#ifdef _WIN32
#include <shellapi.h>
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#if !defined(_WIN32) && defined(YLANG_HAS_XTEST)
#define Font X11_Font
#define Status X11_Status
#define Success X11_Success
#define None X11_None
#define Bool X11_Bool
#include <X11/Xlib.h>
#include <X11/extensions/XTest.h>
#include <X11/keysym.h>
#undef Font
#undef Status
#undef Success
#undef None
#undef Bool
#include <dlfcn.h>
// X11 is loaded when a program imports Events, not at the start of every program
namespace {
struct X11Api {
	void *x = dlopen("libX11.so.6", RTLD_NOW), *t = dlopen("libXtst.so.6", RTLD_NOW);
	template <class F> F *get(void *lib, const char *name, F *) { return lib ? reinterpret_cast<F *>(dlsym(lib, name)) : nullptr; }
#define X11_CALL(lib, name) decltype(&::name) name = get(lib, #name, static_cast<decltype(&::name)>(nullptr));
	X11_CALL(x, XOpenDisplay) X11_CALL(x, XFlush) X11_CALL(x, XKeysymToKeycode) X11_CALL(x, XQueryKeymap)
	X11_CALL(t, XTestFakeKeyEvent) X11_CALL(t, XTestFakeButtonEvent) X11_CALL(t, XTestFakeMotionEvent)
#undef X11_CALL
};
const X11Api &x11() { static const X11Api api; return api; }
} // namespace
#define XOpenDisplay(name) (x11().x && x11().t ? x11().XOpenDisplay(name) : nullptr)
#define XFlush x11().XFlush
#define XKeysymToKeycode x11().XKeysymToKeycode
#define XQueryKeymap x11().XQueryKeymap
#define XTestFakeKeyEvent x11().XTestFakeKeyEvent
#define XTestFakeButtonEvent x11().XTestFakeButtonEvent
#define XTestFakeMotionEvent x11().XTestFakeMotionEvent
#elif !defined(_WIN32)
// shortcut: no X11/XTest here (macOS, headless Linux), so the Events module is a no-op; port to Quartz events for macOS support
typedef struct _XDisplay Display;
typedef unsigned char KeyCode;
#define CurrentTime 0L
static inline Display *XOpenDisplay(const char *) { return nullptr; }
static inline int XFlush(Display *) { return 0; }
static inline KeyCode XKeysymToKeycode(Display *, unsigned long) { return 0; }
static inline int XQueryKeymap(Display *, char *) { return 0; }
static inline int XTestFakeKeyEvent(Display *, unsigned, int, unsigned long) { return 0; }
static inline int XTestFakeButtonEvent(Display *, unsigned, int, unsigned long) { return 0; }
static inline int XTestFakeMotionEvent(Display *, int, int, int, unsigned long) { return 0; }
#endif


// Portable key names (owner ruling: a `Key` Enum). A Key value is 0x40000000 + its index, above every Windows virtual-key code and X11 keysym,
// so the functions take `Key | int`: a plain int is still a platform code and passes through unchanged.
Value makeLibEnum(const string &name, const vector<std::pair<string, long long>> &members); // filestream.cpp
namespace {
struct KeyRow { const char *name; int vk; long keysym; };
const long long KEY_BASE = 0x40000000;
const vector<KeyRow> &keyRows() {
	static const vector<KeyRow> rows = [] {
		vector<KeyRow> r;
		static std::deque<string> names; // the table keeps the C strings
		for (char ch = 'A'; ch <= 'Z'; ch++) {
			names.push_back(string(1, ch));
			r.push_back({names.back().c_str(), ch, ch + 32});
		}
		for (int d = 0; d <= 9; d++) {
			names.push_back("NUM_" + std::to_string(d));
			r.push_back({names.back().c_str(), 0x30 + d, 0x30 + d});
		}
		for (int f = 1; f <= 12; f++) {
			names.push_back("F" + std::to_string(f));
			r.push_back({names.back().c_str(), 0x6F + f, 0xFFBD + f});
		}
		const KeyRow more[] = {{"ESCAPE", 0x1B, 0xFF1B}, {"ENTER", 0x0D, 0xFF0D}, {"TAB", 0x09, 0xFF09}, {"SPACE", 0x20, 0x20}, {"BACKSPACE", 0x08, 0xFF08},
			{"DELETE", 0x2E, 0xFFFF}, {"INSERT", 0x2D, 0xFF63}, {"HOME", 0x24, 0xFF50}, {"END", 0x23, 0xFF57}, {"PAGE_UP", 0x21, 0xFF55}, {"PAGE_DOWN", 0x22, 0xFF56},
			{"LEFT", 0x25, 0xFF51}, {"UP", 0x26, 0xFF52}, {"RIGHT", 0x27, 0xFF53}, {"DOWN", 0x28, 0xFF54}, {"SHIFT", 0x10, 0xFFE1}, {"CTRL", 0x11, 0xFFE3},
			{"ALT", 0x12, 0xFFE9}, {"CAPS_LOCK", 0x14, 0xFFE5}};
		for (auto &m : more)
			r.push_back(m);
		return r;
	}();
	return rows;
}
// the platform code of a key argument: a Key value maps through the table, any other int is already a platform code
long long platformKey(long long k) {
	if (k >= KEY_BASE && k - KEY_BASE < (long long)keyRows().size()) {
		const KeyRow &r = keyRows()[k - KEY_BASE];
#ifdef _WIN32
		return r.vk;
#else
		return r.keysym;
#endif
	}
	return k;
}
} // namespace

void Interpreter::registerEventsModule() {
	modules["Events"] = [](std::shared_ptr<Env> env, const vector<string> &symbols) {
		auto moduleNamespace = std::make_shared<ClassObject>("Events");
		moduleNamespace->mro.push_back(moduleNamespace.get());
		auto define = [&](string name, NativeFunc f, const char *spec = nullptr) {
			if (spec)
				f = guardNative("Events." + name, spec, f);
			moduleNamespace->staticFields[name] = Value::Native(f);
		};

#ifndef _WIN32
		// Setup global display for XTest
		static Display *x_display = XOpenDisplay(nullptr);
#endif

		define("key_down", [=](const vector<Value> &args, int /*l*/, int /*c*/) {
			int key = (int)platformKey(args[0].asInt());
#ifdef _WIN32
			INPUT input = {0};
			input.type = INPUT_KEYBOARD;
			input.ki.wVk = key;
			SendInput(1, &input, sizeof(INPUT));
#else
			if (x_display) {
				KeyCode code = XKeysymToKeycode(x_display, key);
				if (code != 0) { XTestFakeKeyEvent(x_display, code, true, CurrentTime); XFlush(x_display); }
			}
#endif
			return Value::None();
		}, "code:i");

		define("key_up", [=](const vector<Value> &args, int /*l*/, int /*c*/) {
			int key = (int)platformKey(args[0].asInt());
#ifdef _WIN32
			INPUT input = {0};
			input.type = INPUT_KEYBOARD;
			input.ki.wVk = key;
			input.ki.dwFlags = KEYEVENTF_KEYUP;
			SendInput(1, &input, sizeof(INPUT));
#else
			if (x_display) {
				KeyCode code = XKeysymToKeycode(x_display, key);
				if (code != 0) { XTestFakeKeyEvent(x_display, code, false, CurrentTime); XFlush(x_display); }
			}
#endif
			return Value::None();
		}, "code:i");

		define("key_press", [=](const vector<Value> &args, int /*l*/, int /*c*/) {
			int key = (int)platformKey(args[0].asInt());
#ifdef _WIN32
			INPUT inputs[2] = {0};
			inputs[0].type = INPUT_KEYBOARD;
			inputs[0].ki.wVk = key;
			inputs[1].type = INPUT_KEYBOARD;
			inputs[1].ki.wVk = key;
			inputs[1].ki.dwFlags = KEYEVENTF_KEYUP;
			SendInput(2, inputs, sizeof(INPUT));
#else
			if (x_display) {
				KeyCode code = XKeysymToKeycode(x_display, key);
				if (code != 0) { 
					XTestFakeKeyEvent(x_display, code, true, CurrentTime); 
					XTestFakeKeyEvent(x_display, code, false, CurrentTime); 
					XFlush(x_display); 
				}
			}
#endif
			return Value::None();
		}, "code:i");

		define("mouse_move", [=](const vector<Value> &args, int /*l*/, int /*c*/) {
			int x = (int)args[0].asInt();
			int y = (int)args[1].asInt();
#ifdef _WIN32
			SetCursorPos(x, y);
#else
			if (x_display) { XTestFakeMotionEvent(x_display, -1, x, y, CurrentTime); XFlush(x_display); }
#endif
			return Value::None();
		}, "x:i, y:i");

		define("mouse_down", [=](const vector<Value> &args, int /*l*/, int /*c*/) {
			int btn = (int)args[0].asInt();
#ifdef _WIN32
			INPUT input = {0};
			input.type = INPUT_MOUSE;
			if (btn == 0)
				input.mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
			else if (btn == 1)
				input.mi.dwFlags = MOUSEEVENTF_RIGHTDOWN;
			else if (btn == 2)
				input.mi.dwFlags = MOUSEEVENTF_MIDDLEDOWN;
			SendInput(1, &input, sizeof(INPUT));
#else
			if (x_display) {
				int xbtn = (btn == 0) ? 1 : ((btn == 1) ? 3 : 2);
				XTestFakeButtonEvent(x_display, xbtn, true, CurrentTime); XFlush(x_display);
			}
#endif
			return Value::None();
		}, "button:i");

		define("mouse_up", [=](const vector<Value> &args, int /*l*/, int /*c*/) {
			int btn = (int)args[0].asInt();
#ifdef _WIN32
			INPUT input = {0};
			input.type = INPUT_MOUSE;
			if (btn == 0)
				input.mi.dwFlags = MOUSEEVENTF_LEFTUP;
			else if (btn == 1)
				input.mi.dwFlags = MOUSEEVENTF_RIGHTUP;
			else if (btn == 2)
				input.mi.dwFlags = MOUSEEVENTF_MIDDLEUP;
			SendInput(1, &input, sizeof(INPUT));
#else
			if (x_display) {
				int xbtn = (btn == 0) ? 1 : ((btn == 1) ? 3 : 2);
				XTestFakeButtonEvent(x_display, xbtn, false, CurrentTime); XFlush(x_display);
			}
#endif
			return Value::None();
		}, "button:i");

		define("mouse_click", [=](const vector<Value> &args, int /*l*/, int /*c*/) {
			int btn = (int)args[0].asInt();
#ifdef _WIN32
			INPUT inputs[2] = {0};
			inputs[0].type = INPUT_MOUSE;
			inputs[1].type = INPUT_MOUSE;
			if (btn == 0) {
				inputs[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
				inputs[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
			} else if (btn == 1) {
				inputs[0].mi.dwFlags = MOUSEEVENTF_RIGHTDOWN;
				inputs[1].mi.dwFlags = MOUSEEVENTF_RIGHTUP;
			} else if (btn == 2) {
				inputs[0].mi.dwFlags = MOUSEEVENTF_MIDDLEDOWN;
				inputs[1].mi.dwFlags = MOUSEEVENTF_MIDDLEUP;
			}
			SendInput(2, inputs, sizeof(INPUT));
#else
			if (x_display) {
				int xbtn = (btn == 0) ? 1 : ((btn == 1) ? 3 : 2);
				XTestFakeButtonEvent(x_display, xbtn, true, CurrentTime);
				XTestFakeButtonEvent(x_display, xbtn, false, CurrentTime);
				XFlush(x_display);
			}
#endif
			return Value::None();
		}, "button:i");

		define("mouse_click_every", [=](const vector<Value> &args, int /*l*/, int /*c*/) {
			int btn = (int)args[0].asInt();
			int interval = (int)args[1].asInt();
			int escape_key = (int)platformKey(args[2].asInt());
			auto isKeyDown = [=](int key) -> bool {
#ifdef _WIN32
				return (GetAsyncKeyState(key) & 0x8000) != 0;
#else
				if (!x_display) return false;
				char keys_return[32];
				XQueryKeymap(x_display, keys_return);
				KeyCode kc = XKeysymToKeycode(x_display, key);
				if (kc == 0) return false;
				return (keys_return[kc / 8] & (1 << (kc % 8))) != 0;
#endif
			};
			while (!isKeyDown(escape_key)) {
#ifdef _WIN32
				INPUT inputs[2] = {0};
				inputs[0].type = INPUT_MOUSE;
				inputs[1].type = INPUT_MOUSE;
				if (btn == 0) {
					inputs[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
					inputs[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
				} else if (btn == 1) {
					inputs[0].mi.dwFlags = MOUSEEVENTF_RIGHTDOWN;
					inputs[1].mi.dwFlags = MOUSEEVENTF_RIGHTUP;
				} else if (btn == 2) {
					inputs[0].mi.dwFlags = MOUSEEVENTF_MIDDLEDOWN;
					inputs[1].mi.dwFlags = MOUSEEVENTF_MIDDLEUP;
				}
				SendInput(2, inputs, sizeof(INPUT));
#else
				if (x_display) {
					int xbtn = (btn == 0) ? 1 : ((btn == 1) ? 3 : 2);
					XTestFakeButtonEvent(x_display, xbtn, true, CurrentTime);
					XTestFakeButtonEvent(x_display, xbtn, false, CurrentTime);
					XFlush(x_display);
				}
#endif
				std::this_thread::sleep_for(std::chrono::milliseconds(interval));
			}
			return Value::None();
		}, "button:i, interval:i, escape_key:i");

		{
			vector<std::pair<string, long long>> members;
			members.reserve(keyRows().size());
			for (size_t i = 0; i < keyRows().size(); i++)
				members.push_back({keyRows()[i].name, KEY_BASE + (long long)i});
			moduleNamespace->staticFields["Key"] = makeLibEnum("Key", members);
		}

		Value modVal;
		modVal.type = ValueType::CLASS;
		modVal.ref = moduleNamespace;
		if (symbols.empty())
			env->set("Events", modVal, true, true);
	};
}
