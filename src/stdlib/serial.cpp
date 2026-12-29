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

#ifndef _WIN32
// the constant of a speed: B9600 is 13 on Linux before glibc 2.42, not 9600. B0: unknown
static speed_t speedOf(int baud) {
	static const struct { int baud; speed_t code; } rows[] = {{1200, B1200}, {2400, B2400}, {4800, B4800}, {9600, B9600}, {19200, B19200}, {38400, B38400}, {57600, B57600}, {115200, B115200}, {230400, B230400},
#ifdef B460800
		{460800, B460800},
#endif
#ifdef B921600
		{921600, B921600},
#endif
#ifdef B1000000
		{1000000, B1000000},
#endif
	};
	for (auto &r : rows)
		if (r.baud == baud)
			return r.code;
	return B0;
}
#endif

void Interpreter::registerSerialModule() {
	modules["Serial"] = [](std::shared_ptr<Env> env, const vector<string> &symbols) {
		auto moduleNamespace = std::make_shared<ClassObject>("Serial");
		moduleNamespace->mro.push_back(moduleNamespace.get());
		static auto serialClass = std::make_shared<ClassObject>("SerialObj");
		auto define = [&](string name, NativeFunc f, const char *spec = nullptr) {
			if (spec)
				f = guardNative("Serial." + name, spec, f);
			moduleNamespace->staticFields[name] = Value::Native(f);
		};
		serialClass->methods["read"] = ClassObject::MethodInfo{
			Value::Native(guardNative("Serial.read", "self:a, cls:a, size:i", [](const vector<Value> &args, int l, int c) -> Value {
				auto *self = static_cast<InstanceObject *>(args[0].ref.get());
				if (args[2].asInt() < 0 || args[2].asInt() > INT_MAX - 1)
					throw ValueError("Serial.read() needs a size of 0 or more, got " + std::to_string(args[2].asInt()), l, c);
				int n = (int)args[2].asInt();
#ifdef _WIN32
				HANDLE hComm = (HANDLE)self->fields["ptr"].aspInt();
				char *buf = new char[n + 1];
				DWORD bytesRead = 0;
				ReadFile(hComm, buf, n, &bytesRead, NULL);
				buf[bytesRead] = '\0';
				string res(buf, bytesRead);
				delete[] buf;
				return Value::String(res);
#else
				int fd = (int)(intptr_t)self->fields["ptr"].aspInt();
				char *buf = new char[n + 1];
				ssize_t bytesRead = ::read(fd, buf, (size_t)n);
				if (bytesRead < 0)
					bytesRead = 0;
				buf[bytesRead] = '\0';
				string res(buf, (size_t)bytesRead);
				delete[] buf;
				return Value::String(res);
#endif
			})),
			AccessLevel::PUBLIC};
		serialClass->methods["write"] = ClassObject::MethodInfo{
			Value::Native(guardNative("Serial.write", "self:a, cls:a, data:s", [](const vector<Value> &args, int /*l*/, int /*c*/) -> Value {
				auto *self = static_cast<InstanceObject *>(args[0].ref.get());
				string data = args[2].asString();
#ifdef _WIN32
				HANDLE hComm = (HANDLE)self->fields["ptr"].aspInt();
				DWORD bytesWritten = 0;
				WriteFile(hComm, data.c_str(), data.length(), &bytesWritten, NULL);
				return Value::Int(bytesWritten);
#else
				int fd = (int)(intptr_t)self->fields["ptr"].aspInt();
				const ssize_t bytesWritten = ::write(fd, data.c_str(), data.length());
				return Value::Int(bytesWritten);
#endif
			})),
			AccessLevel::PUBLIC};
		serialClass->methods["close"] = ClassObject::MethodInfo{
			Value::Native(guardNative("Serial.close", "self:a, cls:a", [](const vector<Value> &args, int /*l*/, int /*c*/) -> Value {
				auto *self = static_cast<InstanceObject *>(args[0].ref.get());
#ifdef _WIN32
				HANDLE hComm = (HANDLE)self->fields["ptr"].aspInt();
				CloseHandle(hComm);
#else
				int fd = (int)(intptr_t)self->fields["ptr"].aspInt();
				if (fd >= 0)
					::close(fd);
				self->fields["ptr"] = Value::pInt((void *)(intptr_t)-1); // a second close() must not close a file that got the same number since
#endif
				return Value::None();
			})),
			AccessLevel::PUBLIC};
		define("open", [=](const vector<Value> &args, int l, int c) -> Value {
			string port = args[0].asString();
			if (args[1].asInt() < 1 || args[1].asInt() > INT_MAX)
				throw ValueError("Serial.open() needs a baud rate of 1 or more, got " + std::to_string(args[1].asInt()), l, c);
			const int baud = (int)args[1].asInt();
			auto inst = std::make_shared<InstanceObject>(serialClass.get());
#ifdef _WIN32
			HANDLE hComm = CreateFileA(port.c_str(), GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
			if (hComm == INVALID_HANDLE_VALUE)
				throw RuntimeError("Failed to open port", l, c);
			DCB dcbSerialParams = {0};
			dcbSerialParams.DCBlength = sizeof(dcbSerialParams);
			GetCommState(hComm, &dcbSerialParams);
			dcbSerialParams.BaudRate = baud;
			dcbSerialParams.ByteSize = 8;
			dcbSerialParams.StopBits = ONESTOPBIT;
			dcbSerialParams.Parity = NOPARITY;
			SetCommState(hComm, &dcbSerialParams);
			COMMTIMEOUTS timeouts = {0};
			timeouts.ReadIntervalTimeout = 50;
			timeouts.ReadTotalTimeoutConstant = 50;
			timeouts.ReadTotalTimeoutMultiplier = 10;
			timeouts.WriteTotalTimeoutConstant = 50;
			timeouts.WriteTotalTimeoutMultiplier = 10;
			SetCommTimeouts(hComm, &timeouts);
			inst->fields["ptr"] = Value::pInt((void *)hComm);
#else
			int fd = ::open(port.c_str(), O_RDWR | O_NOCTTY | O_SYNC);
			if (fd < 0) throw RuntimeError("Failed to open port", l, c);
			struct termios tty;
			if (tcgetattr(fd, &tty) != 0) {
				::close(fd);
				throw RuntimeError("Error from tcgetattr", l, c);
			}
			const speed_t speed = speedOf(baud);
			if (speed == B0) {
				::close(fd);
				throw ValueError("Serial.open() does not know the speed " + std::to_string(baud), l, c);
			}
			cfsetospeed(&tty, speed);
			cfsetispeed(&tty, speed);
			tty.c_cflag = (tty.c_cflag & ~CSIZE) | CS8;
			tty.c_iflag &= ~IGNBRK;
			tty.c_lflag = 0;
			tty.c_oflag = 0;
			tty.c_cc[VMIN]  = 0;
			tty.c_cc[VTIME] = 5;
			tty.c_iflag &= ~(IXON | IXOFF | IXANY);
			tty.c_cflag |= (CLOCAL | CREAD);
			tty.c_cflag &= ~(PARENB | PARODD);
			tty.c_cflag &= ~CSTOPB;
			tty.c_cflag &= ~CRTSCTS;
			if (tcsetattr(fd, TCSANOW, &tty) != 0) {
				::close(fd);
				throw RuntimeError("Error from tcsetattr", l, c);
			}
			inst->fields["ptr"] = Value::pInt((void*)(intptr_t)fd);
#endif
			Value v;
			v.type = ValueType::INSTANCE;
			v.ref = inst;
			return v;
		}, "port:s, baud:i");
		Value modVal;
		modVal.type = ValueType::CLASS;
		modVal.ref = moduleNamespace;
		if (symbols.empty())
			env->set("Serial", modVal, true, true);
	};
}
