#pragma once
#include <functional>
// How a native task waits for a descriptor when a library (called through the VM bridge) or the file layer asks for it (src/conc.cpp: concWaitFdFor, concOffload).
// No VM headers: src/strict_task_rt.cpp registers it, tests/native_rt stubs it.
struct ConcNativeHooks {
	bool (*can_yield)();
	int (*wait_fd)(int fd, bool forWrite, double timeout, int line, int col); // as concWaitFdFor, without the VM's -1
	// N11 (D210): a task with a C++ body, and the bridge lock for library code that makes or frees VM values inside such a body
	void (*spawn)(std::function<void()> body);
	void (*bridge_lock)();
	void (*bridge_unlock)();
	void (*turn_due)(); // concTurnDue
	void (*call_done)(); // ys::call_done
	void (*unbridged)(const std::function<void()> &fn); // runs fn, which touches no VM value, with the bridge lock given back: the other workers go on calling libraries
};
extern ConcNativeHooks g_concNative;
// A __destruct__ begins (true) or has ended (false) in the running task (src/vm_ops.cpp, runDestructor): what waits in the scope that dropped the object is put aside, and in a cancelled
// task the waits of the destructor are not cancelled. Null without tasks
inline void (*g_concDestructor)(bool) = nullptr;
