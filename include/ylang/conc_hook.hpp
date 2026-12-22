#pragma once
// How a native task waits for a descriptor when a library (called through the VM bridge) or the file layer asks for it (src/conc.cpp: concWaitFdFor, concOffload).
// No VM headers: src/strict_task_rt.cpp registers it, tests/native_rt stubs it.
struct ConcNativeHooks {
	bool (*can_yield)();
	int (*wait_fd)(int fd, bool forWrite, double timeout, int line, int col); // as concWaitFdFor, without the VM's -1
};
extern ConcNativeHooks g_concNative;
