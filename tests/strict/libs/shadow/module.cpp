// a library that has the name of a built-in module: it wins (tests/strict/libs/run.sh)
#include "ymmlib.hpp"
using namespace ymmlib;
extern "C" void YlangLoadModule(std::shared_ptr<Env> env, const std::vector<std::string> &symbols) {
	Module m(env, symbols, "Csv", "Test library with the name of a built-in module.");
	m.fn("Origin", {}, "str", "Who answers.", [](Args &) { return Value::String("the library"); });
	m.finish();
}
