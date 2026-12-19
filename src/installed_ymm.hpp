// Installed pure-y-- libraries (yenv install <name> for a kind "ymm" library): `import "mathx.ymm"` is found in
// <home>/.yenv/lib/ymm/mathx.ymm or <home>/.yenv/lib/ymm/<stem>/mathx.ymm when it is not next to the program.
#pragma once
#include <cstdlib>
#include <filesystem>
#include <string>

inline std::string installedYmmPath(const std::string &name) {
	namespace fs = std::filesystem;
	const char *home = getenv("HOME") ? getenv("HOME") : getenv("USERPROFILE");
	fs::path p(name);
	if (!home || !p.is_relative() || p.has_parent_path()) return "";
	fs::path root = fs::path(home) / ".yenv" / "lib" / "ymm";
	std::error_code ec;
	for (const fs::path &c : {root / p, root / p.stem() / p})
		if (fs::is_regular_file(c, ec)) return c.string();
	return "";
}
