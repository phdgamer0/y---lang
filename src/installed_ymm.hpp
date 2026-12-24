// Installed pure-y-- libraries (yenv install <name> for a kind "ymm" library): `import "mathx.ymm"` is found in
// <home>/.yenv/lib/ymm/mathx.ymm or <home>/.yenv/lib/ymm/<stem>/mathx.ymm when it is not next to the program.
#pragma once
#include <cstdlib>
#include <filesystem>
#include <string>

// yenv's folder: $YENV_HOME, or .yenv in the home folder (as in yenv itself); "" when neither is known
inline std::string yenvDir() {
	if (const char *y = getenv("YENV_HOME")) if (*y) return y;
	const char *h = getenv("HOME");
	if (!h || !*h) h = getenv("USERPROFILE");
	return h && *h ? std::string(h) + "/.yenv" : "";
}
inline std::string installedYmmPath(const std::string &name) {
	namespace fs = std::filesystem;
	const std::string yenv = yenvDir();
	fs::path p(name);
	if (yenv.empty() || !p.is_relative() || p.has_parent_path()) return "";
	fs::path root = fs::path(yenv) / "lib" / "ymm";
	std::error_code ec;
	for (const fs::path &c : {root / p, root / p.stem() / p})
		if (fs::is_regular_file(c, ec)) return c.string();
	return "";
}
