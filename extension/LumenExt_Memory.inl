// Lumen extension, part of LumenExt.cpp: Breadcrumbs, the method memory file (which drawing method worked on this machine), disk write counts.
// (LumenExt.cpp includes its parts in order, as one source file: each part uses what the parts before it define.)

// ------------------------------------------------------------------ breadcrumbs and method memory
// Lumen writes no files unless the game asks: "Create crash report" (written only at a crash) and "Create log file"
// (written once, when called). Breadcrumbs (the steps of risky paths) are kept in memory for both.
// The older always-on files below are off: their properties were removed (the Direct3D 11 path proved reliable), and
// only the hidden debug actions "Set fall back after a crash" / "Set write log files" turn them on:
//  - "Write log files": Lumen-debug-<game>.log, the first steps of every risky path (bounded to 80 lines per run). A hard
//    crash shows no message; the LAST line is the step that crashed. The run before is kept as Lumen-debug-<game>-previous.log.
//  - "Fall back after a crash": Lumen-method-<game>.txt, which drawing method was tried and which was confirmed, so a
//    method that crashed is skipped on the next start.
// Nothing else is written to disk.
static std::string g_fileTag;              // "-<game name>" (letters, digits, - and _), or "" before the name is known
static bool g_logFiles = false, g_crashMemory = false;
static std::filesystem::path tempDir() {
#ifdef _WIN32
	wchar_t b[MAX_PATH + 2] = { 0 };
	const DWORD n = GetTempPathW(MAX_PATH, b);
	return std::filesystem::path(std::wstring(b, n));
#else
	const char* t = std::getenv("TMPDIR");
	return std::filesystem::path(t ? t : "/tmp");
#endif
}
static std::filesystem::path methodFile() { return tempDir() / ("Lumen-method" + g_fileTag + ".txt"); }
static std::filesystem::path logFile(bool previous) { return tempDir() / ("Lumen-debug" + g_fileTag + (previous ? "-previous" : "") + ".log"); }
#ifdef _WIN32
// The game's name as a file name part: letters and digits kept, anything else becomes '_', at most 40 characters.
static void setFileTag(const std::wstring& name) {
	std::string t;
	for (wchar_t c : name) {
		if (t.size() >= 40) break;
		const bool keep = (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9') || c == L'-' || c == L'_';
		t += keep ? (char)c : '_';
	}
	while (!t.empty() && t.back() == '_') t.pop_back();
	g_fileTag = t.empty() ? std::string() : "-" + t;
}
#endif
// Everything Lumen writes to disk is counted here (DebugInformation "disk", and a warning when it is more than it should be).
static std::uint64_t g_diskBytes = 0, g_diskWrites = 0;
static void diskWrote(std::uint64_t bytes) { g_diskBytes += bytes; ++g_diskWrites; }
#ifdef LUMEN_MOCK_DIRECT
void lumenTestFiles(bool on) { g_crashMemory = g_logFiles = on; }   // tests of the old always-on files
#endif
static std::deque<std::string> g_recent;     // the last breadcrumbs, for crash reports and log files
static void crumb(const std::string& msg) {
	g_recent.push_back(msg);
	if (g_recent.size() > 60) g_recent.pop_front();
	static int n = 0;
	if (!g_logFiles || n >= 80) return;
	if (n == 0) {                                    // keep the previous run's log: it is the one that shows a crash
		std::error_code ec;
		const auto size = std::filesystem::file_size(logFile(false), ec);
		if (!ec) {
			std::filesystem::copy_file(logFile(false), logFile(true), std::filesystem::copy_options::overwrite_existing, ec);
			if (!ec) diskWrote(size);
		}
	}
	std::ofstream f(logFile(false), n == 0 ? std::ios::trunc : std::ios::app);
	if (f) { f << msg << "\n"; f.flush(); ++n; diskWrote(msg.size() + 1); }
}

// Method numbers are stored in the method file, so they stay: 3 was the PNG texture method, removed (it rewrote a file in the
// temp folder whenever the lighting changed).
enum { M_ALPHA_LOCK = 0, M_ALPHA_SURFACE = 1, M_RECTS = 2, M_RETIRED_PNG = 3, M_DIRECT = 4, M_GPU = 5, M_COUNT = 6 };
static const char* methodName(int m) {
	return m == M_ALPHA_LOCK ? "alpha lock" : m == M_ALPHA_SURFACE ? "alpha surface" : m == M_RECTS ? "rectangles" : m == M_DIRECT ? "direct" : m == M_GPU ? "gpu" : "unset";
}
static const std::string kBuildId = std::string(__DATE__) + " " + __TIME__;   // a new build forgets old verdicts

// The method file starts with "build <id>"; a different build (or a missing header) starts it again. The first access of a
// run also compacts it to the verdicts that matter (per method: confirmed, or tried and never confirmed = crashed), so it
// does not grow from run to run.
static void ensureStateHeader() {
	static std::filesystem::path compacted;          // the file already compacted in this run
	const std::filesystem::path path = methodFile();
	std::vector<std::string> lines;
	{
		std::ifstream f(path);
		std::string line;
		while (std::getline(f, line)) lines.push_back(line);
	}
	if (lines.empty() || lines[0] != "build " + kBuildId) {
		std::ofstream o(path, std::ios::trunc);
		if (o) { o << "build " << kBuildId << "\n"; diskWrote(kBuildId.size() + 7); }
		compacted = path;
		return;
	}
	if (compacted == path) return;
	compacted = path;
	enum { NONE, TRIED, OK };
	int st[M_COUNT] = { NONE }; bool ok[M_COUNT] = { false };
	int shape = NONE; bool shapeOk = false;
	int gst[2] = { NONE, NONE }; bool gok[2] = { false, false };
	static const char* guards[2] = { "ext", "anim" };
	for (size_t i = 1; i < lines.size(); ++i) {
		const std::string& l = lines[i];
		bool done = false;
		for (int g = 0; g < 2 && !done; ++g) {
			const std::string n = guards[g];
			if (l == n + " tried") { gst[g] = TRIED; done = true; }
			else if (l == n + " ok") { gok[g] = true; done = true; }
			else if (l == n + " clean") { gst[g] = NONE; done = true; }
		}
		if (done) continue;
		if (l == "shape tried") shape = TRIED;
		else if (l == "shape ok") shapeOk = true;
		else if (l == "shape clean") shape = NONE;
		else {
			char w[16] = { 0 }; int m = -1;
			if (std::sscanf(l.c_str(), "%15s %d", w, &m) == 2 && m >= 0 && m < M_COUNT) {
				const std::string ws(w);
				if (ws == "tried") st[m] = TRIED; else if (ws == "ok") ok[m] = true; else if (ws == "clean") st[m] = NONE;
			}
		}
	}
	std::string text = "build " + kBuildId + "\n";
	for (int m = 0; m < M_COUNT; ++m) { if (ok[m]) text += "ok " + std::to_string(m) + "\n"; else if (st[m] == TRIED) text += "tried " + std::to_string(m) + "\n"; }
	if (shapeOk) text += "shape ok\n"; else if (shape == TRIED) text += "shape tried\n";
	for (int g = 0; g < 2; ++g) { if (gok[g]) text += std::string(guards[g]) + " ok\n"; else if (gst[g] == TRIED) text += std::string(guards[g]) + " tried\n"; }
	std::ofstream o(path, std::ios::trunc);
	if (o) { o << text; diskWrote(text.size()); }
}
static void markMethod(const char* what, int m) {
	if (!g_crashMemory) return;
	ensureStateHeader();
	std::ofstream f(methodFile(), std::ios::app);
	if (f) { const std::string l = std::string(what) + " " + std::to_string(m) + "\n"; f << l; f.flush(); diskWrote(l.size()); }
}
// Shadow-shape extraction reads Fusion's image bank and mask generator: unverified code, so it is guarded the same way as
// the drawing methods: "shape tried" is written before the first use and "shape ok" after the first complete draw. A tried
// but unconfirmed shape feature means the app died while using it, and shapes stay off (boxes are used instead).
// A method that reported its failure (no crash): the reason, for DebugInformation of later runs, and "clean", so the next start
// tries it again (it may work in another display mode).
static void markFailed(const char* name, int m, const std::string& why) {
	if (!g_crashMemory) return;
	ensureStateHeader();
	std::ofstream f(methodFile(), std::ios::app);
	if (f) { const std::string l = std::string(name) + " failed: " + why + "\nclean " + std::to_string(m) + "\n"; f << l; f.flush(); diskWrote(l.size()); }
}
// The same guard for other new code that reads Fusion's internals: "ext" (other extensions' collision masks) and "anim"
// (animation tables for light images). "<name> tried" before the first use, "<name> ok" after it worked, "<name> clean"
// on a normal end; tried without ok or clean = the app died while using it, and the feature stays off.
static bool guardDisabled(const char* name) {
	if (!g_crashMemory) return false;
	ensureStateHeader();
	std::ifstream f(methodFile());
	const std::string t = std::string(name) + " tried", o = std::string(name) + " ok", c = std::string(name) + " clean";
	std::string line; bool tried = false, ok = false;
	while (std::getline(f, line)) { if (line == t) tried = true; else if (line == o) ok = true; else if (line == c) tried = false; }
	return tried && !ok;
}
static void markGuard(const char* name, const char* what) {
	if (!g_crashMemory) return;
	ensureStateHeader();
	std::ofstream f(methodFile(), std::ios::app);
	if (f) { const std::string l = std::string(name) + " " + what + "\n"; f << l; f.flush(); diskWrote(l.size()); }
}
static bool shapeDisabledByFile() {
	if (!g_crashMemory) return false;
	ensureStateHeader();
	std::ifstream f(methodFile());
	std::string line; bool tried = false, ok = false;
	// "shape clean": a run that tried shapes ended normally before confirming them (closed quickly): not a crash.
	while (std::getline(f, line)) { if (line == "shape tried") tried = true; else if (line == "shape ok") ok = true; else if (line == "shape clean") tried = false; }
	return tried && !ok;
}
static void markShape(const char* what) {
	if (!g_crashMemory) return;
	ensureStateHeader();
	std::ofstream f(methodFile(), std::ios::app);
	if (f) { const std::string l = std::string("shape ") + what + "\n"; f << l; f.flush(); diskWrote(l.size()); }
}
// A method is "bad" when it was tried but never confirmed (the app died while using it).
static std::string g_directHistory, g_gpuHistory;              // what earlier runs of this build said about the direct method (DebugInformation)
// excluded: bit N set = method N failed earlier in this run and must not be chosen again, even if a file says it worked
// (the GPU method is confirmed in Direct3D 11 but fails in other display modes).
static int chooseMethod(unsigned excluded = 0) {
	bool tried[M_COUNT] = { false }, ok[M_COUNT] = { false };
	std::string directFailed, gpuFailed;
	if (g_crashMemory) {
		ensureStateHeader();
		std::ifstream f(methodFile());
		std::string line;
		std::getline(f, line);                                   // header
		while (std::getline(f, line)) {
			if (line.rfind("direct failed: ", 0) == 0) { directFailed = line.substr(15); continue; }
			if (line.rfind("gpu failed: ", 0) == 0) { gpuFailed = line.substr(12); continue; }
			char w[16] = { 0 }; int m = -1;
			if (std::sscanf(line.c_str(), "%15s %d", w, &m) == 2 && m >= 0 && m < M_COUNT) {
				// "clean N": method N reported its failure without crashing (e.g. the GPU method outside Direct3D 11). That
				// depends on the display mode of that run, so the next run may try it again.
				if (std::string(w) == "clean") { tried[m] = false; if (m == M_GPU) gpuFailed.clear(); if (m == M_DIRECT) directFailed.clear(); }
				else if (std::string(w) == "tried") tried[m] = true;
				else if (std::string(w) == "ok") ok[m] = true;
			}
		}
	}
	// Preference order: the GPU method (Direct3D 11 shader), then direct (pixels written into a memory surface and blitted
	// into a texture), then rectangles (needs no alpha at all), then the two alpha-plane writers, which crashed or raised
	// "Unexpected depth 8" on the tested SDK build and stay available through the debug action.
	static const int order[] = { M_GPU, M_DIRECT, M_RECTS, M_ALPHA_LOCK, M_ALPHA_SURFACE };
	const int nOrder = (int)(sizeof order / sizeof order[0]);
	int pick = -1;
	// The first method in order that is confirmed or not tried yet: a method that only failed cleanly in another display mode
	// (the GPU method in a Standard-mode run) gets its turn again before a slower confirmed one.
	for (int i = 0; i < nOrder && pick < 0; ++i)
		if ((ok[order[i]] || !tried[order[i]]) && !(excluded & (1u << order[i]))) pick = order[i];
	if (pick < 0) pick = M_RECTS;                                                           // everything died: most conservative
	if (pick != M_GPU && tried[M_GPU] && !ok[M_GPU])
		g_gpuHistory = gpuFailed.empty() ? "skipped: an earlier run stopped while using it (see Lumen-debug-previous.log)"
		                                 : "skipped: an earlier run reported " + gpuFailed;
	if (pick != M_DIRECT && tried[M_DIRECT] && !ok[M_DIRECT])
		g_directHistory = directFailed.empty() ? "skipped: an earlier run stopped while using it (see Lumen-debug-previous.log)"
		                                      : "skipped: an earlier run reported " + directFailed;
	crumb(std::string("method: chose ") + methodName(pick));
	markMethod("tried", pick);
	return pick;
}
