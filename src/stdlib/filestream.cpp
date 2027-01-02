// FileStream: open / safe_open with variadic flag enums, the Path object, and the methods of a file handle.
// Prototype design: docs/filestream-proto.md
//  * Flags are plain ints. Every member of Mode, Direction and PathOption is its own bit (all >= 1 << 8), so a
//    combination written with `||` can be taken apart again, and no small int (0, -1, 1...) is ever mistaken for one.
//  * Path is a class with native methods (like Serial): an InstanceObject holding the text in the field "p".
//  * The handle is still the VM's FileObject; its new methods live in extFileTable (methods_ext.hpp), the old ones
//    (read, read_lines, write, clear, close, is_open) stay in methods.cpp.
#include "ylang/vm.hpp"
#include "objects.hpp"
#include "types.hpp"
#include "../methods_ext.hpp"
#include "ylang/stdlib_args.hpp"
#include "ylang/lib_typed.hpp"
#include "ylang/conc.hpp"
#include <cerrno>
#include <fcntl.h>
#include <cmath>
#include <chrono>
#include <cstring>
#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif

// error_runtime.cpp

namespace {
namespace fs = std::filesystem;

// file clock minus system clock, read once: two now() calls per conversion gave a different offset (microsecond noise) every time
static std::chrono::nanoseconds fileClockOffset_() {
	auto f = fs::file_time_type::clock::now();
	auto s = std::chrono::system_clock::now();
	return std::chrono::duration_cast<std::chrono::nanoseconds>(f.time_since_epoch() - s.time_since_epoch());
}
static std::chrono::nanoseconds fileClockOffset() {
	static const std::chrono::nanoseconds off = fileClockOffset_();
	return off;
}

enum : long long {
	F_TEXT = 1LL << 8,
	F_BINARY = 1LL << 9,
	F_READ = 1LL << 10,
	F_WRITE = 1LL << 11,
	F_APPEND = 1LL << 12,
	F_CREATE = 1LL << 13,
	F_TRUNCATE = 1LL << 14,
	F_EXCLUSIVE = 1LL << 15,
	F_FOLLOW = 1LL << 16,
	F_NOFOLLOW = 1LL << 17,
	F_PARENTS = 1LL << 18,
	F_BUFFERED = 1LL << 19,
	F_ALL = (1LL << 20) - (1LL << 8),
};

// a number made only of the flag bits (and at least one): `Direction.READ || Mode.BINARY`
bool isFlagSet(const Value &v) { return v.type == ValueType::INT && v.iVal > 0 && (v.iVal & ~F_ALL) == 0; }

[[noreturn]] void ioFail(int err, const string &what, const string &path, int l, int c) { ylt::io_fail(err, what, path, l, c); }

// ---- argument helpers (shared by the module functions, the Path methods and the handle methods)
struct Args {
	const vector<Value> &a;
	string who; // "Path.Join()"
	int l, c;
	void argc(size_t lo, size_t hi) const {
		auto plural = [](size_t n) { return std::to_string(n) + " argument" + (n == 1 ? "" : "s"); };
		if (a.size() < lo)
			throw MissingArgumentError(who + " takes " + (lo == hi ? "" : "at least ") + plural(lo) + ", got " + std::to_string(a.size()), l, c);
		if (a.size() > hi)
			throw TooManyArgumentsError(who + " takes " + (lo == hi ? "" : "at most ") + plural(hi) + ", got " + std::to_string(a.size()), l, c);
	}
	long long i(size_t k, const char *nm) const {
		if (a[k].type != ValueType::INT)
			throw TypeError(who + " needs an int for '" + nm + "', got " + nativeTypeName(a[k]), l, c);
		return a[k].iVal;
	}
	bool b(size_t k, const char *nm) const {
		if (a[k].type != ValueType::BOOL)
			throw TypeError(who + " needs a bool for '" + nm + "', got " + nativeTypeName(a[k]), l, c);
		return a[k].bVal;
	}
	double n(size_t k, const char *nm) const {
		if (a[k].type != ValueType::INT && a[k].type != ValueType::FLOAT)
			throw TypeError(who + " needs a number for '" + nm + "', got " + nativeTypeName(a[k]), l, c);
		return a[k].asFloat();
	}
};

// ---- the Path class
ClassObject *pathClass();
bool isPath(const Value &v) { return v.type == ValueType::INSTANCE && static_cast<InstanceObject *>(v.ref.get())->klass == pathClass(); }
Value makePath(const string &text) {
	auto obj = std::make_shared<InstanceObject>(pathClass());
	obj->fields["p"] = Value::String(text);
	Value v;
	v.type = ValueType::INSTANCE;
	v.ref = obj;
	return v;
}
string pathText(const Value &v) { return static_cast<InstanceObject *>(v.ref.get())->fields["p"].asString(); }
// a string or a Path
string pathArg(const Args &g, size_t k, const char *nm) {
	const Value &v = g.a[k];
	if (v.type == ValueType::STRING)
		return v.asString();
	if (isPath(v))
		return pathText(v);
	throw TypeError(g.who + " needs a string or a Path for '" + nm + "', got " + nativeTypeName(v), g.l, g.c);
}


// ---- the Permission class: an immutable object holding the permission bits (0..0o7777: rwx for three classes, plus setuid, setgid and sticky)
ClassObject *permClass();
bool isPerm(const Value &v) { return v.type == ValueType::INSTANCE && static_cast<InstanceObject *>(v.ref.get())->klass == permClass(); }
Value makePermOf(ClassObject *cls, long long bits) {
	auto obj = std::make_shared<InstanceObject>(cls);
	obj->fields["bits"] = Value::Int(bits);
	Value v;
	v.type = ValueType::INSTANCE;
	v.ref = obj;
	return v;
}
Value makePerm(long long bits) { return makePermOf(permClass(), bits); }
long long permBitsOf(const Value &v) { return static_cast<InstanceObject *>(v.ref.get())->fields["bits"].iVal; }
// a Permission, or an octal int 0..0o7777
long long permValue(const Value &v, const string &who, int l, int c) {
	if (isPerm(v))
		return permBitsOf(v);
	if (v.type != ValueType::INT)
		throw TypeError(who + " needs a Permission or an octal int, got " + nativeTypeName(v), l, c);
	if (v.iVal < 0 || v.iVal > 07777)
		throw ValueError(who + " needs permission bits between 0 and 0o7777, got " + std::to_string(v.iVal), l, c).help("use FileStream.Permission members, or an octal number such as 0o644");
	return v.iVal;
}
// like ls -l: setuid shows in the owner x place (s, or S without x), setgid in the group one, sticky in the others one (t / T)
string permString(long long b) {
	string r;
	for (int sh = 6; sh >= 0; sh -= 3) {
		r += (b >> sh) & 4 ? 'r' : '-';
		r += (b >> sh) & 2 ? 'w' : '-';
		bool x = (b >> sh) & 1;
		long long special = sh == 6 ? 04000 : sh == 3 ? 02000 : 01000;
		if (b & special)
			r += sh == 0 ? (x ? 't' : 'T') : (x ? 's' : 'S');
		else
			r += x ? 'x' : '-';
	}
	return r;
}
// "0o644", or four digits when a special bit is set: "0o4755"
string permOctal(long long b) {
	string r = "0o";
	for (int sh = b > 0777 ? 9 : 6; sh >= 0; sh -= 3)
		r += (char)('0' + ((b >> sh) & 7));
	return r;
}
ClassObject *permClass() {
	static std::shared_ptr<ClassObject> cls = [] {
		auto c = std::make_shared<ClassObject>("Permission");
		auto add = [&](const string &name, NativeFunc f) { c->methods[name] = ClassObject::MethodInfo{Value::Native(f), AccessLevel::PUBLIC}; };
		// every native method gets (self, <unused>, args...)
		auto method = [&](const string &name, size_t lo, size_t hi, std::function<Value(long long, const Args &)> f) {
			add(name, [name, lo, hi, f](const vector<Value> &args, int l, int cc) -> Value {
				vector<Value> rest(args.begin() + 2, args.end());
				Args g{rest, "Permission." + name + "()", l, cc};
				g.argc(lo, hi);
				return f(permBitsOf(args[0]), g);
			});
		};
		add("__construct__", [](const vector<Value> &args, int l, int cc) -> Value {
			vector<Value> rest(args.begin() + 2, args.end());
			Args g{rest, "Permission()", l, cc};
			g.argc(0, 1);
			long long bits = rest.empty() ? 0 : permValue(rest[0], g.who, l, cc);
			static_cast<InstanceObject *>(args[0].ref.get())->fields["bits"] = Value::Int(bits);
			return args[0];
		});
		const char *who[] = {"owner", "group", "others"};
		for (int k = 0; k < 3; k++) {
			int sh = 6 - 3 * k;
			method(string(who[k]) + "_can_read", 0, 0, [sh](long long b, const Args &) { return Value::Bool((b >> sh) & 4); });
			method(string(who[k]) + "_can_write", 0, 0, [sh](long long b, const Args &) { return Value::Bool((b >> sh) & 2); });
			method(string(who[k]) + "_can_exec", 0, 0, [sh](long long b, const Args &) { return Value::Bool((b >> sh) & 1); });
		}
		method("has", 1, 16, [](long long b, const Args &g) { // every bit of every argument is set
			for (size_t k = 0; k < g.a.size(); k++) {
				long long w = permValue(g.a[k], g.who, g.l, g.c);
				if ((b & w) != w)
					return Value::Bool(false);
			}
			return Value::Bool(true);
		});
		method("add", 1, 16, [](long long b, const Args &g) { // a new Permission: the constants are shared, so none is changed in place
			for (size_t k = 0; k < g.a.size(); k++)
				b |= permValue(g.a[k], g.who, g.l, g.c);
			return makePerm(b);
		});
		method("remove", 1, 16, [](long long b, const Args &g) {
			for (size_t k = 0; k < g.a.size(); k++)
				b &= ~permValue(g.a[k], g.who, g.l, g.c);
			return makePerm(b);
		});
		method("to_int", 0, 0, [](long long b, const Args &) { return Value::Int(b); });
		method("to_octal", 0, 0, [](long long b, const Args &) { return Value::String(permOctal(b)); });
		method("to_string", 0, 0, [](long long b, const Args &) { return Value::String(permString(b)); });
		auto text = [](const vector<Value> &args, int, int) -> Value { return Value::String(permString(permBitsOf(args[0]))); };
		add("__display__", text);
		add("__to_string__", text);
		add("__to_int__", [](const vector<Value> &args, int, int) -> Value { return Value::Int(permBitsOf(args[0])); });
		add("__inspect__", [](const vector<Value> &args, int, int) -> Value { return Value::String("Permission(" + permOctal(permBitsOf(args[0])) + ")"); });
		auto same = [](const vector<Value> &args, int l, int cc) -> Value { // a Permission or an int on the other side
			vector<Value> rest(args.begin() + 2, args.end());
			Args g{rest, "Permission ===", l, cc};
			g.argc(1, 1);
			if (!isPerm(rest[0]) && rest[0].type != ValueType::INT)
				return Value::Bool(false);
			return Value::Bool(permBitsOf(args[0]) == (isPerm(rest[0]) ? permBitsOf(rest[0]) : rest[0].iVal));
		};
		add("__equals__", same);
		add("__identical__", same);
		add("__differs__", [same](const vector<Value> &args, int l, int cc) -> Value { return Value::Bool(!same(args, l, cc).bVal); });
		add("__distinct__", [same](const vector<Value> &args, int l, int cc) -> Value { return Value::Bool(!same(args, l, cc).bVal); });
		static const std::pair<const char *, long long> consts[] = {{"OWNER_READ", 0400}, {"OWNER_WRITE", 0200}, {"OWNER_EXEC", 0100}, {"OWNER_ALL", 0700}, {"GROUP_READ", 040}, {"GROUP_WRITE", 020}, {"GROUP_EXEC", 010}, {"GROUP_ALL", 070}, {"OTHERS_READ", 04}, {"OTHERS_WRITE", 02}, {"OTHERS_EXEC", 01}, {"OTHERS_ALL", 07}, {"ALL", 0777}, {"SETUID", 04000}, {"SETGID", 02000}, {"STICKY", 01000}, {"NONE", 0}};
		for (auto &k : consts) {
			c->staticFields[k.first] = makePermOf(c.get(), k.second);
			c->staticOrder.push_back(k.first);
			c->fieldAccess[k.first] = AccessLevel::PUBLIC;
		}
		return c;
	}();
	return cls.get();
}

// ---- opening
long long flagArgs(const Args &g, size_t from) {
	long long flags = 0;
	for (size_t k = from; k < g.a.size(); k++) {
		if (g.a[k].type != ValueType::INT)
			throw TypeError(g.who + " flags must come from FileStream.Mode, Direction or PathOption, got " + nativeTypeName(g.a[k]), g.l, g.c);
		if (!isFlagSet(g.a[k]))
			throw ValueError(g.who + " got " + std::to_string(g.a[k].iVal) + ", which is not a flag or a combination of flags", g.l, g.c)
				.help("use members of FileStream.Mode, FileStream.Direction and FileStream.PathOption, joined with ||");
		flags |= g.a[k].iVal;
	}
	return flags;
}

// the handle, or a LangError: FileNotFoundError / PermissionError / IOError for what the disk says, ValueError for flags that contradict each other
std::shared_ptr<FileObject> openFile(const string &path, long long flags, const string &who, int l, int c) {
	if (flags == 0) { // the old Open(path): read and write an existing file
		auto f = std::make_shared<FileObject>(path);
		if (!f->isOpen)
			throw FileNotFoundError("Cannot find or open file: " + path, l, c);
		return f;
	}
	auto bad = [&](const string &m, const string &h) { throw ValueError(who + ": " + m, l, c).help(h); };
	if ((flags & F_TEXT) && (flags & F_BINARY))
		bad("Mode.TEXT and Mode.BINARY together", "pick one mode");
	if ((flags & F_FOLLOW) && (flags & F_NOFOLLOW))
		bad("PathOption.FOLLOW_SYMLINKS and PathOption.NO_FOLLOW together", "pick one");
	bool r = flags & F_READ, w = flags & F_WRITE;
	if (!r && !w)
		r = w = true; // no direction named: read and write
	bool readOnly = r && !w;
	if (readOnly && (flags & (F_APPEND | F_TRUNCATE | F_CREATE | F_EXCLUSIVE)))
		bad("APPEND, TRUNCATE, CREATE and EXCLUSIVE need write access", "add Direction.WRITE or use READ_WRITE");
	if ((flags & F_EXCLUSIVE) && !(flags & F_CREATE))
		bad("Direction.EXCLUSIVE only means something together with Direction.CREATE", "add Direction.CREATE");
	if ((flags & F_PARENTS) && !(flags & F_CREATE))
		bad("PathOption.CREATE_PARENTS only means something together with Direction.CREATE", "add Direction.CREATE");
	std::error_code ec;
	if ((flags & F_NOFOLLOW) && fs::is_symlink(fs::path(path), ec))
		throw IOError("cannot open '" + path + "': it is a symbolic link (PathOption.NO_FOLLOW)", l, c);
#ifdef _WIN32
	const fs::file_status st = fs::status(fs::path(path), ec); // the disk is asked once
	const bool exists = fs::exists(st), isDir = exists && fs::is_directory(st);
#else
	struct stat sb; // the same answer as fs::status (any failure is "not there"), without building a path
	const bool exists = ::stat(path.c_str(), &sb) == 0, isDir = exists && S_ISDIR(sb.st_mode);
#endif
	if (isDir)
		throw IOError("cannot open '" + path + "': it is a directory", l, c).help("list a directory with FileStream.Path(...).List()");
	auto taken = [&] { throw IOError("cannot create '" + path + "': it already exists (Direction.EXCLUSIVE)", l, c); };
	if (exists && (flags & F_EXCLUSIVE))
		taken();
	if (!exists) {
		if (!(flags & F_CREATE))
			throw FileNotFoundError("Cannot find or open file: " + path, l, c);
		const fs::path p(path);
		if ((flags & F_PARENTS) && p.has_parent_path())
			fs::create_directories(p.parent_path(), ec);
		errno = 0;
#ifndef _WIN32
		if (flags & F_EXCLUSIVE) { // one step for the system: of two programs that take a lock file at the same moment one must fail
			int fd = ::open(path.c_str(), O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, 0666);
			if (fd < 0 && errno == EEXIST)
				taken();
			if (fd < 0)
				ioFail(errno, "cannot create", path, l, c);
			::close(fd);
		} else
#endif
		if (std::ofstream touch(path, std::ios::binary); !touch)
			ioFail(errno ? errno : ENOENT, "cannot create", path, l, c);
	}
	std::ios::openmode m = readOnly ? std::ios::in : (std::ios::in | std::ios::out);
#ifdef _WIN32
	m |= std::ios::binary; // the text mode of Windows runtimes writes CR LF and shifts positions; the VM reads text lines without the CR itself
#else
	if (flags & F_BINARY)
		m |= std::ios::binary;
#endif
	if (flags & F_TRUNCATE)
		m |= std::ios::trunc;
	if ((flags & F_APPEND) && !readOnly)
		m |= std::ios::app; // O_APPEND: two handles (two tasks, now on helper threads) that append to one file never overwrite each other
	errno = 0;
	auto f = std::make_shared<FileObject>(path, m);
	if (!f->isOpen)
		ioFail(errno ? errno : EACCES, "cannot open", path, l, c);
	f->flags = flags;
	f->canRead = r;
	f->canWrite = w;
	f->append = flags & F_APPEND;
	if (f->append)
		f->stream.seekp(0, std::ios::end); // an APPEND handle starts at the end, every other handle at 0
	f->binary = flags & F_BINARY;
	f->buffered = flags & F_BUFFERED; // write() leaves the data in the stream buffer until flush(), a read, close() or the end of the handle
	return f;
}
Value fileValue(std::shared_ptr<FileObject> f) {
	Value v;
	v.type = ValueType::FILE;
	v.ref = std::move(f);
	return v;
}

// The size of an open file, asked through its own stream (the path may be renamed, removed or relative to a folder the program has left).
// -1: not a file with a size (a pipe, a terminal). The position stays.
long long streamSize(FileObject *f) {
	auto &s = f->stream;
	s.clear();
	s.flush();
	const auto here = s.tellg();
	s.seekg(0, std::ios::end);
	const long long n = (long long)s.tellg();
	s.clear();
	if (here != std::streampos(-1))
		s.seekg(here);
	return n;
}

// ---- operations on a path that a handle and a Path both have
// f is the open handle when there is one (it is flushed first, and Remove / MoveTo update it)
bool commonOp(const string &name, FileObject *f, const string &path, const Args &g, Value &out) {
	std::error_code ec;
	fs::path p(path);
	auto notThere = [&]() {
		if (!fs::exists(p, ec))
			throw FileNotFoundError("Cannot find file: " + path, g.l, g.c);
	};
	auto permBits = [&]() { // *flags: Permissions or octal ints, or-ed
		long long v = 0;
		for (size_t k = 0; k < g.a.size(); k++)
			v |= permValue(g.a[k], g.who, g.l, g.c);
		return (fs::perms)v;
	};
	try {
		if (name == "size") {
			g.argc(0, 0);
			const long long open = f ? streamSize(f) : -1;
			if (open >= 0) {
				out = Value::Int(open);
				return true;
			}
			notThere();
			if (fs::is_directory(p, ec))
				throw IOError("'" + path + "' is a directory: it has no size in bytes", g.l, g.c);
			out = Value::Int((long long)fs::file_size(p));
		} else if (name == "permissions") {
			g.argc(0, 0);
			notThere();
			out = makePerm((long long)(fs::status(p).permissions() & fs::perms::mask));
		} else if (name == "set_permissions" || name == "add_permissions" || name == "remove_permissions") {
			g.argc(1, 16);
			fs::perms bits = permBits();
			notThere();
			fs::perm_options how = name == "set_permissions" ? fs::perm_options::replace : name == "add_permissions" ? fs::perm_options::add : fs::perm_options::remove;
			fs::permissions(p, bits, how);
			out = Value::None();
		} else if (name == "owner_id" || name == "group_id") { // the numeric uid / gid as a plain int (a uint32 once fixed-width types exist); -1 on Windows
			g.argc(0, 0);
			notThere();
#ifdef _WIN32
			out = Value::Int(-1);
#else
			struct stat st;
			if (::stat(path.c_str(), &st) != 0)
				ioFail(errno, "cannot read the owner of", path, g.l, g.c);
			out = Value::Int(name == "owner_id" ? (long long)st.st_uid : (long long)st.st_gid);
#endif
		} else if (name == "set_owner") { // set_owner(uid[, gid]): without gid the group stays
			g.argc(1, 2);
			long long uid = g.i(0, "uid"), gid = g.a.size() == 2 ? g.i(1, "gid") : -1;
			if (uid < 0 || (g.a.size() == 2 && gid < 0))
				throw ValueError(g.who + " needs ids of 0 or more", g.l, g.c);
			notThere();
#ifdef _WIN32
			throw IOError(g.who + " is not supported on Windows", g.l, g.c).help("owner_id() and group_id() return -1 there");
#else
			if (::chown(path.c_str(), (uid_t)uid, (gid_t)gid) != 0) // (gid_t)-1 leaves the group alone
				ioFail(errno, "cannot change the owner of", path, g.l, g.c);
			out = Value::None();
#endif
		} else if (name == "modified_time") {
			g.argc(0, 0);
			if (f)
				f->stream.flush();
			notThere();
			auto ft = fs::last_write_time(p);
			auto sys = std::chrono::system_clock::time_point(std::chrono::duration_cast<std::chrono::system_clock::duration>(ft.time_since_epoch() - fileClockOffset()));
			long long ns = std::chrono::duration_cast<std::chrono::nanoseconds>(sys.time_since_epoch()).count(); // whole seconds and nanoseconds apart: the double is sec + nsec / 1e9, not a rounded 1e18
			long long sec = ns / 1000000000LL, rem = ns % 1000000000LL;
			if (rem < 0) { sec--; rem += 1000000000LL; }
			out = Value::Float((double)sec + (double)rem / 1e9);
		} else if (name == "set_modified_time") {
			g.argc(1, 1);
			double secs = g.n(0, "seconds");
			notThere();
			double whole = std::floor(secs);
			std::chrono::nanoseconds sysNs((long long)whole * 1000000000LL + std::llround((secs - whole) * 1e9)); // nearest nanosecond
			fs::last_write_time(p, fs::file_time_type(std::chrono::duration_cast<fs::file_time_type::duration>(sysNs + fileClockOffset())));
			out = Value::None();
		} else if (name == "copy_to") {
			g.argc(1, 2);
			string dest = pathArg(g, 0, "dest");
			bool overwrite = g.a.size() == 2 ? g.b(1, "overwrite") : true;
			if (f)
				f->stream.flush();
			notThere();
			if (fs::is_directory(p, ec))
				throw IOError("cannot copy '" + path + "': it is a directory", g.l, g.c);
			fs::path to(dest);
			if (fs::is_directory(to, ec))
				to /= p.filename();
			if (!overwrite && fs::exists(to, ec))
				throw IOError("cannot copy to '" + to.generic_string() + "': it already exists", g.l, g.c).help("pass true (or nothing) as the second argument to replace it");
			concOffload([&] { fs::copy_file(p, to, fs::copy_options::overwrite_existing); }, g.l, g.c); // a big file must not stall the other tasks (the fs::filesystem_error comes back here)
			out = makePath(to.generic_string());
		} else if (name == "move_to") {
			g.argc(1, 1);
			string dest = pathArg(g, 0, "dest");
			if (f)
				f->stream.flush();
			notThere();
			fs::path to(dest);
			if (fs::is_directory(to, ec))
				to /= p.filename();
			fs::rename(p, to, ec);
			if (ec == std::errc::cross_device_link) { // another disk: copy, then delete
				fs::copy_file(p, to, fs::copy_options::overwrite_existing);
				fs::remove(p);
			} else if (ec)
				ioFail(ec.default_error_condition().value(), "cannot move", path, g.l, g.c);
			if (f)
				f->path = to.generic_string();
			out = makePath(to.generic_string());
		} else if (name == "remove") {
			g.argc(0, 0);
			if (f && f->isOpen) { // a handle on a removed file would keep it alive on some systems and fail the removal on others
				f->stream.close();
				f->isOpen = false;
			}
			notThere();
			fs::remove(p);
			out = Value::None();
		} else
			return false;
	} catch (const fs::filesystem_error &e) {
		ioFail(e.code().default_error_condition().value(), "cannot access", e.path1().generic_string(), g.l, g.c);
	}
	return true;
}

// ---- Path methods
Value pathMethod(const string &name, const string &path, const Args &g) {
	fs::path p(path);
	std::error_code ec;
	Value out;
	if (commonOp(name, nullptr, path, g, out))
		return out;
	try {
		if (name == "text") {
			g.argc(0, 0);
			return Value::String(path);
		}
		if (name == "parent") {
			g.argc(0, 0);
			fs::path par = p.parent_path();
			return makePath(par.empty() ? (p.is_absolute() ? path : ".") : par.generic_string());
		}
		if (name == "name") { g.argc(0, 0); return Value::String(p.filename().generic_string()); }
		if (name == "stem") { g.argc(0, 0); return Value::String(p.stem().generic_string()); }
		if (name == "extension") { g.argc(0, 0); return Value::String(p.extension().generic_string()); }
		if (name == "is_absolute") { g.argc(0, 0); return Value::Bool(p.is_absolute()); }
		if (name == "parts") {
			g.argc(0, 0);
			vector<Value> parts;
			for (const auto &e : p)
				parts.push_back(Value::String(e.generic_string()));
			return Value::List(parts);
		}
		if (name == "join") {
			g.argc(1, 64);
			fs::path r = p;
			for (size_t k = 0; k < g.a.size(); k++)
				r /= pathArg(g, k, "part");
			return makePath(r.generic_string());
		}
		if (name == "absolute") { g.argc(0, 0); return makePath(fs::absolute(p).generic_string()); }
		if (name == "normalize") { g.argc(0, 0); return makePath(p.lexically_normal().generic_string()); } // text only: "a/../b" becomes "b"
		if (name == "canonical") { // follows symbolic links; the path must exist
			g.argc(0, 0);
			if (!fs::exists(p, ec))
				throw FileNotFoundError("Cannot find file: " + path, g.l, g.c);
			return makePath(fs::canonical(p).generic_string());
		}
		if (name == "relative") {
			g.argc(1, 1);
			return makePath(p.lexically_relative(pathArg(g, 0, "base")).generic_string());
		}
		if (name == "with_name") {
			g.argc(1, 1);
			return makePath(fs::path(p).replace_filename(pathArg(g, 0, "name")).generic_string());
		}
		if (name == "with_extension") {
			g.argc(1, 1);
			return makePath(fs::path(p).replace_extension(pathArg(g, 0, "extension")).generic_string());
		}
		if (name == "exists") { g.argc(0, 0); return Value::Bool(fs::exists(p, ec)); }
		if (name == "is_file") { g.argc(0, 0); return Value::Bool(fs::is_regular_file(p, ec)); }
		if (name == "is_dir") { g.argc(0, 0); return Value::Bool(fs::is_directory(p, ec)); }
		if (name == "is_symlink") { g.argc(0, 0); return Value::Bool(fs::is_symlink(p, ec)); }
		if (name == "list") { // the entries of a directory, sorted by name
			g.argc(0, 0);
			if (!fs::exists(p, ec))
				throw FileNotFoundError("Cannot find directory: " + path, g.l, g.c);
			if (!fs::is_directory(p, ec))
				throw IOError("'" + path + "' is not a directory", g.l, g.c);
			vector<string> names;
			for (auto &e : fs::directory_iterator(p))
				names.push_back(e.path().generic_string());
			std::sort(names.begin(), names.end());
			vector<Value> out2;
			out2.reserve(names.size());
			for (auto &n : names)
				out2.push_back(makePath(n));
			return Value::List(out2);
		}
		if (name == "make_dir") { // with the parents; already there is fine
			g.argc(0, 0);
			fs::create_directories(p);
			return Value::None();
		}
		if (name == "open") {
			auto f = openFile(path, flagArgs(g, 0), "Path.open()", g.l, g.c);
			return fileValue(f);
		}
		if (name == "safe_open") { // safe_open(fail, *flags): the failure value first, then the flags
			Value fail = g.a.empty() ? Value::None() : g.a[0];
			vector<Value> fl(g.a.begin() + (g.a.empty() ? 0 : 1), g.a.end());
			try {
				return fileValue(openFile(path, flagArgs(Args{fl, g.who, g.l, g.c}, 0), g.who, g.l, g.c));
			} catch (const LangError &e) {
				if (e.type == "FileNotFoundError" || e.type == "PermissionError" || e.type == "IOError")
					return fail;
				throw;
			}
		}
	} catch (const fs::filesystem_error &e) {
		ioFail(e.code().default_error_condition().value(), "cannot access", e.path1().generic_string(), g.l, g.c);
	}
	throw AttributeError("Path() has no method '" + name + "'", g.l, g.c);
}

ClassObject *pathClass() {
	static std::shared_ptr<ClassObject> cls = [] {
		auto c = std::make_shared<ClassObject>("Path");
		auto add = [&](const string &name, NativeFunc f) { c->methods[name] = ClassObject::MethodInfo{Value::Native(f), AccessLevel::PUBLIC}; };
		static const char *const names[] = {"text", "parent", "name", "stem", "extension", "is_absolute", "parts", "join", "absolute", "normalize", "canonical", "relative",
			"with_name", "with_extension", "exists", "is_file", "is_dir", "is_symlink", "list", "make_dir", "open", "safe_open",
			"size", "permissions", "set_permissions", "add_permissions", "remove_permissions", "owner_id", "group_id", "set_owner", "modified_time", "set_modified_time", "copy_to", "move_to", "remove"};
		for (const char *nm : names) {
			string name = nm;
			add(name, [name](const vector<Value> &args, int l, int cc) -> Value {
				vector<Value> rest(args.begin() + 2, args.end());
				return pathMethod(name, pathText(args[0]), Args{rest, "Path." + name + "()", l, cc});
			});
		}
		add("__construct__", [](const vector<Value> &args, int l, int cc) -> Value {
			vector<Value> rest(args.begin() + 2, args.end());
			Args g{rest, "Path()", l, cc};
			fs::path r;
			for (size_t k = 0; k < rest.size(); k++)
				r /= pathArg(g, k, "part");
			static_cast<InstanceObject *>(args[0].ref.get())->fields["p"] = Value::String(rest.empty() ? "." : r.generic_string());
			return args[0]; // a native constructor hands the new object back itself
		});
		auto text = [](const vector<Value> &args, int, int) -> Value { return Value::String(pathText(args[0])); };
		add("__display__", text);
		add("__to_string__", text);
		add("__inspect__", [](const vector<Value> &args, int, int) -> Value { return Value::String("Path(\"" + pathText(args[0]) + "\")"); });
		add("__divide__", [](const vector<Value> &args, int l, int cc) -> Value { // path / "name"
			vector<Value> rest(args.begin() + 2, args.end());
			Args g{rest, "Path /", l, cc};
			g.argc(1, 1);
			return makePath((fs::path(pathText(args[0])) / pathArg(g, 0, "part")).generic_string());
		});
		add("__r_divide__", [](const vector<Value> &args, int l, int cc) -> Value { // "dir" / path
			vector<Value> rest(args.begin() + 2, args.end());
			Args g{rest, "Path /", l, cc};
			g.argc(1, 1);
			return makePath((fs::path(pathArg(g, 0, "part")) / pathText(args[0])).generic_string());
		});
		add("__identical__", [](const vector<Value> &args, int l, int cc) -> Value { // === compares the paths as text after tidying "a/./b"
			vector<Value> rest(args.begin() + 2, args.end());
			Args g{rest, "Path ===", l, cc};
			g.argc(1, 1);
			if (rest[0].type != ValueType::STRING && !isPath(rest[0]))
				return Value::Bool(false);
			return Value::Bool(fs::path(pathText(args[0])).lexically_normal() == fs::path(pathArg(g, 0, "other")).lexically_normal());
		});
		return c;
	}();
	return cls.get();
}

// ---- enum classes: a class inheriting Enum whose members are the given ints
Value makeEnum(const string &name, const vector<std::pair<string, long long>> &members) {
	auto cls = std::make_shared<ClassObject>(name);
	if (ClassObject *en = builtinClass("Enum")) {
		Value parent;
		parent.type = ValueType::CLASS;
		parent.ref = std::shared_ptr<HeapObject>(en, [](HeapObject *) {});
		cls->parents.push_back(parent);
		cls->computeMRO();
	}
	for (auto &m : members) {
		cls->staticFields[m.first] = Value::Int(m.second, false, true);
		cls->staticOrder.push_back(m.first);
		cls->fieldAccess[m.first] = AccessLevel::PUBLIC;
	}
	g_classEpoch++;
	Value v;
	v.type = ValueType::CLASS;
	v.ref = cls;
	return v;
}

// ---- handle methods
// a pipe or a terminal opened as a file: while other tasks exist, wait for data without blocking them (concurrency, POSIX only);
// regular files never block for long and stay plain reads
void yieldForRead(FileObject *f, int l, int c) {
#ifndef _WIN32
	if (!g_concActive || f->stream.rdbuf()->in_avail() > 0)
		return;
	struct stat st;
	if (::stat(f->path.c_str(), &st) != 0 || !(S_ISFIFO(st.st_mode) || S_ISCHR(st.st_mode)))
		return;
	int fd = ::open(f->path.c_str(), O_RDONLY | O_NONBLOCK);
	if (fd < 0)
		return;
	try {
		concWaitFd(fd, false, l, c);
	} catch (...) {
		::close(fd);
		throw;
	}
	::close(fd);
#else
	(void)f; (void)l; (void)c;
#endif
}

Value handleMethod(XCtx &x) {
	auto *f = static_cast<FileObject *>(x.self.ref.get());
	const string &name = x.m->method;
	Args g{x.a, "file." + name + "()", x.m->line, x.m->col};
	concFileWait(f, g.l, g.c);
	if (!f->isOpen && name != "path" && name != "is_binary" && name != "flags")
		throw FileClosedError("Cannot perform operation on closed file", g.l, g.c);
	auto needRead = [&]() {
		if (!f->canRead)
			throw PermissionError("file was not opened for reading: " + f->path, g.l, g.c).help("open it with Direction.READ or Direction.READ_WRITE");
		f->again();
	};
	auto needWrite = [&]() {
		if (!f->canWrite)
			throw PermissionError("file was not opened for writing: " + f->path, g.l, g.c).help("open it with Direction.WRITE or Direction.READ_WRITE");
	};
	if (name == "flush" || name == "write_bytes")
		f->stream.clear();
	if (name == "flush") { g.argc(0, 0); concFileOp(f, [&] { f->stream.flush(); }, g.l, g.c, false); return Value::None(); } // (at most the 8 KiB of the stream buffer)
	if (name == "write_bytes") { // a bytes, a list or tuple of ints 0..255, or a string (its bytes); returns how many bytes it wrote
		g.argc(1, 1);
		needWrite();
		string buf;
		const Value &d = g.a[0];
		if (d.type == ValueType::STRING)
			buf = d.asString();
		else if (d.type == ValueType::BYTES)
			buf.assign(bytesOf(d).begin(), bytesOf(d).end());
		else if (d.type == ValueType::LIST || d.type == ValueType::TUPLE) {
			const auto &el = d.type == ValueType::LIST ? static_cast<ListObject *>(d.ref.get())->elements : static_cast<TupleObject *>(d.ref.get())->elements;
			buf.reserve(el.size());
			for (auto &e : el) {
				const Value b = e.type == ValueType::FIXED ? fixedToPlain(e) : e; // a list of uint8 holds bytes too
				if (b.type != ValueType::INT)
					throw TypeError("file.write_bytes() needs ints, got " + nativeTypeName(e) + " in the list", g.l, g.c);
				if (b.iVal < 0 || b.iVal > 255)
					throw ValueError("file.write_bytes() needs bytes between 0 and 255, got " + std::to_string(b.iVal), g.l, g.c);
				buf.push_back((char)(unsigned char)b.iVal);
			}
		} else
			throw TypeError("file.write_bytes() needs a bytes, a list of ints or a string, got " + nativeTypeName(d), g.l, g.c);
		concFileOp(f, [&] {
			if (f->append) {
				f->stream.seekp(0, std::ios::end);
			}
			if (!f->stream.write(buf.data(), (std::streamsize)buf.size()))
				throw PermissionError("Failed to write to file", g.l, g.c);
		}, g.l, g.c, buf.size() >= 16384);
		return Value::Int((long long)buf.size());
	}
	Value out;
	if (name == "size" || name == "modified_time" || name == "permissions" || name == "set_permissions" || name == "add_permissions" || name == "remove_permissions" || name == "owner_id" || name == "group_id" || name == "set_owner" ||
		 name == "set_modified_time" || name == "copy_to" || name == "move_to" || name == "remove") {
		commonOp(name, f, f->path, g, out);
		return out;
	}
	f->stream.clear();
	if (name == "path") { g.argc(0, 0); return makePath(f->path); }
	if (name == "is_binary") { g.argc(0, 0); return Value::Bool(f->binary); }
	if (name == "flags") { g.argc(0, 0); return Value::Int(f->flags); }
	if (name == "tell") { g.argc(0, 0); return Value::Int((long long)f->stream.tellg()); }
	if (name == "rewind") { g.argc(0, 0); f->stream.seekg(0); f->stream.seekp(0); return Value::None(); }
	if (name == "eof") { g.argc(0, 0); needRead(); return Value::Bool(f->stream.peek() == std::char_traits<char>::eof()); }
	if (name == "seek") {
		g.argc(1, 2);
		long long off = g.i(0, "offset"), whence = g.a.size() == 2 ? g.i(1, "whence") : 0;
		if (whence < 0 || whence > 2)
			throw ValueError("file.seek() whence must be FileStream.Whence.START, CURRENT or END", g.l, g.c);
		long long base = whence == 0 ? 0 : whence == 1 ? (long long)f->stream.tellg() : streamSize(f);
		if (base < 0)
			throw IOError("cannot seek in '" + f->path + "': it is not a regular file", g.l, g.c);
		if (base + off < 0)
			throw ValueError("file.seek() cannot go before the start of the file (position " + std::to_string(base + off) + ")", g.l, g.c);
		f->stream.seekg(base + off);
		f->stream.seekp(base + off);
		return Value::Int(base + off);
	}
	if (name == "read_line") { // the next line; None at the end
		g.argc(0, 1);
		needRead();
		yieldForRead(f, g.l, g.c);
		bool keep = g.a.size() == 1 && g.b(0, "keep");
		string line;
		bool got = false, hadNewline = false;
		concFileOp(f, [&] {
			got = (bool)std::getline(f->stream, line);
			hadNewline = got && !f->stream.eof();
		}, g.l, g.c, f->stream.rdbuf()->in_avail() <= 0, 8192); // a line that is already in the stream buffer is read here
		if (!got)
			return Value::None();
		if (!f->binary && !line.empty() && line.back() == '\r')
			line.pop_back();
		if (keep && hadNewline)
			line += '\n';
		return Value::String(std::move(line));
	}
	if (name == "read_bytes" || name == "read_raw") { // n bytes (fewer at the end of the file) as a bytes (one byte per element), or (ReadRaw) as a string of raw bytes; no argument: the rest of the file
		g.argc(0, 1);
		needRead();
		const bool all = g.a.empty();
		const long long n = all ? 0 : g.i(0, "count");
		if (n < 0)
			throw ValueError(g.who + " needs a count of 0 or more, got " + std::to_string(n), g.l, g.c);
		const long long total = streamSize(f), left = total < 0 ? -1 : std::max(0LL, total - (long long)f->stream.tellg());
		string buf;
		concFileOp(f, [&] { // to the end of the data, not of the size: a pipe has none, a file below /proc says 0
			while (all || (long long)buf.size() < n) {
				const size_t at = buf.size();
				size_t step = std::max<size_t>({4096, at, (size_t)(left + 1)});
				if (!all)
					step = std::min(step, (size_t)n - at);
				buf.resize(at + step);
				f->stream.read(&buf[at], (std::streamsize)step);
				const size_t got = (size_t)f->stream.gcount();
				buf.resize(at + got);
				if (got < step)
					break;
			}
			f->stream.clear();
		}, g.l, g.c, all ? left < 0 || left >= 4096 : n >= 4096, all ? LLONG_MAX : n);
		if (name == "read_raw")
			return Value::String(std::move(buf));
		return Value::Bytes(std::vector<uint8_t>(buf.begin(), buf.end()));
	}
	if (name == "truncate") { // cut the file to n bytes (default 0); the position stays where it was
		g.argc(0, 1);
		needWrite();
		long long n = g.a.size() == 1 ? g.i(0, "size") : 0;
		if (n < 0)
			throw ValueError("file.truncate() needs a size of 0 or more, got " + std::to_string(n), g.l, g.c);
		concFileOp(f, [&] {
			f->stream.flush();
			try {
				fs::resize_file(f->path, (std::uintmax_t)n);
			} catch (const fs::filesystem_error &e) {
				ioFail(e.code().default_error_condition().value(), "cannot truncate", f->path, g.l, g.c);
			}
		}, g.l, g.c);
		return Value::None();
	}
	throw InternalError("file method '" + name + "' has no code", g.l, g.c);
}
} // namespace

Value makeLibEnum(const string &name, const vector<std::pair<string, long long>> &members) { return makeEnum(name, members); } // also used by Events

const XTable &extFileTable() {
	static const XTable t = [] {
		XTable m;
		for (const char *n : {"size", "modified_time", "permissions", "set_permissions", "add_permissions", "remove_permissions", "owner_id", "group_id", "set_owner", "set_modified_time", "copy_to", "move_to", "remove",
				  "path", "is_binary", "flags", "flush", "tell", "rewind", "eof", "seek", "read_line", "read_bytes", "read_raw", "write_bytes", "truncate"})
			m[n] = handleMethod;
		return m;
	}();
	return t;
}

// the size in bytes: length(file)
long long fileSizeOf(FileObject *f, int l, int c) {
	if (!f->isOpen)
		throw FileClosedError("Cannot perform operation on closed file", l, c);
	if (const long long n = streamSize(f); n >= 0)
		return n;
	try {
		return (long long)fs::file_size(f->path);
	} catch (const fs::filesystem_error &e) {
		ioFail(e.code().default_error_condition().value(), "cannot access", e.path1().generic_string(), l, c);
	}
}

// `for line in f`: the lines from the current position to the end
Value fileLines(FileObject *f, int l, int c) {
	if (!f->isOpen)
		throw FileClosedError("Cannot perform operation on closed file", l, c);
	if (!f->canRead)
		throw PermissionError("file was not opened for reading: " + f->path, l, c).help("open it with Direction.READ or Direction.READ_WRITE");
	concFileWait(f, l, c);
	vector<string> raw;
	concFileOp(f, [&] {
		f->again();
		string line;
		while (std::getline(f->stream, line)) {
			if (!f->binary && !line.empty() && line.back() == '\r')
				line.pop_back();
			raw.push_back(line);
		}
		f->stream.clear();
	}, l, c, true, LLONG_MAX);
	vector<Value> lines;
	lines.reserve(raw.size());
	for (auto &r : raw)
		lines.push_back(Value::String(r));
	return Value::List(lines);
}

void Interpreter::registerFileStreamModule() {
	modules["FileStream"] = [](std::shared_ptr<Env> env, const vector<string> &symbols) {
		auto moduleNamespace = std::make_shared<ClassObject>("FileStream");
		moduleNamespace->mro.push_back(moduleNamespace.get());
		auto exported = [&](const string &name, const Value &v) {
			moduleNamespace->staticFields[name] = v;
			if (symbols.size() == 1 && symbols[0] == "*") {
				env->set(name, v, true, true);
				return;
			}
			for (const auto &s : symbols)
				if (s == name) {
					env->set(name, v, true, true);
					break;
				}
		};
		auto define = [&](const string &name, NativeFunc f) {
			exported(name, Value::Native(f));
		};
		const string usage = "usage: FileStream.open(path, *flags)";
		define("open", [usage](const vector<Value> &args, int l, int c) {
			Args g{args, "FileStream.open()", l, c};
			if (args.empty())
				throw MissingArgumentError("FileStream.open() is missing the argument 'path'", l, c).help(usage);
			if (args.size() > 9)
				throw TooManyArgumentsError("FileStream.open() takes a path and up to 8 flags, got " + std::to_string(args.size()), l, c).help(usage);
			if (args[0].type != ValueType::STRING && !isPath(args[0]))
				throw TypeError("FileStream.open() needs a string or a Path for 'path', got " + nativeTypeName(args[0]), l, c).help(usage);
			string path = pathArg(g, 0, "path");
			return fileValue(openFile(path, flagArgs(g, 1), g.who, l, c));
		});
		define("safe_open", [](const vector<Value> &args, int l, int c) {
			Args g{args, "FileStream.safe_open()", l, c};
			const string openUsage = "usage: FileStream.safe_open(path, fail, *flags)";
			if (args.empty())
				throw MissingArgumentError("FileStream.safe_open() is missing the argument 'path'", l, c).help(openUsage);
			if (args[0].type != ValueType::STRING && !isPath(args[0]))
				throw TypeError("FileStream.safe_open() needs a string or a Path for 'path', got " + nativeTypeName(args[0]), l, c).help(openUsage);
			Value fail = args.size() > 1 ? args[1] : Value::None();
			string path = pathArg(g, 0, "path");
			try {
				vector<Value> fl(args.begin() + (args.size() > 1 ? 2 : 1), args.end());
				return fileValue(openFile(path, flagArgs(Args{fl, g.who, l, c}, 0), g.who, l, c));
			} catch (const LangError &e) {
				if (e.type == "FileNotFoundError" || e.type == "PermissionError" || e.type == "IOError")
					return fail;
				throw;
			}
		});
		exported("Mode", makeEnum("Mode", {{"TEXT", F_TEXT}, {"BINARY", F_BINARY}, {"BUFFERED", F_BUFFERED}}));
		exported("Direction", makeEnum("Direction", {{"READ", F_READ}, {"WRITE", F_WRITE}, {"READ_WRITE", F_READ | F_WRITE}, {"APPEND", F_APPEND}, {"CREATE", F_CREATE}, {"TRUNCATE", F_TRUNCATE}, {"EXCLUSIVE", F_EXCLUSIVE}}));
		exported("PathOption", makeEnum("PathOption", {{"FOLLOW_SYMLINKS", F_FOLLOW}, {"NO_FOLLOW", F_NOFOLLOW}, {"CREATE_PARENTS", F_PARENTS}}));
		exported("Whence", makeEnum("Whence", {{"START", 0}, {"CURRENT", 1}, {"END", 2}}));
		Value permc;
		permc.type = ValueType::CLASS;
		permc.ref = std::shared_ptr<HeapObject>(permClass(), [](HeapObject *) {});
		exported("Permission", permc);
		Value pc;
		pc.type = ValueType::CLASS;
		pc.ref = std::shared_ptr<HeapObject>(pathClass(), [](HeapObject *) {});
		exported("Path", pc);
		Value modVal;
		modVal.type = ValueType::CLASS;
		modVal.ref = moduleNamespace;
		if (symbols.empty())
			env->set("FileStream", modVal, true, true);
	};
}

// the PascalCase names that were removed (FileStream functions and file handle methods), and what replaced them
string removedFileName(const string &name) {
	static const std::map<string, string> names = {{"Open", "open"}, {"SafeOpen", "safe_open"}, {"IsOpen", "is_open"}, {"Write", "write"}, {"Clear", "clear"}, {"Read", "read"}, {"ReadLines", "read_lines"}, {"Close", "close"}};
	auto it = names.find(name);
	return it == names.end() ? "" : it->second;
}
