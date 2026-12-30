// N3: a list of Path / file / Permission objects shown as the VM's println shows it (Interpreter::nativePrint): an object inside a container prints by its `__inspect__`
// (`Path("a")`), else by its `__display__` text.
#include "ylang/strict_rt_files.hpp"
#include "ylang/strict_rt_obj.hpp" // (op_inc / op_dec, which the handles of the core part need)
#include "ylang/objects.hpp"
#include <sstream>
#include <unordered_set>

namespace ys {
std::string show_in_list(const V &v) {
	const Value &x = *static_cast<const Value *>(v.p);
	Inspector insp = [&](const Value &o) -> std::string {
		std::string res;
		if (instanceInspectHook && instanceInspectHook(o, res)) return res;
		if (instanceTextHook && instanceTextHook(o, res)) return res;
		return std::string();
	};
	std::ostringstream cap;
	std::streambuf *real = std::cout.rdbuf(cap.rdbuf());
	struct Restore { std::streambuf *b; ~Restore() { std::cout.rdbuf(b); } } restore{real};
	std::unordered_set<const HeapObject *> seen;
	printValue(x, seen, false, &insp);
	return cap.str();
}
}
