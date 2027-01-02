// Stdlib 2 (D176): the modules Process, Hash, Encoding, Csv, Itertools and Collections. Plain functions over str / list / dict / tuple values:
// the strict checker, the strict native backend (boxed call_mod) and the old native backend reach them the same way as Math or Os.
#include "ylang/features.hpp"
#include "ylang/conc.hpp"
#include "ylang/vm.hpp"
#include "objects.hpp"
#include "types.hpp"
#include "ylang/stdlib_args.hpp"
#include "ylang/lib_typed.hpp"
#include "ylang/stdlib2.hpp"
#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <fstream>
#include <functional>
#include <sstream>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <mutex>
#include <thread>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __APPLE__
extern char **environ; // no header of macOS declares it (glibc does, a second declaration there is a warning)
#endif
#endif

namespace fs = std::filesystem;
using std::string;
using std::vector;

namespace ylt {
// ------------------------------------------------------------------ Hash
namespace {
inline uint32_t rotl(uint32_t x, int n) { return (x << n) | (x >> (32 - n)); }
inline uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
string hexOf(const unsigned char *d, size_t n) {
	static const char *H = "0123456789abcdef";
	string r;
	r.reserve(n * 2);
	for (size_t i = 0; i < n; i++) {
		r += H[d[i] >> 4];
		r += H[d[i] & 15];
	}
	return r;
}
// the padded message of a Merkle-Damgard hash: bytes, 0x80, zeros, the bit length (big or little endian)
string padded(const string &s, bool bigEndian) {
	string m = s;
	m += (char)0x80;
	while (m.size() % 64 != 56) m += (char)0;
	uint64_t bits = (uint64_t)s.size() * 8;
	for (int i = 0; i < 8; i++) m += (char)(bigEndian ? (bits >> (56 - 8 * i)) & 255 : (bits >> (8 * i)) & 255);
	return m;
}
} // namespace
string Sha256(const string &s) {
	static const uint32_t K[64] = {0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
	uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
	string m = padded(s, true);
	for (size_t off = 0; off < m.size(); off += 64) {
		uint32_t w[64];
		for (int i = 0; i < 16; i++) w[i] = ((uint32_t)(unsigned char)m[off + 4 * i] << 24) | ((uint32_t)(unsigned char)m[off + 4 * i + 1] << 16) | ((uint32_t)(unsigned char)m[off + 4 * i + 2] << 8) | (unsigned char)m[off + 4 * i + 3];
		for (int i = 16; i < 64; i++) {
			uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3), s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
			w[i] = w[i - 16] + s0 + w[i - 7] + s1;
		}
		uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
		for (int i = 0; i < 64; i++) {
			uint32_t t1 = hh + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + ((e & f) ^ (~e & g)) + K[i] + w[i];
			uint32_t t2 = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
			hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
		}
		h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
	}
	unsigned char out[32];
	for (int i = 0; i < 8; i++)
		for (int j = 0; j < 4; j++) out[4 * i + j] = (unsigned char)(h[i] >> (24 - 8 * j));
	return hexOf(out, 32);
}
string Sha1(const string &s) {
	uint32_t h[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
	string m = padded(s, true);
	for (size_t off = 0; off < m.size(); off += 64) {
		uint32_t w[80];
		for (int i = 0; i < 16; i++) w[i] = ((uint32_t)(unsigned char)m[off + 4 * i] << 24) | ((uint32_t)(unsigned char)m[off + 4 * i + 1] << 16) | ((uint32_t)(unsigned char)m[off + 4 * i + 2] << 8) | (unsigned char)m[off + 4 * i + 3];
		for (int i = 16; i < 80; i++) w[i] = rotl(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
		uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
		for (int i = 0; i < 80; i++) {
			uint32_t f, k;
			if (i < 20) { f = (b & c) | (~b & d); k = 0x5A827999; }
			else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1; }
			else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
			else { f = b ^ c ^ d; k = 0xCA62C1D6; }
			uint32_t t = rotl(a, 5) + f + e + k + w[i];
			e = d; d = c; c = rotl(b, 30); b = a; a = t;
		}
		h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
	}
	unsigned char out[20];
	for (int i = 0; i < 5; i++)
		for (int j = 0; j < 4; j++) out[4 * i + j] = (unsigned char)(h[i] >> (24 - 8 * j));
	return hexOf(out, 20);
}
string Md5(const string &s) {
	static const int R[64] = {7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21};
	static const auto K = [] { // built once, also when several threads come first
		std::array<uint32_t, 64> t;
		for (int i = 0; i < 64; i++) t[i] = (uint32_t)(uint64_t)(std::fabs(std::sin((double)i + 1)) * 4294967296.0);
		return t;
	}();
	uint32_t h[4] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476};
	string m = padded(s, false);
	for (size_t off = 0; off < m.size(); off += 64) {
		uint32_t w[16];
		for (int i = 0; i < 16; i++) w[i] = (uint32_t)(unsigned char)m[off + 4 * i] | ((uint32_t)(unsigned char)m[off + 4 * i + 1] << 8) | ((uint32_t)(unsigned char)m[off + 4 * i + 2] << 16) | ((uint32_t)(unsigned char)m[off + 4 * i + 3] << 24);
		uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
		for (int i = 0; i < 64; i++) {
			uint32_t f;
			int g;
			if (i < 16) { f = (b & c) | (~b & d); g = i; }
			else if (i < 32) { f = (d & b) | (~d & c); g = (5 * i + 1) % 16; }
			else if (i < 48) { f = b ^ c ^ d; g = (3 * i + 5) % 16; }
			else { f = c ^ (b | ~d); g = (7 * i) % 16; }
			uint32_t t = d;
			d = c;
			c = b;
			b = b + rotl(a + f + K[i] + w[g], R[i]);
			a = t;
		}
		h[0] += a; h[1] += b; h[2] += c; h[3] += d;
	}
	unsigned char out[16];
	for (int i = 0; i < 4; i++)
		for (int j = 0; j < 4; j++) out[4 * i + j] = (unsigned char)(h[i] >> (8 * j));
	return hexOf(out, 16);
}
// FNV-1a, 63 bits so that it is a plain y-- int
long long Fnv(const string &s) {
	uint64_t h = 1469598103934665603ULL;
	for (unsigned char ch : s) {
		h ^= ch;
		h *= 1099511628211ULL;
	}
	return (long long)(h >> 1);
}
long long Crc32(const string &s) {
	static const auto T = [] {
		std::array<uint32_t, 256> t;
		for (uint32_t i = 0; i < 256; i++) {
			uint32_t c = i;
			for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
			t[i] = c;
		}
		return t;
	}();
	uint32_t c = 0xFFFFFFFFu;
	for (unsigned char ch : s) c = T[(c ^ ch) & 255] ^ (c >> 8);
	return (long long)(c ^ 0xFFFFFFFFu);
}

// ------------------------------------------------------------------ Encoding
string Base64Encode(const string &s, bool url) {
	const char *A = url ? "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_" : "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	string r;
	size_t i = 0;
	for (; i + 2 < s.size(); i += 3) {
		uint32_t v = ((unsigned char)s[i] << 16) | ((unsigned char)s[i + 1] << 8) | (unsigned char)s[i + 2];
		r += A[v >> 18]; r += A[(v >> 12) & 63]; r += A[(v >> 6) & 63]; r += A[v & 63];
	}
	if (i + 1 == s.size()) {
		uint32_t v = (unsigned char)s[i] << 16;
		r += A[v >> 18]; r += A[(v >> 12) & 63];
		if (!url) r += "==";
	} else if (i + 2 == s.size()) {
		uint32_t v = ((unsigned char)s[i] << 16) | ((unsigned char)s[i + 1] << 8);
		r += A[v >> 18]; r += A[(v >> 12) & 63]; r += A[(v >> 6) & 63];
		if (!url) r += '=';
	}
	return r;
}
bool Base64Decode(const string &s, string &out) {
	out.clear();
	uint32_t acc = 0;
	int bits = 0;
	bool end = false;
	for (char ch : s) {
		int v;
		if (ch >= 'A' && ch <= 'Z') v = ch - 'A';
		else if (ch >= 'a' && ch <= 'z') v = ch - 'a' + 26;
		else if (ch >= '0' && ch <= '9') v = ch - '0' + 52;
		else if (ch == '+' || ch == '-') v = 62;
		else if (ch == '/' || ch == '_') v = 63;
		else if (ch == '\n' || ch == '\r' || ch == ' ') continue;
		else if (ch == '=') { end = true; continue; }
		else return false;
		if (end) return false; // data after the padding
		acc = (acc << 6) | (uint32_t)v;
		bits += 6;
		if (bits >= 8) {
			bits -= 8;
			out += (char)((acc >> bits) & 255);
		}
	}
	return bits != 6; // a single character left over is half a byte: the text was cut
}
string HexEncode(const string &s) { return hexOf((const unsigned char *)s.data(), s.size()); }
bool HexDecode(const string &s, string &out) {
	out.clear();
	if (s.size() % 2) return false;
	auto nib = [](char ch) { return ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : ch >= 'A' && ch <= 'F' ? ch - 'A' + 10 : -1; };
	for (size_t i = 0; i < s.size(); i += 2) {
		int a = nib(s[i]), b = nib(s[i + 1]);
		if (a < 0 || b < 0) return false;
		out += (char)(a * 16 + b);
	}
	return true;
}
string UrlEncode(const string &s) {
	string r;
	for (unsigned char ch : s) {
		if (isalnum(ch) || ch == '-' || ch == '_' || ch == '.' || ch == '~') r += (char)ch;
		else {
			static const char *H = "0123456789ABCDEF";
			r += '%'; r += H[ch >> 4]; r += H[ch & 15];
		}
	}
	return r;
}
bool UrlDecode(const string &s, string &out) {
	out.clear();
	for (size_t i = 0; i < s.size(); i++) {
		if (s[i] == '%') {
			string h;
			if (i + 2 >= s.size()) return false;
			if (!HexDecode(s.substr(i + 1, 2), h)) return false;
			out += h;
			i += 2;
		} else if (s[i] == '+') out += ' ';
		else out += s[i];
	}
	return true;
}

// ------------------------------------------------------------------ Csv
vector<vector<string>> CsvParse(const string &text, char sep, int l, int c) {
	vector<vector<string>> rows;
	vector<string> row;
	string field;
	bool inQ = false, any = false;
	for (size_t i = 0; i < text.size(); i++) {
		char ch = text[i];
		if (inQ) {
			if (ch == '"') {
				if (i + 1 < text.size() && text[i + 1] == '"') { field += '"'; i++; }
				else inQ = false;
			} else field += ch;
		} else if (ch == '"' && field.empty()) { inQ = true; any = true; }
		else if (ch == sep) { row.push_back(field); field.clear(); any = true; }
		else if (ch == '\n' || ch == '\r') {
			if (ch == '\r' && i + 1 < text.size() && text[i + 1] == '\n') i++;
			if (any || !field.empty() || !row.empty()) { row.push_back(field); rows.push_back(row); }
			row.clear(); field.clear(); any = false;
		} else { field += ch; any = true; }
	}
	if (inQ) fail("ValueError", "Csv.parse: a quoted field is not closed", l, c);
	if (any || !field.empty() || !row.empty()) { row.push_back(field); rows.push_back(row); }
	return rows;
}
string CsvField(const string &f, char sep) {
	if (f.find_first_of(string("\"\r\n") + sep) == string::npos) return f;
	string r = "\"";
	for (char ch : f) {
		if (ch == '"') r += '"';
		r += ch;
	}
	return r + "\"";
}

// ------------------------------------------------------------------ Process
// Runs a program without a shell: argv[0] is searched on PATH. out, err, exit status (a signal gives -signal). timeout <= 0: none.
string ProcessWhich(const string &name) {
	std::error_code ec;
	if (name.find('/') != string::npos || name.find('\\') != string::npos) return fs::exists(name, ec) ? name : string();
	const char *pe = std::getenv("PATH");
	if (!pe) return "";
#ifdef _WIN32
	const char sepc = ';';
	// a bare name finds the program, not an extension-less file of the same name (MSYS2 and Git put scripts like `cmd` on PATH: CreateProcess fails with error 193)
	vector<string> exts = name.find('.') != string::npos ? vector<string>{"", ".exe", ".cmd", ".bat", ".com"} : vector<string>{".exe", ".cmd", ".bat", ".com", ""};
#else
	const char sepc = ':';
	vector<string> exts = {""};
#endif
	string path = pe;
	for (auto &x : exts) { // one pass over PATH per extension: `cmd.exe` in System32 beats an extension-less `cmd` script in an earlier directory
		size_t at = 0;
		while (at <= path.size()) {
			size_t e = path.find(sepc, at);
			string dir = path.substr(at, e == string::npos ? string::npos : e - at);
			if (dir.empty()) dir = ".";
			fs::path p = fs::path(dir) / (name + x);
			if (fs::is_regular_file(p, ec)) {
#ifndef _WIN32
				if (access(p.string().c_str(), X_OK) != 0) { if (e == string::npos) break; at = e + 1; continue; }
#endif
				return p.string();
			}
			if (e == string::npos) break;
			at = e + 1;
		}
	}
	return "";
}
#ifndef _WIN32
// a pipe no other child inherits: a program started at the same moment by another thread would keep the end of this one's stream open
static int pipeCloexec(int p[2]) {
#ifdef __linux__
	return pipe2(p, O_CLOEXEC);
#else
	if (pipe(p)) return -1;
	fcntl(p[0], F_SETFD, FD_CLOEXEC);
	fcntl(p[1], F_SETFD, FD_CLOEXEC);
	return 0;
#endif
}
// a write to a closed pipe is an error, not the end of this process. A handler, not SIG_IGN: exec passes an ignored signal on, and then `yes | head -1`
// in a child reports a broken pipe instead of ending (the child sets the default itself: whoever started ymm may ignore the signal, CI runners do)
static void noSigpipe() { signal(SIGPIPE, [](int) {}); }
#endif
ProcessResult ProcessRun(const vector<string> &argv, const string &input, const string &cwd, double timeout, const vector<string> &env, int l, int c) {
	if (argv.empty()) fail("ValueError", "Process.run: the argument list is empty", l, c);
	string exe = ProcessWhich(argv[0]);
	if (exe.empty()) fail("FileNotFoundError", "Process.run: program not found: '" + argv[0] + "'", l, c);
	ProcessResult res;
	auto start = std::chrono::steady_clock::now();
	auto elapsed = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(); };
#ifdef _WIN32
	SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, 1};
	HANDLE inR, inW, outR, outW, errR, errW;
	CreatePipe(&inR, &inW, &sa, 0);
	CreatePipe(&outR, &outW, &sa, 0);
	CreatePipe(&errR, &errW, &sa, 0);
	SetHandleInformation(inW, HANDLE_FLAG_INHERIT, 0);
	SetHandleInformation(outR, HANDLE_FLAG_INHERIT, 0);
	SetHandleInformation(errR, HANDLE_FLAG_INHERIT, 0);
	string cmd;
	for (size_t i = 0; i < argv.size(); i++) {
		string a = i == 0 ? exe : argv[i];
		bool q = a.empty() || a.find_first_of(" \t\"") != string::npos;
		if (i) cmd += ' ';
		if (!q) { cmd += a; continue; }
		cmd += '"';
		size_t bs = 0;
		for (char ch : a) {
			if (ch == '\\') { bs++; continue; }
			if (ch == '"') cmd += string(bs * 2 + 1, '\\');
			else cmd += string(bs, '\\');
			bs = 0;
			cmd += ch;
		}
		cmd += string(bs * 2, '\\');
		cmd += '"';
	}
	string envBlock;
	if (!env.empty()) {
		for (char **e = environ; e && *e; e++) { envBlock += *e; envBlock += '\0'; }
		for (auto &kv : env) { envBlock += kv; envBlock += '\0'; }
		envBlock += '\0';
	}
	STARTUPINFOA si{};
	si.cb = sizeof si;
	si.dwFlags = STARTF_USESTDHANDLES;
	si.hStdInput = inR;
	si.hStdOutput = outW;
	si.hStdError = errW;
	PROCESS_INFORMATION pi{};
	BOOL ok = CreateProcessA(nullptr, &cmd[0], nullptr, nullptr, 1, 0, env.empty() ? nullptr : &envBlock[0], cwd.empty() ? nullptr : cwd.c_str(), &si, &pi);
	CloseHandle(inR); CloseHandle(outW); CloseHandle(errW);
	if (!ok) {
		CloseHandle(inW); CloseHandle(outR); CloseHandle(errR);
		fail("IOError", "Process.run: cannot start '" + argv[0] + "'", l, c);
	}
	DWORD n;
	WriteFile(inW, input.data(), (DWORD)input.size(), &n, nullptr); // shortcut: a large input to a program that does not read it can block; use a file then
	CloseHandle(inW);
	char buf[4096];
	// shortcut: stdout is drained before stderr; a program that fills the stderr pipe first can block
	while (ReadFile(outR, buf, sizeof buf, &n, nullptr) && n) res.out.append(buf, n);
	while (ReadFile(errR, buf, sizeof buf, &n, nullptr) && n) res.err.append(buf, n);
	DWORD wait = timeout > 0 ? (DWORD)std::max(0.0, (timeout - elapsed()) * 1000) : INFINITE;
	if (WaitForSingleObject(pi.hProcess, wait) == WAIT_TIMEOUT) {
		TerminateProcess(pi.hProcess, 1);
		CloseHandle(pi.hProcess); CloseHandle(pi.hThread); CloseHandle(outR); CloseHandle(errR);
		fail("TimeoutError", "Process.run: '" + argv[0] + "' did not finish in time", l, c);
	}
	DWORD code = 0;
	GetExitCodeProcess(pi.hProcess, &code);
	res.code = (int)code;
	CloseHandle(pi.hProcess); CloseHandle(pi.hThread); CloseHandle(outR); CloseHandle(errR);
	return res;
#else
	int pin[2], pout[2], perr[2], pexec[2];
	if (pipeCloexec(pin) || pipeCloexec(pout) || pipeCloexec(perr) || pipeCloexec(pexec)) fail("IOError", string("Process.run: pipe failed: ") + std::strerror(errno), l, c); // exec closes pexec: an empty read means the program started
	vector<char *> av;
	av.reserve(argv.size());
	for (size_t i = 0; i < argv.size(); i++) av.push_back(const_cast<char *>(i == 0 ? exe.c_str() : argv[i].c_str()));
	av.push_back(nullptr);
	vector<string> envStore;
	vector<char *> ev;
	bool ownEnv = !env.empty();
	if (ownEnv) {
		for (char **e = environ; e && *e; e++) {
			string kv = *e, key = kv.substr(0, kv.find('='));
			bool over = false;
			for (auto &x : env)
				if (x.compare(0, key.size() + 1, key + "=") == 0) over = true;
			if (!over) envStore.push_back(kv);
		}
		for (auto &x : env) envStore.push_back(x);
		for (auto &x : envStore) ev.push_back(const_cast<char *>(x.c_str()));
		ev.push_back(nullptr);
	}
	fflush(nullptr);
	pid_t pid = fork();
	if (pid < 0) fail("IOError", string("Process.run: fork failed: ") + std::strerror(errno), l, c);
	if (pid == 0) { // only async-signal-safe calls from here
		signal(SIGPIPE, SIG_DFL); dup2(pin[0], 0); dup2(pout[1], 1); dup2(perr[1], 2);
		for (int fd : {pin[0], pin[1], pout[0], pout[1], perr[0], perr[1], pexec[0]}) close(fd);
		if (!cwd.empty() && chdir(cwd.c_str()) != 0) { int e = errno; ssize_t w = write(pexec[1], &e, sizeof e); (void)w; _exit(127); }
		execve(av[0], av.data(), ownEnv ? ev.data() : environ);
		int e = errno;
		ssize_t w = write(pexec[1], &e, sizeof e);
		(void)w;
		_exit(127);
	}
	close(pin[0]); close(pout[1]); close(perr[1]); close(pexec[1]);
	int childErr = 0;
	ssize_t got = read(pexec[0], &childErr, sizeof childErr);
	close(pexec[0]);
	if (got == (ssize_t)sizeof childErr) {
		waitpid(pid, nullptr, 0);
		close(pin[1]); close(pout[0]); close(perr[0]);
		fail(childErr == ENOENT ? "FileNotFoundError" : "IOError", "Process.run: cannot start '" + argv[0] + "': " + std::strerror(childErr), l, c);
	}
	noSigpipe(); // a program that ends without reading its input
	fcntl(pin[1], F_SETFL, O_NONBLOCK);
	size_t wrote = 0;
	if (input.empty()) { close(pin[1]); pin[1] = -1; }
	bool timedOut = false;
	char buf[65536];
	int openOut = pout[0], openErr = perr[0];
	while (openOut >= 0 || openErr >= 0 || pin[1] >= 0) {
		struct pollfd fds[3];
		int n = 0, iIn = -1, iOut = -1, iErr = -1;
		if (pin[1] >= 0) { iIn = n; fds[n++] = {pin[1], POLLOUT, 0}; }
		if (openOut >= 0) { iOut = n; fds[n++] = {openOut, POLLIN, 0}; }
		if (openErr >= 0) { iErr = n; fds[n++] = {openErr, POLLIN, 0}; }
		int ms = -1;
		if (timeout > 0) {
			double left = timeout - elapsed();
			if (left <= 0) { timedOut = true; break; }
			ms = (int)std::min(left * 1000 + 1, 1e9);
		}
		int r = poll(fds, (nfds_t)n, ms);
		if (r < 0 && errno == EINTR) continue;
		if (r < 0) break;
		if (iIn >= 0 && (fds[iIn].revents & (POLLOUT | POLLERR | POLLHUP))) {
			ssize_t w = write(pin[1], input.data() + wrote, input.size() - wrote);
			if (w > 0) wrote += (size_t)w;
			if (w < 0 && errno != EAGAIN && errno != EINTR) wrote = input.size();
			if (wrote >= input.size()) { close(pin[1]); pin[1] = -1; }
		}
		if (iOut >= 0 && (fds[iOut].revents & (POLLIN | POLLHUP | POLLERR))) {
			ssize_t k = read(openOut, buf, sizeof buf);
			if (k > 0) res.out.append(buf, (size_t)k);
			else if (k == 0 || errno != EINTR) { close(openOut); openOut = -1; }
		}
		if (iErr >= 0 && (fds[iErr].revents & (POLLIN | POLLHUP | POLLERR))) {
			ssize_t k = read(openErr, buf, sizeof buf);
			if (k > 0) res.err.append(buf, (size_t)k);
			else if (k == 0 || errno != EINTR) { close(openErr); openErr = -1; }
		}
	}
	if (pin[1] >= 0) close(pin[1]);
	if (openOut >= 0) close(openOut);
	if (openErr >= 0) close(openErr);
	int st = 0;
	while (!timedOut && timeout > 0) { // a program can close its output and run on
		pid_t r = waitpid(pid, &st, WNOHANG);
		if (r == pid || (r < 0 && errno != EINTR)) break;
		if (elapsed() >= timeout) timedOut = true;
		else usleep(1000);
	}
	if (timedOut) {
		kill(pid, SIGKILL);
		waitpid(pid, nullptr, 0);
		fail("TimeoutError", "Process.run: '" + argv[0] + "' did not finish in " + std::to_string(timeout) + " s", l, c);
	}
	if (timeout <= 0) while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
	concTurnDue();
	res.code = WIFEXITED(st) ? WEXITSTATUS(st) : WIFSIGNALED(st) ? -WTERMSIG(st) : -1;
	return res;
#endif
}
} // namespace ylt


// ------------------------------------------------------------------ spawned processes (Process.spawn ... Process.free)
// A table of children, each with its three pipes. Output is pumped into per-child buffers whenever the program looks at the child
// (poll, wait, read), so a child that writes a lot never blocks on a full pipe while the program waits for it. POSIX: fork / exec / poll(2).
// Windows (D188, written without a Windows machine: untested until CI): CreateProcess + anonymous pipes, PeekNamedPipe to read without blocking.
namespace {
struct Child {
	long long pid = 0;
	int fin = -1, fout = -1, ferr = -1;
	string outBuf, errBuf;
	bool exited = false;
	int status = 0;
#ifdef _WIN32
	// fin / fout / ferr are 1 while the pipe is open and -1 once closed (so the code shared with POSIX tests `>= 0`); the handles are below
	HANDLE hProc = nullptr, hIn = nullptr, hOut = nullptr, hErr = nullptr;
#endif
};
std::mutex childLock;
std::map<long long, Child> children;
long long nextChild = 1;
#ifndef _WIN32
// moves what is readable now (waiting at most `ms` for it) from the child's pipes into its buffers
void pumpChild(Child &ch, int ms) {
	struct pollfd fds[2];
	int n = 0, iOut = -1, iErr = -1;
	if (ch.fout >= 0) { iOut = n; fds[n++] = {ch.fout, POLLIN, 0}; }
	if (ch.ferr >= 0) { iErr = n; fds[n++] = {ch.ferr, POLLIN, 0}; }
	if (n == 0) { if (ms > 0) usleep((useconds_t)ms * 1000); return; }
	int r = poll(fds, (nfds_t)n, ms);
	if (r <= 0) return;
	char buf[65536];
	auto drain = [&](int idx, int &fd, string &into) {
		if (idx < 0 || !(fds[idx].revents & (POLLIN | POLLHUP | POLLERR))) return;
		ssize_t k = read(fd, buf, sizeof buf); // NOLINT(clang-analyzer-unix.BlockInCriticalSection): poll() has said that it does not block
		if (k > 0) into.append(buf, (size_t)k);
		else if (k == 0 || errno != EINTR) { close(fd); fd = -1; }
	};
	drain(iOut, ch.fout, ch.outBuf);
	drain(iErr, ch.ferr, ch.errBuf);
}
bool reapChild(Child &ch, bool block) {
	if (ch.exited) return true;
	int st = 0;
	pid_t r = waitpid((pid_t)ch.pid, &st, block ? 0 : WNOHANG);
	if (r == 0) return false;
	ch.exited = true;
	if (r < 0) ch.status = 0;
	else ch.status = WIFEXITED(st) ? WEXITSTATUS(st) : (WIFSIGNALED(st) ? -WTERMSIG(st) : 0);
	return true;
}
#else
// moves what is readable now (waiting at most `ms` for it) from the child's pipes into its buffers
void pumpChild(Child &ch, int ms) {
	if (ch.fout < 0 && ch.ferr < 0) { if (ms > 0) Sleep((DWORD)ms); return; }
	auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
	char buf[65536];
	while (true) {
		bool got = false;
		auto drain = [&](int &flag, HANDLE &h, string &into) {
			if (flag < 0) return;
			DWORD avail = 0, k = 0;
			if (!PeekNamedPipe(h, nullptr, 0, nullptr, &avail, nullptr)) { CloseHandle(h); h = nullptr; flag = -1; return; } // the child closed its end
			if (avail == 0) return;
			if (ReadFile(h, buf, avail < sizeof buf ? avail : (DWORD)sizeof buf, &k, nullptr) && k > 0) { into.append(buf, k); got = true; }
			else { CloseHandle(h); h = nullptr; flag = -1; }
		};
		drain(ch.fout, ch.hOut, ch.outBuf);
		drain(ch.ferr, ch.hErr, ch.errBuf);
		if (got || ms <= 0 || (ch.fout < 0 && ch.ferr < 0) || std::chrono::steady_clock::now() >= deadline) return;
		Sleep(2);
	}
}
bool reapChild(Child &ch, bool block) {
	if (ch.exited) return true;
	if (WaitForSingleObject(ch.hProc, block ? INFINITE : 0) != WAIT_OBJECT_0) return false;
	DWORD code = 0;
	GetExitCodeProcess(ch.hProc, &code);
	ch.exited = true;
	ch.status = (int)code;
	return true;
}
// the command line of CreateProcess: every argument quoted by the rules of CommandLineToArgvW
string winCommandLine(const string &exe, const vector<string> &argv) {
	string cmd;
	for (size_t i = 0; i < argv.size(); i++) {
		string a = i == 0 ? exe : argv[i];
		bool q = a.empty() || a.find_first_of(" \t\"") != string::npos;
		if (i) cmd += ' ';
		if (!q) { cmd += a; continue; }
		cmd += '"';
		size_t bs = 0;
		for (char ch : a) {
			if (ch == '\\') { bs++; continue; }
			if (ch == '"') cmd += string(bs * 2 + 1, '\\');
			else cmd += string(bs, '\\');
			bs = 0;
			cmd += ch;
		}
		cmd += string(bs * 2, '\\');
		cmd += '"';
	}
	return cmd;
}
// the environment block: the inherited variables (those not overridden, names compared without case) then the new ones
string winEnvBlock(const vector<string> &env) {
	string block;
	for (char **e = environ; e && *e; e++) {
		string kv = *e, key = kv.substr(0, kv.find('='));
		bool over = false;
		for (auto &x : env) {
			string k2 = x.substr(0, x.find('='));
			if (k2.size() == key.size() && _strnicmp(k2.c_str(), key.c_str(), key.size()) == 0) over = true;
		}
		if (!over) { block += kv; block += '\0'; }
	}
	for (auto &x : env) { block += x; block += '\0'; }
	block += '\0';
	return block;
}
#endif
Child &childOf(const Value &h, const char *what, int l, int c) {
	auto it = children.find(h.asInt());
	if (it == children.end()) ylt::fail("ValueError", string(what) + ": not an open process handle (already freed?)", l, c);
	return it->second;
}
} // namespace

// ------------------------------------------------------------------ the modules
namespace {
using ylt::fail;
vector<string> strsOf(const Value &v, const char *what, int l, int c) {
	if (v.type != ValueType::LIST) throw TypeError(string(what) + " needs a list of strings", l, c);
	vector<string> r;
	for (auto &e : static_cast<ListObject *>(v.ref.get())->elements) {
		if (e.type != ValueType::STRING) throw TypeError(string(what) + " needs a list of strings", l, c);
		r.push_back(e.asString());
	}
	return r;
}
Value strList(const vector<string> &v) {
	vector<Value> r;
	r.reserve(v.size());
	for (auto &s : v) r.push_back(Value::String(s));
	return Value::List(r);
}
const vector<Value> &elemsOf(const Value &v, const char *what, int l, int c) {
	if (v.type != ValueType::LIST) throw TypeError(string(what) + " needs a list", l, c);
	return static_cast<ListObject *>(v.ref.get())->elements;
}
bool lessV(const Value &a, const Value &b, int l, int c) {
	auto num = [](const Value &v) { return v.type == ValueType::INT || v.type == ValueType::FLOAT || v.type == ValueType::BIGINT || v.type == ValueType::FIXED; };
	if (num(a) && num(b)) return EvaluateConstBinary(TokenType::LT, a, b).bVal; // whole numbers exactly, also above 2**53
	if (a.type == ValueType::STRING && b.type == ValueType::STRING) return a.asString() < b.asString();
	throw TypeError("Collections.bisect needs a list of numbers or of strings", l, c);
}
} // namespace

void Interpreter::registerStdlib2Modules() {
	using Def = std::function<void(const string &, NativeFunc, const char *)>;
	auto mod = [this](const string &name, std::function<void(const Def &)> body) {
		modules[name] = [name, body](std::shared_ptr<Env> env, const vector<string> &symbols) {
			auto ns = std::make_shared<ClassObject>(name);
			ns->mro.push_back(ns.get());
			Def define = [&](const string &fn, NativeFunc f, const char *spec) {
				if (spec) f = guardNative(name + "." + fn, spec, f);
				ns->staticFields[fn] = Value::Native(f);
				if (symbols.size() == 1 && symbols[0] == "*") {
					env->set(fn, Value::Native(f), true);
					return;
				}
				for (const auto &s : symbols)
					if (s == fn) {
						env->set(fn, Value::Native(f), true);
						break;
					}
			};
			body(define);
			Value modVal;
			modVal.type = ValueType::CLASS;
			modVal.ref = ns;
			if (symbols.empty()) env->set(name, modVal, true, true);
		};
	};

#if YLANG_WITH_PROCESS
	mod("Process", [](const Def &define) {
		// Process.run(args, input = "", cwd = "", timeout = 0, env = []) -> (out, err, status): a program without a shell, args[0] searched on PATH
		define("run", [](const vector<Value> &a, int l, int c) {
			auto argv = strsOf(a[0], "Process.run", l, c);
			vector<string> env;
			if (a.size() > 4) env = strsOf(a[4], "Process.run env", l, c);
			auto r = ylt::ProcessRun(argv, a.size() > 1 ? a[1].asString() : "", a.size() > 2 ? a[2].asString() : "", a.size() > 3 ? a[3].asFloat() : 0, env, l, c);
			return Value::Tuple({Value::String(r.out), Value::String(r.err), Value::Int(r.code)});
		}, "args:a, ?input:s, ?cwd:s, ?timeout:n, ?env:a");
		define("which", [](const vector<Value> &a, int, int) {
			string p = ylt::ProcessWhich(a[0].asString());
			return p.empty() ? Value::None() : Value::String(p);
		}, "name:s");

		// ---- handles: spawn, poll / wait / kill, the three streams, free. A handle is an int; the strict class Process.Child wraps it.
		define("spawn", [](const vector<Value> &a, int l, int c) {
			auto argv = strsOf(a[0], "Process.spawn", l, c);
			string cwd = a.size() > 1 ? a[1].asString() : "";
			vector<string> env;
			if (a.size() > 2) env = strsOf(a[2], "Process.spawn env", l, c);
			if (argv.empty()) fail("ValueError", "Process.spawn: the argument list is empty", l, c);
			string exe = ylt::ProcessWhich(argv[0]);
			if (exe.empty()) fail("FileNotFoundError", "Process.spawn: program not found: '" + argv[0] + "'", l, c);
#ifdef _WIN32
			SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, 1};
			HANDLE inR = nullptr, inW = nullptr, outR = nullptr, outW = nullptr, errR = nullptr, errW = nullptr;
			auto closeAll = [&] { for (HANDLE h : {inR, inW, outR, outW, errR, errW}) if (h) CloseHandle(h); };
			if (!CreatePipe(&inR, &inW, &sa, 65536) || !CreatePipe(&outR, &outW, &sa, 65536) || !CreatePipe(&errR, &errW, &sa, 65536)) {
				closeAll();
				fail("IOError", "Process.spawn: pipe failed", l, c);
			}
			SetHandleInformation(inW, HANDLE_FLAG_INHERIT, 0); // the parent's ends are not inherited
			SetHandleInformation(outR, HANDLE_FLAG_INHERIT, 0);
			SetHandleInformation(errR, HANDLE_FLAG_INHERIT, 0);
			string cmd = winCommandLine(exe, argv);
			string envBlock = env.empty() ? string() : winEnvBlock(env);
			STARTUPINFOA si{};
			si.cb = sizeof si;
			si.dwFlags = STARTF_USESTDHANDLES;
			si.hStdInput = inR;
			si.hStdOutput = outW;
			si.hStdError = errW;
			PROCESS_INFORMATION pi{};
			BOOL ok = CreateProcessA(nullptr, &cmd[0], nullptr, nullptr, 1, 0, env.empty() ? nullptr : &envBlock[0], cwd.empty() ? nullptr : cwd.c_str(), &si, &pi);
			CloseHandle(inR); CloseHandle(outW); CloseHandle(errW);
			if (!ok) {
				CloseHandle(inW); CloseHandle(outR); CloseHandle(errR);
				fail("IOError", "Process.spawn: cannot start '" + argv[0] + "' (" + exe + ", error " + std::to_string((unsigned long)GetLastError()) + ")", l, c);
			}
			CloseHandle(pi.hThread);
			Child ch;
			ch.pid = pi.dwProcessId;
			ch.hProc = pi.hProcess; ch.hIn = inW; ch.hOut = outR; ch.hErr = errR;
			ch.fin = ch.fout = ch.ferr = 1;
			std::lock_guard<std::mutex> g(childLock);
			long long id = nextChild++;
			children[id] = std::move(ch);
			return Value::Int(id);
#else
			int pin[2], pout[2], perr[2], pexec[2];
			if (ylt::pipeCloexec(pin) || ylt::pipeCloexec(pout) || ylt::pipeCloexec(perr) || ylt::pipeCloexec(pexec)) fail("IOError", string("Process.spawn: pipe failed: ") + std::strerror(errno), l, c);
			vector<char *> av;
			av.reserve(argv.size());
			for (size_t i = 0; i < argv.size(); i++) av.push_back(const_cast<char *>(i == 0 ? exe.c_str() : argv[i].c_str()));
			av.push_back(nullptr);
			vector<string> envStore;
			vector<char *> ev;
			bool ownEnv = !env.empty();
			if (ownEnv) {
				for (char **e = environ; e && *e; e++) {
					string kv = *e, key = kv.substr(0, kv.find('='));
					bool over = false;
					for (auto &x : env)
						if (x.compare(0, key.size() + 1, key + "=") == 0) over = true;
					if (!over) envStore.push_back(kv);
				}
				for (auto &x : env) envStore.push_back(x);
				for (auto &x : envStore) ev.push_back(const_cast<char *>(x.c_str()));
				ev.push_back(nullptr);
			}
			fflush(nullptr);
			pid_t pid = fork();
			if (pid < 0) fail("IOError", string("Process.spawn: fork failed: ") + std::strerror(errno), l, c);
			if (pid == 0) {
				signal(SIGPIPE, SIG_DFL); dup2(pin[0], 0); dup2(pout[1], 1); dup2(perr[1], 2);
				for (int fd : {pin[0], pin[1], pout[0], pout[1], perr[0], perr[1], pexec[0]}) close(fd);
				if (!cwd.empty() && chdir(cwd.c_str()) != 0) { int e = errno; ssize_t w = write(pexec[1], &e, sizeof e); (void)w; _exit(127); }
				execve(av[0], av.data(), ownEnv ? ev.data() : environ);
				int e = errno;
				ssize_t w = write(pexec[1], &e, sizeof e);
				(void)w;
				_exit(127);
			}
			close(pin[0]); close(pout[1]); close(perr[1]); close(pexec[1]);
			int childErr = 0;
			ssize_t got = read(pexec[0], &childErr, sizeof childErr);
			close(pexec[0]);
			if (got == (ssize_t)sizeof childErr) {
				waitpid(pid, nullptr, 0);
				close(pin[1]); close(pout[0]); close(perr[0]);
				fail(childErr == ENOENT ? "FileNotFoundError" : "IOError", "Process.spawn: cannot start '" + argv[0] + "': " + std::strerror(childErr), l, c);
			}
			ylt::noSigpipe();
			fcntl(pin[1], F_SETFL, O_NONBLOCK); // Process.write must not block in write(2) while the child waits for its output to be read
			Child ch;
			ch.pid = pid; ch.fin = pin[1]; ch.fout = pout[0]; ch.ferr = perr[0];
			std::lock_guard<std::mutex> g(childLock);
			long long id = nextChild++;
			children[id] = std::move(ch);
			return Value::Int(id);
#endif
		}, "args:a, ?cwd:s, ?env:a");
		define("pid", [](const vector<Value> &a, int l, int c) {
			std::lock_guard<std::mutex> g(childLock);
			return Value::Int(childOf(a[0], "Process.pid", l, c).pid);
		}, "handle:i");
		// the exit status when the child has ended, None while it runs
		define("poll", [](const vector<Value> &a, int l, int c) {
			std::lock_guard<std::mutex> g(childLock);
			Child &ch = childOf(a[0], "Process.poll", l, c);
			pumpChild(ch, 0);
			if (!reapChild(ch, false)) return Value::None();
			return Value::Int(ch.status);
		}, "handle:i");
		// waits for the end (timeout > 0: TimeoutError after that many seconds, the child keeps running); the status as poll
		define("wait", [](const vector<Value> &a, int l, int c) {
			double timeout = a.size() > 1 ? a[1].asFloat() : 0.0;
			auto start = std::chrono::steady_clock::now();
			while (true) {
				{
					std::lock_guard<std::mutex> g(childLock);
					Child &ch = childOf(a[0], "Process.wait", l, c);
					pumpChild(ch, 20);
					if (reapChild(ch, false)) {
						concTurnDue();
						for (int k = 0; k < 4 && (ch.fout >= 0 || ch.ferr >= 0); k++) pumpChild(ch, 5); // what the child wrote last
						return Value::Int(ch.status);
					}
				}
				if (timeout > 0 && std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() >= timeout)
					fail("TimeoutError", "Process.wait: the process did not end in time", l, c);
			}
		}, "handle:i, ?timeout:n");
		define("kill", [](const vector<Value> &a, int l, int c) {
			std::lock_guard<std::mutex> g(childLock);
			Child &ch = childOf(a[0], "Process.kill", l, c);
#ifdef _WIN32
			if (!reapChild(ch, false)) TerminateProcess(ch.hProc, 1); // no signals on Windows: the signal number is ignored, the exit status is 1
#else
			const long long sig = a.size() > 1 ? a[1].asInt() : SIGTERM;
			if (sig != (int)sig) throw ValueError("Process.kill() got a signal number that does not exist: " + std::to_string(sig), l, c);
			if (!reapChild(ch, false)) ::kill((pid_t)ch.pid, (int)sig);
#endif
			return Value::None();
		}, "handle:i, ?signal:i");
		define("write", [](const vector<Value> &a, int l, int c) {
			std::lock_guard<std::mutex> g(childLock);
			Child &ch = childOf(a[0], "Process.write", l, c);
			if (ch.fin < 0) fail("IOError", "Process.write: the input of this process is closed", l, c);
			string text = a[1].asString();
			size_t at = 0;
#ifdef _WIN32
			// shortcut: WriteFile blocks while the child does not read and its 64 KB input pipe is full; chunks of 4 KB with the output pumped in between
			while (at < text.size()) {
				DWORD w = 0, want = (DWORD)std::min<size_t>(4096, text.size() - at);
				if (!WriteFile(ch.hIn, text.data() + at, want, &w, nullptr)) fail("IOError", "Process.write: the process does not take input any more", l, c);
				at += w;
				pumpChild(ch, 0);
			}
#else
			while (at < text.size()) {
				ssize_t w = write(ch.fin, text.data() + at, text.size() - at);
				if (w < 0 && errno == EINTR) continue;
				if (w < 0 && errno == EAGAIN) { // its input is full: wait until it reads, and keep its output flowing so that it can
					struct pollfd in{ch.fin, POLLOUT, 0};
					poll(&in, 1, 2);
					pumpChild(ch, 0);
					continue;
				}
				if (w < 0) fail("IOError", string("Process.write: ") + std::strerror(errno), l, c);
				at += (size_t)w;
			}
#endif
			return Value::None();
		}, "handle:i, text:s");
		define("close_stdin", [](const vector<Value> &a, int l, int c) {
			std::lock_guard<std::mutex> g(childLock);
			Child &ch = childOf(a[0], "Process.close_stdin", l, c);
#ifdef _WIN32
			if (ch.fin >= 0) { CloseHandle(ch.hIn); ch.hIn = nullptr; ch.fin = -1; }
#else
			if (ch.fin >= 0) { close(ch.fin); ch.fin = -1; }
#endif
			return Value::None();
		}, "handle:i");
		// the output the child has written since the last read: stdout (stream 1) or stderr (2); block: wait for some output or the end of the stream
		define("read", [](const vector<Value> &a, int l, int c) {
			long long which = a[1].asInt();
			bool block = a.size() > 2 && a[2].asBool();
			if (which != 1 && which != 2) fail("ValueError", "Process.read: the stream is 1 (stdout) or 2 (stderr)", l, c);
			while (true) {
				std::lock_guard<std::mutex> g(childLock);
				Child &ch = childOf(a[0], "Process.read", l, c);
				string &buf = which == 1 ? ch.outBuf : ch.errBuf;
				int &fd = which == 1 ? ch.fout : ch.ferr;
				if (buf.empty() && fd >= 0) pumpChild(ch, block ? 20 : 0);
				if (!buf.empty() || !block || fd < 0) {
					string r;
					r.swap(buf);
					return Value::String(r);
				}
			}
		}, "handle:i, stream:i, ?block:b");
		// true while the stream may still produce output
		define("stream_open", [](const vector<Value> &a, int l, int c) {
			std::lock_guard<std::mutex> g(childLock);
			Child &ch = childOf(a[0], "Process.stream_open", l, c);
			long long which = a[1].asInt();
			return Value::Bool(which == 1 ? (ch.fout >= 0 || !ch.outBuf.empty()) : (ch.ferr >= 0 || !ch.errBuf.empty()));
		}, "handle:i, stream:i");
		define("free", [](const vector<Value> &a, int, int) {
			const double grace = a.size() > 1 ? a[1].asFloat() : 0.5; // seconds between SIGTERM and SIGKILL (0: kill at once)
			std::lock_guard<std::mutex> g(childLock);
			auto it = children.find(a[0].asInt());
			if (it != children.end()) {
				Child &ch = it->second;
#ifdef _WIN32
				for (HANDLE *h : {&ch.hIn, &ch.hOut, &ch.hErr})
					if (*h) { CloseHandle(*h); *h = nullptr; }
				ch.fin = ch.fout = ch.ferr = -1;
				// D192: a child that still runs gets `grace` seconds (Windows has no TERM: the pipes are closed, so a child that reads stdin ends), then it is terminated and reaped
				for (auto until = std::chrono::steady_clock::now() + std::chrono::duration<double>(grace); !reapChild(ch, false) && std::chrono::steady_clock::now() < until;) std::this_thread::sleep_for(std::chrono::milliseconds(5));
				if (!reapChild(ch, false)) { TerminateProcess(ch.hProc, 1); reapChild(ch, true); }
				CloseHandle(ch.hProc);
#else
				for (int *fd : {&ch.fin, &ch.fout, &ch.ferr})
					if (*fd >= 0) { close(*fd); *fd = -1; }
				// D188/D192: a child that still runs gets SIGTERM and `grace` seconds to end, then SIGKILL; it is always reaped (no orphan, close always returns)
				if (!reapChild(ch, false) && grace > 0) {
					::kill((pid_t)ch.pid, SIGTERM);
					for (auto until = std::chrono::steady_clock::now() + std::chrono::duration<double>(grace); !reapChild(ch, false) && std::chrono::steady_clock::now() < until;) std::this_thread::sleep_for(std::chrono::milliseconds(2));
				}
				if (!reapChild(ch, false)) { ::kill((pid_t)ch.pid, SIGKILL); reapChild(ch, true); }
#endif
				children.erase(it);
			}
			return Value::None();
		}, "handle:i, ?grace:n");
	});
#endif
#if YLANG_WITH_HASH
	static const auto hashText = [](const Value &v) { return v.type == ValueType::BYTES ? string(bytesOf(v).begin(), bytesOf(v).end()) : v.asString(); }; // a text, or the bytes themselves
	mod("Hash", [](const Def &define) {
		define("sha256", [](const vector<Value> &a, int, int) { return Value::String(ylt::Sha256(hashText(a[0]))); }, "text:y");
		define("sha1", [](const vector<Value> &a, int, int) { return Value::String(ylt::Sha1(hashText(a[0]))); }, "text:y");
		define("md5", [](const vector<Value> &a, int, int) { return Value::String(ylt::Md5(hashText(a[0]))); }, "text:y");
		define("fast", [](const vector<Value> &a, int, int) { return Value::Int(ylt::Fnv(hashText(a[0]))); }, "text:y");
		define("crc32", [](const vector<Value> &a, int, int) { return Value::Int(ylt::Crc32(hashText(a[0]))); }, "text:y");
		auto fileHash = [](const char *fn, string (*h)(const string &)) {
			return [fn, h](const vector<Value> &a, int l, int c) {
				const string path = a[0].asString();
				string digest;
				concOffload([&] {
					std::ifstream in(path, std::ios::binary);
					if (!in) throw FileNotFoundError(string("Hash.") + fn + ": cannot open '" + path + "'", l, c);
					std::ostringstream ss;
					ss << in.rdbuf();
					digest = h(ss.str());
				}, l, c);
				return Value::String(digest);
			};
		};
		define("sha256_file", fileHash("sha256_file", ylt::Sha256), "path:s");
		define("md5_file", fileHash("md5_file", ylt::Md5), "path:s");
	});
	mod("Encoding", [](const Def &define) {
		define("base64_encode", [](const vector<Value> &a, int, int) { return Value::String(ylt::Base64Encode(a[0].asString(), a.size() > 1 && a[1].asBool())); }, "text:s, ?url_safe:b");
		define("base64_decode", [](const vector<Value> &a, int l, int c) {
			string out;
			if (!ylt::Base64Decode(a[0].asString(), out)) throw ValueError("Encoding.base64_decode: not valid base64", l, c);
			return Value::String(out);
		}, "text:s");
		define("hex_encode", [](const vector<Value> &a, int, int) { return Value::String(ylt::HexEncode(a[0].asString())); }, "text:s");
		define("hex_decode", [](const vector<Value> &a, int l, int c) {
			string out;
			if (!ylt::HexDecode(a[0].asString(), out)) throw ValueError("Encoding.hex_decode: not valid hex text", l, c);
			return Value::String(out);
		}, "text:s");
		define("url_encode", [](const vector<Value> &a, int, int) { return Value::String(ylt::UrlEncode(a[0].asString())); }, "text:s");
		define("url_decode", [](const vector<Value> &a, int l, int c) {
			string out;
			if (!ylt::UrlDecode(a[0].asString(), out)) throw ValueError("Encoding.url_decode: bad % escape", l, c);
			return Value::String(out);
		}, "text:s");
	});
#endif
	mod("Csv", [](const Def &define) {
		define("parse", [](const vector<Value> &a, int l, int c) {
			string sep = a.size() > 1 ? a[1].asString() : ",";
			if (sep.size() != 1) throw ValueError("Csv.parse: the separator must be one character", l, c);
			vector<Value> rows;
			for (auto &r : ylt::CsvParse(a[0].asString(), sep[0], l, c)) rows.push_back(strList(r));
			return Value::List(rows);
		}, "text:s, ?separator:s");
		define("stringify", [](const vector<Value> &a, int l, int c) {
			string sep = a.size() > 1 ? a[1].asString() : ",";
			if (sep.size() != 1) throw ValueError("Csv.stringify: the separator must be one character", l, c);
			string out;
			for (auto &row : elemsOf(a[0], "Csv.stringify", l, c)) {
				auto f = strsOf(row, "Csv.stringify", l, c);
				if (f.size() == 1 && f[0].empty()) out += "\"\""; // an empty line is no row at all when it is read back
				for (size_t i = 0; i < f.size(); i++) out += (i ? sep : "") + ylt::CsvField(f[i], sep[0]);
				out += '\n';
			}
			return Value::String(out);
		}, "rows:a, ?separator:s");
	});
	mod("Itertools", [](const Def &define) {
		define("chain", [](const vector<Value> &a, int l, int c) {
			vector<Value> r;
			for (auto &sub : elemsOf(a[0], "Itertools.chain", l, c))
				for (auto &e : elemsOf(sub, "Itertools.chain", l, c)) r.push_back(e);
			return Value::List(r);
		}, "lists:a");
		define("product", [](const vector<Value> &a, int l, int c) {
			vector<Value> r;
			for (auto &x : elemsOf(a[0], "Itertools.product", l, c))
				for (auto &y : elemsOf(a[1], "Itertools.product", l, c)) r.push_back(Value::Tuple({x, y}));
			return Value::List(r);
		}, "a:a, b:a");
		define("zip_longest", [](const vector<Value> &a, int l, int c) {
			auto &x = elemsOf(a[0], "Itertools.zip_longest", l, c);
			auto &y = elemsOf(a[1], "Itertools.zip_longest", l, c);
			vector<Value> r;
			for (size_t i = 0; i < std::max(x.size(), y.size()); i++) r.push_back(Value::Tuple({i < x.size() ? x[i] : a[2], i < y.size() ? y[i] : a[2]}));
			return Value::List(r);
		}, "a:a, b:a, fill:a");
		define("combinations", [](const vector<Value> &a, int l, int c) {
			auto &v = elemsOf(a[0], "Itertools.combinations", l, c);
			long long k = a[1].asInt();
			vector<Value> r;
			if (k < 0 || k > (long long)v.size()) return Value::List(r);
			vector<size_t> idx((size_t)k);
			for (size_t i = 0; i < idx.size(); i++) idx[i] = i;
			while (true) {
				vector<Value> one;
				one.reserve(idx.size());
				for (size_t i : idx) one.push_back(v[i]);
				r.push_back(Value::List(one));
				if (r.size() > 5000000) throw RuntimeError("Itertools.combinations: more than 5 million results", l, c);
				long long i = k - 1;
				while (i >= 0 && idx[(size_t)i] == v.size() - (size_t)k + (size_t)i) i--;
				if (i < 0) break;
				idx[(size_t)i]++;
				for (size_t j = (size_t)i + 1; j < idx.size(); j++) idx[j] = idx[j - 1] + 1;
			}
			return Value::List(r);
		}, "items:a, k:i");
		define("permutations", [](const vector<Value> &a, int l, int c) {
			auto &v = elemsOf(a[0], "Itertools.permutations", l, c);
			size_t k = a.size() > 1 ? (size_t)std::max(0LL, a[1].asInt()) : v.size();
			vector<Value> r;
			if (k > v.size()) return Value::List(r);
			vector<size_t> cur;
			vector<bool> used(v.size(), false);
			std::function<void()> rec = [&] {
				if (cur.size() == k) {
					vector<Value> one;
					one.reserve(cur.size());
					for (size_t i : cur) one.push_back(v[i]);
					r.push_back(Value::List(one));
					if (r.size() > 5000000) throw RuntimeError("Itertools.permutations: more than 5 million results", l, c);
					return;
				}
				for (size_t i = 0; i < v.size(); i++) {
					if (used[i]) continue;
					used[i] = true;
					cur.push_back(i);
					rec();
					cur.pop_back();
					used[i] = false;
				}
			};
			rec();
			return Value::List(r);
		}, "items:a, ?k:i");
		define("windows", [](const vector<Value> &a, int l, int c) {
			auto &v = elemsOf(a[0], "Itertools.windows", l, c);
			long long n = a[1].asInt();
			if (n < 1) throw ValueError("Itertools.windows: the size must be at least 1", l, c);
			vector<Value> r;
			for (size_t i = 0; i + (size_t)n <= v.size(); i++) r.push_back(Value::List(vector<Value>(v.begin() + (long)i, v.begin() + (long)i + n)));
			return Value::List(r);
		}, "items:a, n:i");
		define("group_runs", [](const vector<Value> &a, int l, int c) { // consecutive equal elements together, like Python's groupby on sorted data
			auto &v = elemsOf(a[0], "Itertools.group_runs", l, c);
			vector<Value> r, cur;
			ValueEqual eq;
			for (auto &e : v) {
				if (!cur.empty() && !eq(cur.back(), e)) {
					r.push_back(Value::List(cur));
					cur.clear();
				}
				cur.push_back(e);
			}
			if (!cur.empty()) r.push_back(Value::List(cur));
			return Value::List(r);
		}, "items:a");
	});
	mod("Collections", [](const Def &define) {
		define("counter", [](const vector<Value> &a, int l, int c) { // each distinct element and how often it occurs, in first-seen order
			ValueMap m;
			for (auto &e : elemsOf(a[0], "Collections.counter", l, c)) {
				auto it = m.find(e);
				if (it == m.end()) m[e] = Value::Int(1);
				else it->second = Value::Int(it->second.asInt() + 1);
			}
			return Value::Dict(m);
		}, "items:a");
		define("most_common", [](const vector<Value> &a, int l, int c) { // (element, count) pairs, the most frequent first (ties keep first-seen order)
			if (a[0].type != ValueType::DICT) throw TypeError("Collections.most_common needs a dict of counts", l, c);
			vector<std::pair<Value, long long>> v;
			for (auto &kv : static_cast<DictObject *>(a[0].ref.get())->items) v.push_back({kv.first, kv.second.asInt()});
			std::stable_sort(v.begin(), v.end(), [](const auto &x, const auto &y) { return x.second > y.second; });
			if (a.size() > 1 && a[1].asInt() >= 0 && (size_t)a[1].asInt() < v.size()) v.resize((size_t)a[1].asInt());
			vector<Value> r;
			r.reserve(v.size());
			for (auto &p : v) r.push_back(Value::Tuple({p.first, Value::Int(p.second)}));
			return Value::List(r);
		}, "counts:a, ?n:i");
		auto bisect = [](bool right) {
			return [right](const vector<Value> &a, int l, int c) {
				auto &v = elemsOf(a[0], "Collections.bisect", l, c);
				size_t lo = 0, hi = v.size();
				while (lo < hi) {
					size_t mid = (lo + hi) / 2;
					if (right ? !lessV(a[1], v[mid], l, c) : lessV(v[mid], a[1], l, c)) lo = mid + 1;
					else hi = mid;
				}
				return Value::Int((long long)lo);
			};
		};
		define("bisect_left", bisect(false), "items:a, value:a");
		define("bisect_right", bisect(true), "items:a, value:a");
	});
}
