// Lumen extension, part of LumenExt.cpp: Diagnostics: breadcrumbs, the crash report and the log file.
// (LumenExt.cpp includes its parts in order, as one source file: each part uses what the parts before it define.)

// ------------------------------------------------------------------ breadcrumbs
// Lumen writes no files unless the game asks: "Create crash report" (written only at a crash) and "Create log file"
// (written once, when called). Breadcrumbs (the steps of risky paths) are kept in memory for both.
static const std::string kBuildId = std::string(__DATE__) + " " + __TIME__;
static std::deque<std::string> g_recent;     // the last breadcrumbs, for crash reports and log files
static void crumb(const std::string& msg) {
	g_recent.push_back(msg);
	if (g_recent.size() > 60) g_recent.pop_front();
}

// ------------------------------------------------------------------ error messages
// Every error and warning goes through here: LastErrorMessage$ gives the last one, and with the property "Send errors to
// output window" each goes to the Output window of Fusion 2.5+'s debugger too. There each message shows once per frame
// start and event: an event that fails 60 times a second would bury everything else. (key: what counts as the same message, where
// its text holds numbers that change.)
static constexpr std::size_t kMostSent = 200;

// While it exists, Lumen works on its own (Handle, Display): Fusion may still name the event it ran last, which is not to
// blame for what goes wrong here.
struct OutsideEvents {
	LumenState& S; const bool was;
	explicit OutsideEvents(LumenState& s) : S(s), was(s.outsideEvents) { S.outsideEvents = true; }
	~OutsideEvents() { S.outsideEvents = was; }
	OutsideEvents(const OutsideEvents&) = delete; OutsideEvents& operator=(const OutsideEvents&) = delete;
};

// "Event 42: " when one of the game's events is running, else nothing.
static std::string eventPrefix(const LumenState& S) {
	if (S.outsideEvents || !S.ext) return std::string();
	const int n = DarkEdif::GetCurrentFusionEventNum(S.ext);
	return n > 0 && n < 0xFFFF ? "Event " + std::to_string(n) + ": " : std::string();   // (-1, or 65535 as 16 bits: none)
}

static void report(LumenState& S, const std::string& msg, const std::string& key = std::string()) {
	S.lastError = msg;
	if (!S.sendErrors || S.sentErrors.size() > kMostSent) return;
	const std::string event = eventPrefix(S);
	if (!S.sentErrors.insert(event + (key.empty() ? msg : key)).second) return;
	S.toSend.push_back(S.sentErrors.size() > kMostSent ? "Many different errors: no more are sent until the frame starts again" : event + msg);
}

// Sends what waits, from Handle: never in the middle of a drawing step. Fusion's debugger is only there with Run
// application and Run frame: DarkEdif's CF25PlusLog does nothing in a built game, or without Fusion 2.5+.
static void sendErrors(Extension& e, LumenState& S) {
	for (const std::string& m : S.toSend) {
		const std::string line = "Lumen: " + m.substr(0, 900);      // (DarkEdif's buffer holds 1023 characters)
		e.FusionDebugger.CF25PlusLog(L"%s", (const TCHAR*)std::wstring(line.begin(), line.end()).c_str());
	}
	S.toSend.clear();
}

// ------------------------------------------------------------------ crash report and log file
// "Create crash report" sets a path and asks Windows to call Lumen when the program crashes (any part of it: the report
// says which DLL). Nothing is written before that. At the crash, the report text is already in memory (refreshed about
// once a second while armed), so the handler only writes it out with plain Windows calls, then a minidump next to it
// (.dmp), then hands the crash on to whatever handler was there before. Crashes that cannot be caught this way: stack
// overflow in some cases, heavy memory corruption, a hung graphics driver, the process being killed.
static std::wstring g_crashPath, g_dumpPath;   // set by Create crash report; empty = not armed
static char g_crashSnap[2][32768];             // report text, double-buffered: the handler reads the one not being written
static volatile long g_crashSnapIdx = 0;
static std::chrono::steady_clock::time_point g_crashSnapAt{};
#ifdef _WIN32
typedef BOOL (WINAPI* MiniDumpWriteDumpFn)(HANDLE, DWORD, HANDLE, MINIDUMP_TYPE, PMINIDUMP_EXCEPTION_INFORMATION, PMINIDUMP_USER_STREAM_INFORMATION, PMINIDUMP_CALLBACK_INFORMATION);
static MiniDumpWriteDumpFn g_miniDump = nullptr;
static LPTOP_LEVEL_EXCEPTION_FILTER g_prevFilter = nullptr;
static bool g_filterSet = false;
static LONG WINAPI lumenCrashFilter(EXCEPTION_POINTERS* ep) {
	static volatile LONG once = 0;
	if (InterlockedExchange(&once, 1) == 0 && !g_crashPath.empty()) {
		char head[1400];
		const void* addr = ep && ep->ExceptionRecord ? ep->ExceptionRecord->ExceptionAddress : nullptr;
		const DWORD code = ep && ep->ExceptionRecord ? ep->ExceptionRecord->ExceptionCode : 0;
		HMODULE mod = nullptr; char modName[MAX_PATH] = "unknown";
		if (addr && GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)addr, &mod) && mod)
			GetModuleFileNameA(mod, modName, MAX_PATH);
		const unsigned long long off = mod ? (unsigned long long)((const char*)addr - (const char*)mod) : 0;
		const int n = wsprintfA(head, "Lumen crash report\r\nException 0x%08lX at %p in %s (offset 0x%I64X)\r\nThread %lu\r\n\r\n",
			(unsigned long)code, addr, modName, off, GetCurrentThreadId());
		HANDLE h = CreateFileW(g_crashPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (h != INVALID_HANDLE_VALUE) {
			DWORD w = 0;
			WriteFile(h, head, (DWORD)n, &w, nullptr);
			const char* snap = g_crashSnap[g_crashSnapIdx & 1];
			WriteFile(h, snap, (DWORD)lstrlenA(snap), &w, nullptr);
			CloseHandle(h);
		}
		if (g_miniDump) {
			HANDLE d = CreateFileW(g_dumpPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
			if (d != INVALID_HANDLE_VALUE) {
				MINIDUMP_EXCEPTION_INFORMATION mei = { GetCurrentThreadId(), ep, FALSE };
				g_miniDump(GetCurrentProcess(), GetCurrentProcessId(), d, (MINIDUMP_TYPE)(MiniDumpNormal | MiniDumpWithIndirectlyReferencedMemory | MiniDumpWithThreadInfo),
					ep ? &mei : nullptr, nullptr, nullptr);
				CloseHandle(d);
			}
		}
	}
	return g_prevFilter ? g_prevFilter(ep) : EXCEPTION_CONTINUE_SEARCH;
}
// When Lumen's DLL is unloaded (its statics are destroyed), the handler before Lumen's is put back: Windows would
// otherwise call into unloaded code at a later crash.
static struct CrashFilterRestore {
	~CrashFilterRestore() {
		if (!g_filterSet) return;
		const LPTOP_LEVEL_EXCEPTION_FILTER now = SetUnhandledExceptionFilter(g_prevFilter);
		if (now != lumenCrashFilter) SetUnhandledExceptionFilter(now);   // another one was set after Lumen's: left in place
		g_filterSet = false;
	}
} g_crashFilterRestore;
#endif
// A path as plain text for messages ('?' for other letters). Not std::filesystem's path::string(): on Windows it throws
// for letters outside the system's code page, and nothing would catch that.
static std::string ascii(const TCHAR* t) { std::string o; if (t) for (; *t; ++t) o += (*t > 0 && *t < 128) ? (char)*t : '?'; return o; }
// Lumen's state as text: DebugInformation, the memory by part, the recent steps and the last error.
static std::string debugText(LumenState& S);      // (LumenExt_Events.inl)
static std::string memoryText(LumenState& S);
static std::string stateText(LumenState& S, const char* nl) {
	std::string steps; for (const auto& l : g_recent) steps += std::string("  ") + l + nl;
	return std::string("Lumen build ") + kBuildId + nl + nl + "DebugInformation:" + nl + debugText(S) + nl + nl + memoryText(S) + nl + nl +
		"Recent steps:" + nl + steps + nl + "Last error: " + S.lastError + nl;
}
// The report text kept ready for a crash: Lumen's state now, and its recent steps.
static void refreshCrashSnapshot(LumenState& S, bool force) {
	if (g_crashPath.empty()) return;
	const auto now = std::chrono::steady_clock::now();
	if (!force && std::chrono::duration<double>(now - g_crashSnapAt).count() < 1.0) return;
	g_crashSnapAt = now;
	const std::string t = stateText(S, "\r\n");
	const long next = (g_crashSnapIdx + 1) & 1;
	char* dst = g_crashSnap[next];
	const size_t len = (std::min)(t.size(), sizeof g_crashSnap[0] - 1);
	std::memcpy(dst, t.data(), len); dst[len] = 0;
	g_crashSnapIdx = next;                       // the handler now reads the new text
}
