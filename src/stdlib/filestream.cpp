// FileStream: open / safe_open with variadic flag enums, the Path object, and the methods of a file handle.
// Prototype design: docs/filestream-proto.md
//  * Flags are plain ints. Every member of Mode, Direction and PathOption is its own bit (all >= 1 << 8), so a
//    combination written with `||` can be taken apart again, and no small int (0, -1, 1...) is ever mistaken for one.
//  * Path is a class with native methods (like Serial): an InstanceObject holding the text in the field "p".
//  * The handle is still the VM's FileObject; its new methods live in extFileTable (methods_ext.hpp), the old ones
//    (read, read_lines, write, clear, close, is_open and their PascalCase names) stay in methods.cpp.
#include "ylang/vm.hpp"
#include "objects.hpp"
#include "types.hpp"
#include "../methods_ext.hpp"
#include "ylang/stdlib_args.hpp"
#include "ylang/lib_typed.hpp"
#include <cerrno>
#include <chrono>
#include <cstring>

ClassObject *builtinClass(const string &name); // error_runtime.cpp

namespace {
namespace fs = std::filesystem;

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
	F_ALL = (1LL << 19) - (1LL << 8),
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
	fs::path p(path);
	if ((flags & F_NOFOLLOW) && fs::is_symlink(p, ec))
		throw IOError("cannot open '" + path + "': it is a symbolic link (PathOption.NO_FOLLOW)", l, c);
	bool exists = fs::exists(p, ec);
	if (exists && fs::is_directory(p, ec))
		throw IOError("cannot open '" + path + "': it is a directory", l, c).help("list a directory with FileStream.Path(...).List()");
	if (exists && (flags & F_EXCLUSIVE))
		throw IOError("cannot create '" + path + "': it already exists (Direction.EXCLUSIVE)", l, c);
	if (!exists) {
		if (!(flags & F_CREATE))
			throw FileNotFoundError("Cannot find or open file: " + path, l, c);
		if ((flags & F_PARENTS) && p.has_parent_path())
			fs::create_directories(p.parent_path(), ec);
		errno = 0;
		std::ofstream touch(path, std::ios::binary);
		if (!touch)
			ioFail(errno ? errno : ENOENT, "cannot create", path, l, c);
	}
	std::ios::openmode m = readOnly ? std::ios::in : (std::ios::in | std::ios::out);
	if (flags & F_BINARY)
		m |= std::ios::binary;
	if (flags & F_TRUNCATE)
		m |= std::ios::trunc;
	errno = 0;
	auto f = std::make_shared<FileObject>(path, m);
	if (!f->isOpen)
		ioFail(errno ? errno : EACCES, "cannot open", path, l, c);
	f->flags = flags;
	f->canRead = r;
	f->canWrite = w;
	f->append = flags & F_APPEND;
	f->binary = flags & F_BINARY;
	return f;
}
Value fileValue(std::shared_ptr<FileObject> f) {
	Value v;
	v.type = ValueType::FILE;
	v.ref = std::move(f);
	return v;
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
	auto permBits = [&]() { // *flags: Permission members (or octal ints), or-ed
		long long v = 0;
		for (size_t k = 0; k < g.a.size(); k++) {
			long long one = g.i(k, "flags");
			if (one < 0 || one > 07777)
				throw ValueError(g.who + " needs permission bits between 0 and 0o7777, got " + std::to_string(one), g.l, g.c).help("use FileStream.Permission members, or an octal number such as 0o644");
			v |= one;
		}
		return (fs::perms)v;
	};
	try {
		if (name == "size") {
			g.argc(0, 0);
			if (f)
				f->stream.flush();
			notThere();
			if (fs::is_directory(p, ec))
				throw IOError("'" + path + "' is a directory: it has no size in bytes", g.l, g.c);
			out = Value::Int((long long)fs::file_size(p));
		} else if (name == "permissions") {
			g.argc(0, 0);
			notThere();
			out = Value::Int((long long)(fs::status(p).permissions() & fs::perms::mask));
		} else if (name == "set_permissions" || name == "add_permissions" || name == "remove_permissions") {
			g.argc(1, 16);
			fs::perms bits = permBits();
			notThere();
			fs::perm_options how = name == "set_permissions" ? fs::perm_options::replace : name == "add_permissions" ? fs::perm_options::add : fs::perm_options::remove;
			fs::permissions(p, bits, how);
			out = Value::None();
		} else if (name == "modified_time") {
			g.argc(0, 0);
			if (f)
				f->stream.flush();
			notThere();
			auto ft = fs::last_write_time(p);
			auto sys = std::chrono::system_clock::now() + std::chrono::duration_cast<std::chrono::system_clock::duration>(ft - fs::file_time_type::clock::now());
			out = Value::Float(std::chrono::duration<double>(sys.time_since_epoch()).count());
		} else if (name == "set_modified_time") {
			g.argc(1, 1);
			double secs = g.n(0, "seconds");
			notThere();
			auto sys = std::chrono::system_clock::time_point(std::chrono::duration_cast<std::chrono::system_clock::duration>(std::chrono::duration<double>(secs)));
			fs::last_write_time(p, fs::file_time_type::clock::now() + std::chrono::duration_cast<fs::file_time_type::duration>(sys - std::chrono::system_clock::now()));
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
				throw IOError("cannot copy to '" + to.string() + "': it already exists", g.l, g.c).help("pass true (or nothing) as the second argument to replace it");
			fs::copy_file(p, to, fs::copy_options::overwrite_existing);
			out = makePath(to.string());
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
				ioFail(ec.value(), "cannot move", path, g.l, g.c);
			if (f)
				f->path = to.string();
			out = makePath(to.string());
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
		ioFail(e.code().value(), "cannot access", e.path1().string(), g.l, g.c);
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
			return makePath(par.empty() ? (p.is_absolute() ? path : ".") : par.string());
		}
		if (name == "name") { g.argc(0, 0); return Value::String(p.filename().string()); }
		if (name == "stem") { g.argc(0, 0); return Value::String(p.stem().string()); }
		if (name == "extension") { g.argc(0, 0); return Value::String(p.extension().string()); }
		if (name == "is_absolute") { g.argc(0, 0); return Value::Bool(p.is_absolute()); }
		if (name == "parts") {
			g.argc(0, 0);
			vector<Value> parts;
			for (auto &e : p)
				parts.push_back(Value::String(e.string()));
			return Value::List(parts);
		}
		if (name == "join") {
			g.argc(1, 64);
			fs::path r = p;
			for (size_t k = 0; k < g.a.size(); k++)
				r /= pathArg(g, k, "part");
			return makePath(r.string());
		}
		if (name == "absolute") { g.argc(0, 0); return makePath(fs::absolute(p).string()); }
		if (name == "normalize") { g.argc(0, 0); return makePath(p.lexically_normal().string()); } // text only: "a/../b" becomes "b"
		if (name == "canonical") { // follows symbolic links; the path must exist
			g.argc(0, 0);
			if (!fs::exists(p, ec))
				throw FileNotFoundError("Cannot find file: " + path, g.l, g.c);
			return makePath(fs::canonical(p).string());
		}
		if (name == "relative") {
			g.argc(1, 1);
			return makePath(p.lexically_relative(pathArg(g, 0, "base")).string());
		}
		if (name == "with_name") {
			g.argc(1, 1);
			return makePath(fs::path(p).replace_filename(pathArg(g, 0, "name")).string());
		}
		if (name == "with_extension") {
			g.argc(1, 1);
			return makePath(fs::path(p).replace_extension(pathArg(g, 0, "extension")).string());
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
				names.push_back(e.path().string());
			std::sort(names.begin(), names.end());
			vector<Value> out2;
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
		if (name == "safe_open") { // SafeOpen(flags..., fail)
			size_t n = 0;
			while (n < g.a.size() && isFlagSet(g.a[n]))
				n++;
			if (g.a.size() - n > 1)
				throw ArgumentError("Path.safe_open() expects *flags and one optional failure value", g.l, g.c);
			Value fail = g.a.size() > n ? g.a[n] : Value::None();
			vector<Value> fl(g.a.begin(), g.a.begin() + n);
			try {
				return fileValue(openFile(path, flagArgs(Args{fl, g.who, g.l, g.c}, 0), g.who, g.l, g.c));
			} catch (const LangError &e) {
				if (e.type == "FileNotFoundError" || e.type == "PermissionError" || e.type == "IOError")
					return fail;
				throw;
			}
		}
	} catch (const fs::filesystem_error &e) {
		ioFail(e.code().value(), "cannot access", e.path1().string(), g.l, g.c);
	}
	throw AttributeError("Path() has no method '" + name + "'", g.l, g.c);
}

ClassObject *pathClass() {
	static std::shared_ptr<ClassObject> cls = [] {
		auto c = std::make_shared<ClassObject>("Path");
		auto add = [&](const string &name, NativeFunc f) { c->methods[name] = ClassObject::MethodInfo{Value::Native(f), AccessLevel::PUBLIC}; };
		static const char *const names[] = {"text", "parent", "name", "stem", "extension", "is_absolute", "parts", "join", "absolute", "normalize", "canonical", "relative",
			"with_name", "with_extension", "exists", "is_file", "is_dir", "is_symlink", "list", "make_dir", "open", "safe_open",
			"size", "permissions", "set_permissions", "add_permissions", "remove_permissions", "modified_time", "set_modified_time", "copy_to", "move_to", "remove"};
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
			static_cast<InstanceObject *>(args[0].ref.get())->fields["p"] = Value::String(rest.empty() ? "." : r.string());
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
			return makePath((fs::path(pathText(args[0])) / pathArg(g, 0, "part")).string());
		});
		add("__r_divide__", [](const vector<Value> &args, int l, int cc) -> Value { // "dir" / path
			vector<Value> rest(args.begin() + 2, args.end());
			Args g{rest, "Path /", l, cc};
			g.argc(1, 1);
			return makePath((fs::path(pathArg(g, 0, "part")) / pathText(args[0])).string());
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
Value handleMethod(XCtx &x) {
	auto *f = static_cast<FileObject *>(x.self.ref.get());
	const string &name = x.m->method;
	Args g{x.a, "file." + name + "()", x.m->line, x.m->col};
	if (!f->isOpen && name != "path" && name != "is_binary" && name != "flags")
		throw FileClosedError("Cannot perform operation on closed file", g.l, g.c);
	auto needRead = [&]() {
		if (!f->canRead)
			throw PermissionError("file was not opened for reading: " + f->path, g.l, g.c).help("open it with Direction.READ or Direction.READ_WRITE");
	};
	auto needWrite = [&]() {
		if (!f->canWrite)
			throw PermissionError("file was not opened for writing: " + f->path, g.l, g.c).help("open it with Direction.WRITE or Direction.READ_WRITE");
	};
	Value out;
	if (name == "size" || name == "modified_time" || name == "permissions" || name == "set_permissions" || name == "add_permissions" || name == "remove_permissions" ||
		 name == "set_modified_time" || name == "copy_to" || name == "move_to" || name == "remove") {
		commonOp(name, f, f->path, g, out);
		return out;
	}
	f->stream.clear();
	auto size = [&]() { f->stream.flush(); return (long long)fs::file_size(f->path); };
	if (name == "path") { g.argc(0, 0); return makePath(f->path); }
	if (name == "is_binary") { g.argc(0, 0); return Value::Bool(f->binary); }
	if (name == "flags") { g.argc(0, 0); return Value::Int(f->flags); }
	if (name == "flush") { g.argc(0, 0); f->stream.flush(); return Value::None(); }
	if (name == "tell") { g.argc(0, 0); return Value::Int((long long)f->stream.tellg()); }
	if (name == "rewind") { g.argc(0, 0); f->stream.seekg(0); f->stream.seekp(0); return Value::None(); }
	if (name == "eof") { g.argc(0, 0); needRead(); return Value::Bool(f->stream.peek() == std::char_traits<char>::eof()); }
	if (name == "seek") {
		g.argc(1, 2);
		long long off = g.i(0, "offset"), whence = g.a.size() == 2 ? g.i(1, "whence") : 0;
		if (whence < 0 || whence > 2)
			throw ValueError("file.seek() whence must be FileStream.Whence.START, CURRENT or END", g.l, g.c);
		long long base = whence == 0 ? 0 : whence == 1 ? (long long)f->stream.tellg() : size();
		if (base + off < 0)
			throw ValueError("file.seek() cannot go before the start of the file (position " + std::to_string(base + off) + ")", g.l, g.c);
		f->stream.seekg(base + off);
		f->stream.seekp(base + off);
		return Value::Int(base + off);
	}
	if (name == "read_line") { // the next line; None at the end
		g.argc(0, 1);
		needRead();
		bool keep = g.a.size() == 1 && g.b(0, "keep");
		string line;
		if (!std::getline(f->stream, line))
			return Value::None();
		bool hadNewline = !f->stream.eof();
		if (!f->binary && !line.empty() && line.back() == '\r')
			line.pop_back();
		if (keep && hadNewline)
			line += "\n";
		return Value::String(line);
	}
	if (name == "read_bytes" || name == "read_raw") { // n bytes (fewer at the end of the file) as a list of ints, or (ReadRaw) as a string of raw bytes: 30 times faster and 16 times smaller; no argument: the rest of the file
		g.argc(0, 1);
		needRead();
		long long left = 0;
		long long here = f->stream.tellg();
		long long total = size();
		left = total > here ? total - here : 0;
		long long n = g.a.size() == 1 ? g.i(0, "count") : left;
		if (n < 0)
			throw ValueError(g.who + " needs a count of 0 or more, got " + std::to_string(n), g.l, g.c);
		if (n > left)
			n = left;
		if (name == "read_bytes")
			x.sizeCap(n, sizeof(Value));
		string buf((size_t)n, '\0');
		f->stream.read(&buf[0], n);
		buf.resize((size_t)f->stream.gcount());
		f->stream.clear();
		if (name == "read_raw")
			return Value::String(buf);
		vector<Value> bytes;
		bytes.reserve(buf.size());
		for (unsigned char ch : buf)
			bytes.push_back(Value::Int(ch));
		return Value::List(bytes);
	}
	if (name == "write_bytes") { // a list or tuple of ints 0..255, or a string (its bytes); returns how many bytes it wrote
		g.argc(1, 1);
		needWrite();
		string buf;
		const Value &d = g.a[0];
		if (d.type == ValueType::STRING)
			buf = d.asString();
		else if (d.type == ValueType::LIST || d.type == ValueType::TUPLE) {
			const auto &el = d.type == ValueType::LIST ? static_cast<ListObject *>(d.ref.get())->elements : static_cast<TupleObject *>(d.ref.get())->elements;
			buf.reserve(el.size());
			for (auto &e : el) {
				if (e.type != ValueType::INT)
					throw TypeError("file.write_bytes() needs ints, got " + nativeTypeName(e) + " in the list", g.l, g.c);
				if (e.iVal < 0 || e.iVal > 255)
					throw ValueError("file.write_bytes() needs bytes between 0 and 255, got " + std::to_string(e.iVal), g.l, g.c);
				buf.push_back((char)(unsigned char)e.iVal);
			}
		} else
			throw TypeError("file.write_bytes() needs a list of ints or a string, got " + nativeTypeName(d), g.l, g.c);
		if (f->append) {
			f->stream.seekp(0, std::ios::end);
		}
		if (!f->stream.write(buf.data(), (std::streamsize)buf.size()))
			throw PermissionError("Failed to write to file", g.l, g.c);
		return Value::Int((long long)buf.size());
	}
	if (name == "truncate") { // cut the file to n bytes (default 0); the position stays where it was
		g.argc(0, 1);
		needWrite();
		long long n = g.a.size() == 1 ? g.i(0, "size") : 0;
		if (n < 0)
			throw ValueError("file.truncate() needs a size of 0 or more, got " + std::to_string(n), g.l, g.c);
		f->stream.flush();
		try {
			fs::resize_file(f->path, (std::uintmax_t)n);
		} catch (const fs::filesystem_error &e) {
			ioFail(e.code().value(), "cannot truncate", f->path, g.l, g.c);
		}
		return Value::None();
	}
	throw InternalError("file method '" + name + "' has no code", g.l, g.c);
}
} // namespace

const XTable &extFileTable() {
	static const XTable t = [] {
		XTable m;
		for (const char *n : {"size", "modified_time", "permissions", "set_permissions", "add_permissions", "remove_permissions", "set_modified_time", "copy_to", "move_to", "remove",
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
	f->stream.flush();
	try {
		return (long long)fs::file_size(f->path);
	} catch (const fs::filesystem_error &e) {
		ioFail(e.code().value(), "cannot access", e.path1().string(), l, c);
	}
}

// `for line in f`: the lines from the current position to the end
Value fileLines(FileObject *f, int l, int c) {
	if (!f->isOpen)
		throw FileClosedError("Cannot perform operation on closed file", l, c);
	if (!f->canRead)
		throw PermissionError("file was not opened for reading: " + f->path, l, c).help("open it with Direction.READ or Direction.READ_WRITE");
	f->stream.clear();
	vector<Value> lines;
	string line;
	while (std::getline(f->stream, line)) {
		if (!f->binary && !line.empty() && line.back() == '\r')
			line.pop_back();
		lines.push_back(Value::String(line));
	}
	f->stream.clear();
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
			if (name == "open") // the old PascalCase names stay as aliases
				exported("Open", Value::Native(f));
			if (name == "safe_open")
				exported("SafeOpen", Value::Native(f));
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
			const string usage = "usage: FileStream.safe_open(path, *flags, fail)";
			if (args.empty())
				throw MissingArgumentError("FileStream.safe_open() is missing the argument 'path'", l, c).help(usage);
			if (args[0].type != ValueType::STRING && !isPath(args[0]))
				throw TypeError("FileStream.safe_open() needs a string or a Path for 'path', got " + nativeTypeName(args[0]), l, c).help(usage);
			// leading flag sets are flags, the one value left over is the failure value
			size_t n = 1;
			while (n < args.size() && isFlagSet(args[n]))
				n++;
			if (args.size() - n > 1)
				throw ArgumentError("safe_open() expects path, *flags and one optional failure value", l, c);
			Value fail = args.size() > n ? args[n] : Value::None();
			string path = pathArg(g, 0, "path");
			try {
				vector<Value> fl(args.begin() + 1, args.begin() + n);
				return fileValue(openFile(path, flagArgs(Args{fl, g.who, l, c}, 0), g.who, l, c));
			} catch (const LangError &e) {
				if (e.type == "FileNotFoundError" || e.type == "PermissionError" || e.type == "IOError")
					return fail;
				throw;
			}
		});
		exported("Mode", makeEnum("Mode", {{"TEXT", F_TEXT}, {"BINARY", F_BINARY}}));
		exported("Direction", makeEnum("Direction", {{"READ", F_READ}, {"WRITE", F_WRITE}, {"READ_WRITE", F_READ | F_WRITE}, {"APPEND", F_APPEND}, {"CREATE", F_CREATE}, {"TRUNCATE", F_TRUNCATE}, {"EXCLUSIVE", F_EXCLUSIVE}}));
		exported("PathOption", makeEnum("PathOption", {{"FOLLOW_SYMLINKS", F_FOLLOW}, {"NO_FOLLOW", F_NOFOLLOW}, {"CREATE_PARENTS", F_PARENTS}}));
		exported("Whence", makeEnum("Whence", {{"START", 0}, {"CURRENT", 1}, {"END", 2}}));
		exported("Permission", makeEnum("Permission", {{"OWNER_READ", 0400}, {"OWNER_WRITE", 0200}, {"OWNER_EXEC", 0100}, {"OWNER_ALL", 0700}, {"GROUP_READ", 040}, {"GROUP_WRITE", 020}, {"GROUP_EXEC", 010}, {"GROUP_ALL", 070}, {"OTHERS_READ", 04}, {"OTHERS_WRITE", 02}, {"OTHERS_EXEC", 01}, {"OTHERS_ALL", 07}, {"ALL", 0777}, {"SETUID", 04000}, {"SETGID", 02000}, {"STICKY", 01000}}));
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
