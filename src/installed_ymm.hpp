// Installed pure-y-- libraries (yenv install <name> for a kind "ymm" library): `import "mathx.ymm"` is found in
// <home>/.yenv/lib/ymm/mathx.ymm or <home>/.yenv/lib/ymm/<stem>/mathx.ymm when it is not next to the program.
#pragma once
#include <cstdlib>
#include <filesystem>
#include <string>

// yenv's folder: $YENV_HOME, or .yenv in the home folder (as in yenv itself); "" when neither is known
inline std::string yenvDir() {
	if (const char *y = getenv("YENV_HOME")) if (*y) return y;
#ifdef _WIN32
	const char *first = "USERPROFILE", *second = "HOME"; // Git Bash sets HOME, which may be another folder
#else
	const char *first = "HOME", *second = "USERPROFILE";
#endif
	const char *h = getenv(first);
	if (!h || !*h) h = getenv(second);
	return h && *h ? std::string(h) + "/.yenv" : "";
}
// the file of the running program: ymm itself or a native program. argv[0] is only its name when the shell found it on PATH
std::filesystem::path selfPath();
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
