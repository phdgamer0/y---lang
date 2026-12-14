// YMM_CRASH_TRACE=1: on a crash print the exception code and a symbolized stack (needs ymm.pdb next to ymm.exe); a debugging aid for MSVC builds
#include <windows.h>
#include <dbghelp.h>
#include <cstdio>
#include <cstring>
#include <iostream>
#pragma comment(lib, "dbghelp.lib")
static LONG WINAPI crashTrace(EXCEPTION_POINTERS *ep) {
	std::cout.flush();
	fprintf(stderr, "CRASH code=%08lx at %p\n", ep->ExceptionRecord->ExceptionCode, ep->ExceptionRecord->ExceptionAddress);
	{
		const EXCEPTION_RECORD *er = ep->ExceptionRecord;
		const CONTEXT *cx = ep->ContextRecord;
		NT_TIB *tib = (NT_TIB *)NtCurrentTeb();
		fprintf(stderr, "  info: nparams=%lu p0=%llx p1=%llx\n", er->NumberParameters, er->NumberParameters > 0 ? (unsigned long long)er->ExceptionInformation[0] : 0ULL, er->NumberParameters > 1 ? (unsigned long long)er->ExceptionInformation[1] : 0ULL);
		fprintf(stderr, "  rip=%llx rsp=%llx rbp=%llx rcx=%llx rdx=%llx rax=%llx stack=[%p..%p]\n", cx->Rip, cx->Rsp, cx->Rbp, cx->Rcx, cx->Rdx, cx->Rax, tib->StackLimit, tib->StackBase);
		fprintf(stderr, "  code:");
		for (int i = 0; i < 24; i++) fprintf(stderr, " %02x", ((unsigned char *)cx->Rip)[i]);
		fprintf(stderr, "\n");
	}
	HANDLE proc = GetCurrentProcess();
	SymSetOptions(SYMOPT_LOAD_LINES | SYMOPT_UNDNAME);
	SymInitialize(proc, nullptr, TRUE);
	void *frames[48];
	USHORT n = CaptureStackBackTrace(0, 48, frames, nullptr);
	char buf[sizeof(SYMBOL_INFO) + 256];
	for (USHORT i = 0; i < n; i++) {
		SYMBOL_INFO *sym = (SYMBOL_INFO *)buf;
		memset(sym, 0, sizeof(SYMBOL_INFO));
		sym->SizeOfStruct = sizeof(SYMBOL_INFO);
		sym->MaxNameLen = 255;
		DWORD64 off = 0;
		if (SymFromAddr(proc, (DWORD64)frames[i], &off, sym)) fprintf(stderr, "  #%u %s+0x%llx\n", (unsigned)i, sym->Name, (unsigned long long)off);
		else fprintf(stderr, "  #%u %p\n", (unsigned)i, frames[i]);
	}
	return EXCEPTION_EXECUTE_HANDLER;
}
void ymmInstallCrashTrace() { SetUnhandledExceptionFilter(crashTrace); }
