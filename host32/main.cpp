// VazBridge32.exe - 32-bit helper process that runs the original VAZ Modular
// engine (VazModCore.dll) and talks to the 64-bit VST3 plugin over shared memory.
//
// Usage: VazBridge32.exe <instance-id> <parent-pid>
//
// The original VST2 stubs (VAZModularVSTi.dll etc.) only read
// HKLM\SOFTWARE\VAZ\Modular\ApplicationDir, load <dir>\VazModCore.dll and call
//   AEffect* __stdcall CreateVAZModVST(audioMasterCallback, int mode)
// with mode 0 (instrument), 1 (effect) or 3 (32 outputs). We do the same thing
// directly, so one bridge executable serves every variant.

#ifndef UNICODE
#define UNICODE
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <ole2.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>

#include "../common/vb_ipc.h"
#include "../common/vst2abi.h"

typedef AEffect*(__stdcall* CreateVAZModVSTProc)(AudioMasterCallback, int32_t);

static const UINT WM_VB_CMD = WM_APP + 1;
static const UINT_PTR IDLE_TIMER = 1;

static HINSTANCE g_inst;
static VBShared* g_shm;
static HANDLE g_evProc, g_evProcDone, g_evCmd, g_evCmdDone, g_parent;
static HWND g_msgWnd, g_container;
static AEffect* g_eff;
static HMODULE g_core;
static CRITICAL_SECTION g_procLock;
static DWORD g_audioThreadId;
static volatile LONG g_quit;
static double g_sampleRate = 44100.0;
static int32_t g_blockSize = 512;
static VstTimeInfo g_timeInfo;
static char g_vazDirA[MAX_PATH];
static std::wstring g_vazDir;
static std::vector<uint8_t> g_chunkIn;
static int g_editW, g_editH;
static bool g_inResize;
static bool g_overlay;    // editor shown in a DPI-scaled overlay window
static double g_zoom = 1; // DAW pixels per VAZ pixel
static FILE* g_log;

static void logf(const char* fmt, ...)
{
	if (!g_log)
		return;
	va_list ap;
	va_start(ap, fmt);
	vfprintf(g_log, fmt, ap);
	va_end(ap);
	fputc('\n', g_log);
	fflush(g_log);
}

static void fail(const char* msg)
{
	logf("FATAL: %s", msg);
	if (g_shm)
	{
		lstrcpynA(g_shm->errorText, msg, sizeof(g_shm->errorText));
		g_shm->hostReady = -1;
	}
}

// ---------------------------------------------------------------------------
// Locating the VAZ Modular installation
// ---------------------------------------------------------------------------
static std::wstring exeDir()
{
	wchar_t p[MAX_PATH];
	GetModuleFileNameW(nullptr, p, MAX_PATH);
	wchar_t* s = wcsrchr(p, L'\\');
	if (s)
		*s = 0;
	return p;
}

static bool fileExists(const std::wstring& p)
{
	DWORD a = GetFileAttributesW(p.c_str());
	return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

static std::wstring regDir(HKEY root)
{
	wchar_t buf[MAX_PATH] = {};
	DWORD size = sizeof(buf);
	if (RegGetValueW(root, L"SOFTWARE\\VAZ\\Modular", L"ApplicationDir", RRF_RT_REG_SZ, nullptr,
	                 buf, &size) == ERROR_SUCCESS)
		return buf;
	return L"";
}

static std::wstring settingsValue(const wchar_t* section, const wchar_t* key);

static std::wstring findVazDir()
{
	// 1. VazBridge.ini (%APPDATA%\VazBridge\ or next to this exe):
	//    [VAZ] Dir=C:\Program Files (x86)\VAZ Modular
	std::vector<std::wstring> candidates;
	std::wstring iniDir = settingsValue(L"VAZ", L"Dir");
	if (!iniDir.empty())
		candidates.push_back(iniDir);
	// 2. Registry written by the original installer (32-bit view => WOW6432Node)
	candidates.push_back(regDir(HKEY_LOCAL_MACHINE));
	candidates.push_back(regDir(HKEY_CURRENT_USER));
	// 3. Default install locations
	candidates.push_back(L"C:\\Program Files (x86)\\VAZ Modular");
	candidates.push_back(L"C:\\Program Files\\VAZ Modular");
	for (auto& c : candidates)
	{
		if (c.empty())
			continue;
		while (!c.empty() && (c.back() == L'\\' || c.back() == L'/'))
			c.pop_back();
		if (fileExists(c + L"\\VazModCore.dll"))
			return c;
	}
	return L"";
}

// ---------------------------------------------------------------------------
// audioMaster callback presented to VAZ Modular
// ---------------------------------------------------------------------------
static intptr_t VST2CALL audioMaster(AEffect*, int32_t op, int32_t index, intptr_t value, void* ptr,
                                     float opt)
{
	switch (op)
	{
		case audioMasterVersion: return 2400;
		case audioMasterCurrentId: return g_eff ? g_eff->uniqueID : 0;
		case audioMasterIdle: return 0;
		case audioMasterWantMidi: return 1;
		case audioMasterGetTime:
		{
			const VBTime& t = g_shm->audio.time;
			memset(&g_timeInfo, 0, sizeof(g_timeInfo));
			g_timeInfo.samplePos = t.samplePos;
			g_timeInfo.sampleRate = t.sampleRate > 0 ? t.sampleRate : g_sampleRate;
			g_timeInfo.ppqPos = t.ppqPos;
			g_timeInfo.tempo = t.tempo > 0 ? t.tempo : 120.0;
			g_timeInfo.barStartPos = t.barStartPos;
			g_timeInfo.cycleStartPos = t.cycleStartPos;
			g_timeInfo.cycleEndPos = t.cycleEndPos;
			g_timeInfo.timeSigNumerator = t.timeSigNum > 0 ? t.timeSigNum : 4;
			g_timeInfo.timeSigDenominator = t.timeSigDen > 0 ? t.timeSigDen : 4;
			g_timeInfo.flags = t.vstFlags;
			return (intptr_t)&g_timeInfo;
		}
		case audioMasterAutomate:
		{
			VBAutoRing& r = g_shm->autoRing;
			int32_t w = r.writePos;
			int32_t next = (w + 1) % VB_AUTO_RING;
			if (next != r.readPos)
			{
				r.items[w].index = index;
				r.items[w].value = opt;
				MemoryBarrier();
				r.writePos = next;
			}
			return 1;
		}
		case audioMasterSizeWindow:
		{
			if (g_inResize || (index == g_editW && (int)value == g_editH))
				return 1;
			g_editW = index;
			g_editH = (int)value;
			if (g_container && !g_overlay)
			{
				// Embedded: resize right away. Zoomed overlay: the overlay follows
				// the plugin view once the DAW has resized it.
				g_inResize = true;
				SetWindowPos(g_container, nullptr, 0, 0, g_editW, g_editH,
				             SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOMOVE);
				g_inResize = false;
			}
			// Report in DAW coordinates (logical VAZ pixels x zoom factor).
			g_shm->sizeReqW = (int32_t)(g_editW * g_zoom + 0.5);
			g_shm->sizeReqH = (int32_t)(g_editH * g_zoom + 0.5);
			InterlockedIncrement((volatile LONG*)&g_shm->sizeReqSeq);
			return 1;
		}
		case audioMasterGetSampleRate: return (intptr_t)g_sampleRate;
		case audioMasterGetBlockSize: return g_blockSize;
		case audioMasterGetInputLatency:
		case audioMasterGetOutputLatency: return 0;
		case audioMasterGetCurrentProcessLevel:
			return GetCurrentThreadId() == g_audioThreadId ? 2 : 1;
		case audioMasterGetAutomationState: return 1;
		case audioMasterGetVendorString:
			if (ptr)
				strcpy((char*)ptr, "VazBridge");
			return 1;
		case audioMasterGetProductString:
			if (ptr)
				strcpy((char*)ptr, "VazBridge VST3");
			return 1;
		case audioMasterGetVendorVersion: return 1000;
		case audioMasterGetLanguage: return 1;
		case audioMasterGetDirectory: return (intptr_t)g_vazDirA;
		case audioMasterUpdateDisplay:
		case audioMasterBeginEdit:
		case audioMasterEndEdit: return 1;
		case audioMasterCanDo:
		{
			if (!ptr)
				return 0;
			static const char* yes[] = {"sendVstEvents", "sendVstMidiEvent", "sendVstTimeInfo",
			                            "receiveVstEvents", "receiveVstMidiEvent", "sizeWindow",
			                            "supplyIdle", nullptr};
			for (int i = 0; yes[i]; ++i)
				if (!strcmp((const char*)ptr, yes[i]))
					return 1;
			return 0;
		}
		default: return 0;
	}
}

// ---------------------------------------------------------------------------
// Audio thread
// ---------------------------------------------------------------------------
static DWORD WINAPI audioThread(void*)
{
	g_audioThreadId = GetCurrentThreadId();
	SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
	if (HMODULE avrt = LoadLibraryW(L"avrt.dll"))
	{
		typedef HANDLE(WINAPI * AvSet)(LPCWSTR, LPDWORD);
		if (auto fn = (AvSet)GetProcAddress(avrt, "AvSetMmThreadCharacteristicsW"))
		{
			DWORD idx = 0;
			fn(L"Pro Audio", &idx);
		}
	}

	static float scratchIn[VB_MAX_BLOCK];
	static std::vector<float> scratchOut;
	static VstMidiEvent midi[VB_MAX_EVENTS];
	struct
	{
		int32_t numEvents;
		intptr_t reserved;
		VstEvent* events[VB_MAX_EVENTS];
	} evs;

	while (!g_quit)
	{
		if (WaitForSingleObject(g_evProc, 500) != WAIT_OBJECT_0)
			continue;
		if (g_quit)
			break;
		VBAudio& a = g_shm->audio;
		const int32_t seq = a.seq;
		const int32_t frames = a.numFrames < 0 ? 0 : (a.numFrames > VB_MAX_BLOCK ? VB_MAX_BLOCK : a.numFrames);
		const int nOut = g_eff ? g_eff->numOutputs : 0;
		const int nIn = g_eff ? g_eff->numInputs : 0;

		if (g_eff && TryEnterCriticalSection(&g_procLock))
		{
			for (int i = 0; i < a.numParamChanges && i < VB_MAX_PARAM_CHANGES; ++i)
				if (a.params[i].index >= 0 && a.params[i].index < g_eff->numParams)
					g_eff->setParameter(g_eff, a.params[i].index, a.params[i].value);

			int n = a.numEvents > VB_MAX_EVENTS ? VB_MAX_EVENTS : a.numEvents;
			if (n > 0)
			{
				for (int i = 0; i < n; ++i)
				{
					memset(&midi[i], 0, sizeof(VstMidiEvent));
					midi[i].type = kVstMidiType;
					midi[i].byteSize = sizeof(VstMidiEvent);
					midi[i].deltaFrames = a.events[i].deltaFrames;
					memcpy(midi[i].midiData, a.events[i].bytes, 3);
					evs.events[i] = (VstEvent*)&midi[i];
				}
				evs.numEvents = n;
				evs.reserved = 0;
				g_eff->dispatcher(g_eff, effProcessEvents, 0, 0, &evs, 0.f);
			}

			if ((int)scratchOut.size() < (nOut > VB_MAX_OUTPUTS ? nOut - VB_MAX_OUTPUTS : 0) * VB_MAX_BLOCK)
				scratchOut.resize((nOut - VB_MAX_OUTPUTS) * VB_MAX_BLOCK);
			float* ins[64];
			float* outs[64];
			for (int i = 0; i < nIn && i < 64; ++i)
				ins[i] = i < VB_MAX_INPUTS ? a.in[i] : (memset(scratchIn, 0, sizeof(scratchIn)), scratchIn);
			for (int i = 0; i < nOut && i < 64; ++i)
				outs[i] = i < VB_MAX_OUTPUTS ? a.out[i] : &scratchOut[(i - VB_MAX_OUTPUTS) * VB_MAX_BLOCK];

			if (g_eff->flags & effFlagsCanReplacing)
				g_eff->processReplacing(g_eff, ins, outs, frames);
			else
			{
				for (int i = 0; i < nOut && i < 64; ++i)
					memset(outs[i], 0, frames * sizeof(float));
				g_eff->process(g_eff, ins, outs, frames);
			}
			LeaveCriticalSection(&g_procLock);
		}
		else
		{
			// Busy loading a patch etc.: output silence for this block.
			for (int i = 0; i < nOut && i < VB_MAX_OUTPUTS; ++i)
				memset(a.out[i], 0, frames * sizeof(float));
		}
		a.doneSeq = seq;
		SetEvent(g_evProcDone);
	}
	return 0;
}

// ---------------------------------------------------------------------------
// HiDPI zoom
//
// VAZ draws fixed-size bitmaps, so it cannot scale itself. Windows, however,
// bitmap-scales every *top-level* window of a DPI-unaware process to the
// monitor's scale factor (150 %, 200 %, ...) and translates all mouse input,
// menus and dialogs accordingly. A child window inside a DPI-aware DAW gets no
// such scaling. So when the DAW window is DPI-aware and the monitor is scaled,
// the editor lives in a borderless, owned top-level "overlay" window that we
// keep glued exactly on top of the plugin view.
// ---------------------------------------------------------------------------
typedef HANDLE DpiCtx;
static const DpiCtx kCtxUnaware = (DpiCtx)-1;
static const DpiCtx kCtxPerMonitorV2 = (DpiCtx)-4;
static const DpiCtx kCtxUnawareGdiScaled = (DpiCtx)-5;
static DpiCtx(WINAPI* pSetThreadDpiAwarenessContext)(DpiCtx);
static BOOL(WINAPI* pSetProcessDpiAwarenessContext)(DpiCtx);
static UINT(WINAPI* pGetDpiForWindow)(HWND);

static const UINT_PTR PLACE_TIMER = 2;
static HWND g_viewHwnd;
static RECT g_lastPhys;
static bool g_overlayShown;
static HWINEVENTHOOK g_hookLoc, g_hookMin;
static bool g_zoomAuto = true;   // [Display] Zoom=auto|off
static bool g_zoomSharp = false; // [Display] Quality=smooth|sharp

static std::wstring settingsValue(const wchar_t* section, const wchar_t* key)
{
	// %APPDATA%\VazBridge\VazBridge.ini first (user-writable), then next to the exe.
	wchar_t buf[MAX_PATH] = {};
	wchar_t appdata[MAX_PATH] = {};
	if (GetEnvironmentVariableW(L"APPDATA", appdata, MAX_PATH))
	{
		std::wstring ini = std::wstring(appdata) + L"\\VazBridge\\VazBridge.ini";
		GetPrivateProfileStringW(section, key, L"", buf, MAX_PATH, ini.c_str());
		if (buf[0])
			return buf;
	}
	std::wstring ini = exeDir() + L"\\VazBridge.ini";
	GetPrivateProfileStringW(section, key, L"", buf, MAX_PATH, ini.c_str());
	return buf;
}

static void initDpi()
{
	HMODULE u = GetModuleHandleW(L"user32.dll");
	pSetThreadDpiAwarenessContext =
	    (DpiCtx(WINAPI*)(DpiCtx))GetProcAddress(u, "SetThreadDpiAwarenessContext");
	pSetProcessDpiAwarenessContext =
	    (BOOL(WINAPI*)(DpiCtx))GetProcAddress(u, "SetProcessDpiAwarenessContext");
	pGetDpiForWindow = (UINT(WINAPI*)(HWND))GetProcAddress(u, "GetDpiForWindow");

	std::wstring z = settingsValue(L"Display", L"Zoom");
	std::wstring q = settingsValue(L"Display", L"Quality");
	g_zoomAuto = !(z == L"off" || z == L"0" || z == L"no");
	g_zoomSharp = (q == L"sharp");

	// The whole bridge process is DPI-unaware so Windows scales VAZ and all of
	// its dialogs. "sharp" uses GDI scaling (crisper text and lines).
	if (pSetProcessDpiAwarenessContext)
	{
		if (!(g_zoomSharp && pSetProcessDpiAwarenessContext(kCtxUnawareGdiScaled)))
			pSetProcessDpiAwarenessContext(kCtxUnaware);
	}
	logf("display: zoom=%s quality=%s dpiApi=%s", g_zoomAuto ? "auto" : "off",
	     g_zoomSharp ? "sharp" : "smooth", pSetThreadDpiAwarenessContext ? "yes" : "no");
}

// Move/size the overlay to cover the plugin view exactly (physical pixels).
static void updateOverlay()
{
	if (!g_overlay || !g_container)
		return;
	bool visible = g_viewHwnd && IsWindow(g_viewHwnd) && IsWindowVisible(g_viewHwnd) &&
	               !IsIconic(GetAncestor(g_viewHwnd, GA_ROOT));
	if (!visible)
	{
		if (g_overlayShown)
		{
			ShowWindow(g_container, SW_HIDE);
			g_overlayShown = false;
		}
		return;
	}
	DpiCtx old = pSetThreadDpiAwarenessContext(kCtxPerMonitorV2);
	RECT r;
	GetWindowRect(g_viewHwnd, &r);
	if (!g_overlayShown || memcmp(&r, &g_lastPhys, sizeof r) != 0)
	{
		g_lastPhys = r;
		SetWindowPos(g_container, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top,
		             SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_SHOWWINDOW);
		g_overlayShown = true;
	}
	pSetThreadDpiAwarenessContext(old);
}

static void CALLBACK winEventProc(HWINEVENTHOOK, DWORD event, HWND, LONG idObject, LONG, DWORD,
                                  DWORD)
{
	// Ignore caret/cursor movement; react to window moves, sizes, show/hide, minimize.
	if (idObject != OBJID_WINDOW && event != EVENT_SYSTEM_MINIMIZESTART &&
	    event != EVENT_SYSTEM_MINIMIZEEND)
		return;
	updateOverlay();
}

// ---------------------------------------------------------------------------
// Editor container
// ---------------------------------------------------------------------------
static void fitEditorChildren(HWND container, int w, int h)
{
	for (HWND c = GetWindow(container, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT))
		SetWindowPos(c, nullptr, 0, 0, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
}

static LRESULT CALLBACK containerProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
	switch (msg)
	{
		case WM_SIZE:
		{
			bool was = g_inResize;
			g_inResize = true;
			if (g_overlay)
			{
				g_editW = LOWORD(lp);
				g_editH = HIWORD(lp);
			}
			fitEditorChildren(hwnd, LOWORD(lp), HIWORD(lp));
			g_inResize = was;
			return 0;
		}
		case WM_TIMER:
			if (wp == IDLE_TIMER && g_eff)
				g_eff->dispatcher(g_eff, effEditIdle, 0, 0, nullptr, 0.f);
			else if (wp == PLACE_TIMER)
				updateOverlay(); // safety net in case a move event was missed
			return 0;
		case WM_ERASEBKGND:
		{
			RECT r;
			GetClientRect(hwnd, &r);
			FillRect((HDC)wp, &r, (HBRUSH)GetStockObject(BLACK_BRUSH));
			return 1;
		}
	}
	return DefWindowProcW(hwnd, msg, wp, lp);
}

static bool editorOpen(HWND parent, int& w, int& h)
{
	if (!g_eff || !(g_eff->flags & effFlagsHasEditor))
		return false;
	if (g_container)
		return false;

	g_viewHwnd = parent;
	g_overlay = false;
	g_zoom = 1.0;
	UINT viewDpi = pGetDpiForWindow ? pGetDpiForWindow(parent) : 96;
	// A DPI-unaware DAW window is already scaled by Windows (child included),
	// so only zoom when the DAW draws at native resolution on a scaled monitor.
	if (g_zoomAuto && pSetThreadDpiAwarenessContext && viewDpi > 96)
	{
		g_overlay = true;
		g_zoom = viewDpi / 96.0;
	}

	if (g_overlay)
	{
		HWND owner = GetAncestor(parent, GA_ROOT);
		g_container = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOPARENTNOTIFY, L"VazBridgeContainer",
		                              L"VAZ Modular", WS_POPUP | WS_CLIPCHILDREN, 0, 0, 800, 600,
		                              owner, nullptr, g_inst, nullptr);
	}
	else
	{
		g_container = CreateWindowExW(WS_EX_NOPARENTNOTIFY, L"VazBridgeContainer", L"VAZ Modular",
		                              WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, 0,
		                              0, 640, 480, parent, nullptr, g_inst, nullptr);
	}
	if (!g_container)
	{
		logf("CreateWindowEx(container) failed: %lu", GetLastError());
		g_overlay = false;
		g_zoom = 1.0;
		return false;
	}
	ERect* r = nullptr;
	g_eff->dispatcher(g_eff, effEditGetRect, 0, 0, &r, 0.f);
	g_eff->dispatcher(g_eff, effEditOpen, 0, 0, g_container, 0.f);
	r = nullptr;
	g_eff->dispatcher(g_eff, effEditGetRect, 0, 0, &r, 0.f);
	w = h = 0;
	if (r)
	{
		w = r->right - r->left;
		h = r->bottom - r->top;
	}
	if (w <= 0 || h <= 0)
	{
		// Fall back to the size of the window VAZ created
		HWND c = GetWindow(g_container, GW_CHILD);
		RECT wr;
		if (c && GetWindowRect(c, &wr))
		{
			w = wr.right - wr.left;
			h = wr.bottom - wr.top;
		}
	}
	if (w <= 0 || h <= 0)
	{
		w = 800;
		h = 600;
	}
	g_editW = w;
	g_editH = h;
	g_inResize = true;
	SetWindowPos(g_container, nullptr, 0, 0, w, h, SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOMOVE);
	g_inResize = false;
	SetTimer(g_container, IDLE_TIMER, 25, nullptr);

	if (g_overlay)
	{
		DWORD pid = 0;
		GetWindowThreadProcessId(parent, &pid);
		g_hookLoc = SetWinEventHook(EVENT_OBJECT_SHOW, EVENT_OBJECT_LOCATIONCHANGE, nullptr,
		                            winEventProc, pid, 0, WINEVENT_OUTOFCONTEXT);
		g_hookMin = SetWinEventHook(EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZEEND, nullptr,
		                            winEventProc, pid, 0, WINEVENT_OUTOFCONTEXT);
		SetTimer(g_container, PLACE_TIMER, 100, nullptr);
		g_overlayShown = false;
		updateOverlay();
	}

	// Tell the plugin the size in DAW coordinates.
	w = (int)(w * g_zoom + 0.5);
	h = (int)(h * g_zoom + 0.5);
	logf("editor open %dx%d (logical %dx%d) zoom=%.2f overlay=%d viewDpi=%u", w, h, g_editW,
	     g_editH, g_zoom, g_overlay ? 1 : 0, viewDpi);
	return true;
}

static void editorClose()
{
	if (!g_container)
		return;
	if (g_hookLoc)
		UnhookWinEvent(g_hookLoc);
	if (g_hookMin)
		UnhookWinEvent(g_hookMin);
	g_hookLoc = g_hookMin = nullptr;
	KillTimer(g_container, IDLE_TIMER);
	KillTimer(g_container, PLACE_TIMER);
	if (g_eff)
		g_eff->dispatcher(g_eff, effEditClose, 0, 0, nullptr, 0.f);
	DestroyWindow(g_container);
	g_container = nullptr;
	g_viewHwnd = nullptr;
	g_overlay = false;
	g_overlayShown = false;
	g_zoom = 1.0;
}

// w/h are in DAW coordinates.
static void editorResize(int w, int h)
{
	if (!g_container || w <= 0 || h <= 0)
		return;
	if (g_overlay)
	{
		updateOverlay(); // the plugin view has already been resized; follow it
		return;
	}
	g_editW = w;
	g_editH = h;
	g_inResize = true;
	SetWindowPos(g_container, nullptr, 0, 0, w, h, SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOMOVE);
	fitEditorChildren(g_container, w, h);
	g_inResize = false;
}

// ---------------------------------------------------------------------------
// Commands (always executed on the main/GUI thread)
// ---------------------------------------------------------------------------
static bool openPlugin(int mode)
{
	g_vazDir = findVazDir();
	if (g_vazDir.empty())
	{
		fail("VAZ Modular is not installed (VazModCore.dll not found). Install VAZ Modular 3.2.5 "
		     "with its original installer, or set [VAZ] Dir=... in VazBridge.ini.");
		return false;
	}
	WideCharToMultiByte(CP_ACP, 0, g_vazDir.c_str(), -1, g_vazDirA, MAX_PATH, nullptr, nullptr);
	SetDllDirectoryW(g_vazDir.c_str());
	SetCurrentDirectoryW(g_vazDir.c_str());
	std::wstring core = g_vazDir + L"\\VazModCore.dll";
	g_core = LoadLibraryW(core.c_str());
	if (!g_core)
	{
		char msg[256];
		snprintf(msg, sizeof msg, "LoadLibrary(VazModCore.dll) failed, error %lu", GetLastError());
		fail(msg);
		return false;
	}
	auto create = (CreateVAZModVSTProc)GetProcAddress(g_core, "CreateVAZModVST");
	if (!create)
	{
		fail("VazModCore.dll has no CreateVAZModVST export (unsupported VAZ version)");
		return false;
	}
	AEffect* eff = create(audioMaster, mode);
	if (!eff || eff->magic != kEffectMagic)
	{
		fail("CreateVAZModVST returned no valid plugin (check VAZ registration/serial)");
		return false;
	}
	g_eff = eff;
	eff->dispatcher(eff, effOpen, 0, 0, nullptr, 0.f);
	eff->dispatcher(eff, effSetSampleRate, 0, 0, nullptr, (float)g_sampleRate);
	eff->dispatcher(eff, effSetBlockSize, 0, g_blockSize, nullptr, 0.f);

	g_shm->numInputs = eff->numInputs;
	g_shm->numOutputs = eff->numOutputs;
	g_shm->numParams = eff->numParams;
	g_shm->numPrograms = eff->numPrograms;
	g_shm->flags = eff->flags;
	g_shm->uniqueID = eff->uniqueID;
	g_shm->version = eff->version;
	g_shm->hasEditor = (eff->flags & effFlagsHasEditor) ? 1 : 0;
	char name[256] = {};
	eff->dispatcher(eff, effGetEffectName, 0, 0, name, 0.f);
	lstrcpynA(g_shm->effectName, name[0] ? name : "VAZ Modular", sizeof(g_shm->effectName));
	char vendor[256] = {};
	eff->dispatcher(eff, effGetVendorString, 0, 0, vendor, 0.f);
	lstrcpynA(g_shm->vendor, vendor, sizeof(g_shm->vendor));
	logf("opened mode=%d in=%d out=%d params=%d programs=%d flags=0x%x id=%08x name=%s", mode,
	     eff->numInputs, eff->numOutputs, eff->numParams, eff->numPrograms, eff->flags,
	     eff->uniqueID, g_shm->effectName);

	CreateThread(nullptr, 0, audioThread, nullptr, 0, nullptr);
	return true;
}

static void handleCommand()
{
	VBCmd& c = g_shm->cmd;
	c.result = 0;
	AEffect* e = g_eff;
	switch (c.op)
	{
		case VB_OP_OPEN:
			g_sampleRate = c.d > 0 ? c.d : 44100.0;
			g_blockSize = c.b > 0 ? (int32_t)c.b : 512;
			c.result = openPlugin((int)c.a) ? 1 : 0;
			if (!c.result)
				lstrcpynA(c.text, g_shm->errorText, sizeof(c.text));
			break;
		case VB_OP_SET_SETUP:
			if (!e)
				break;
			g_sampleRate = c.d;
			g_blockSize = (int32_t)c.b;
			EnterCriticalSection(&g_procLock);
			e->dispatcher(e, effSetSampleRate, 0, 0, nullptr, (float)g_sampleRate);
			e->dispatcher(e, effSetBlockSize, 0, g_blockSize, nullptr, 0.f);
			LeaveCriticalSection(&g_procLock);
			c.result = 1;
			break;
		case VB_OP_ACTIVE:
			if (!e)
				break;
			EnterCriticalSection(&g_procLock);
			if (c.a)
			{
				e->dispatcher(e, effMainsChanged, 0, 1, nullptr, 0.f);
				e->dispatcher(e, effStartProcess, 0, 0, nullptr, 0.f);
			}
			else
			{
				e->dispatcher(e, effStopProcess, 0, 0, nullptr, 0.f);
				e->dispatcher(e, effMainsChanged, 0, 0, nullptr, 0.f);
			}
			LeaveCriticalSection(&g_procLock);
			c.result = 1;
			break;
		case VB_OP_GET_CHUNK:
		{
			if (!e)
				break;
			void* p = nullptr;
			intptr_t n = e->dispatcher(e, effGetChunk, (int32_t)c.a, 0, &p, 0.f);
			if (p && n > 0 && (uintptr_t)n <= VB_DATA_MAX)
			{
				memcpy(g_shm->data, p, (size_t)n);
				c.dataSize = (uint32_t)n;
				c.result = 1;
			}
			else
				c.dataSize = 0;
			break;
		}
		case VB_OP_SET_CHUNK:
			if (!e || c.dataSize > VB_DATA_MAX)
				break;
			g_chunkIn.assign(g_shm->data, g_shm->data + c.dataSize);
			EnterCriticalSection(&g_procLock);
			e->dispatcher(e, effSetChunk, (int32_t)c.a, (intptr_t)g_chunkIn.size(), g_chunkIn.data(), 0.f);
			LeaveCriticalSection(&g_procLock);
			c.result = 1;
			break;
		case VB_OP_PARAM_INFO:
		{
			if (!e || c.a < 0 || c.a >= e->numParams)
				break;
			char buf[256] = {};
			e->dispatcher(e, effGetParamName, (int32_t)c.a, 0, buf, 0.f);
			lstrcpynA(c.text, buf, sizeof(c.text));
			memset(buf, 0, sizeof buf);
			e->dispatcher(e, effGetParamLabel, (int32_t)c.a, 0, buf, 0.f);
			lstrcpynA(c.text2, buf, sizeof(c.text2));
			c.d = e->getParameter(e, (int32_t)c.a);
			c.result = 1;
			break;
		}
		case VB_OP_PARAM_DISPLAY:
		{
			if (!e || c.a < 0 || c.a >= e->numParams)
				break;
			char buf[256] = {};
			e->dispatcher(e, effGetParamDisplay, (int32_t)c.a, 0, buf, 0.f);
			lstrcpynA(c.text, buf, sizeof(c.text));
			c.d = e->getParameter(e, (int32_t)c.a);
			c.result = 1;
			break;
		}
		case VB_OP_EDIT_OPEN:
		{
			int w = 0, h = 0;
			c.result = editorOpen((HWND)(uintptr_t)c.a, w, h) ? 1 : 0;
			c.b = w;
			c.c = h;
			break;
		}
		case VB_OP_EDIT_CLOSE:
			editorClose();
			c.result = 1;
			break;
		case VB_OP_EDIT_RESIZE:
			editorResize((int)c.b, (int)c.c);
			c.result = 1;
			break;
		case VB_OP_SET_PROGRAM:
			if (!e)
				break;
			EnterCriticalSection(&g_procLock);
			e->dispatcher(e, effSetProgram, 0, (intptr_t)c.a, nullptr, 0.f);
			LeaveCriticalSection(&g_procLock);
			c.result = 1;
			break;
		case VB_OP_GET_PROGRAM:
			if (!e)
				break;
			c.a = e->dispatcher(e, effGetProgram, 0, 0, nullptr, 0.f);
			c.result = 1;
			break;
		case VB_OP_PROGRAM_NAME:
		{
			if (!e)
				break;
			char buf[256] = {};
			if (!e->dispatcher(e, effGetProgramNameIndexed, (int32_t)c.a, -1, buf, 0.f))
				snprintf(buf, sizeof buf, "Program %d", (int)c.a + 1);
			lstrcpynA(c.text, buf, sizeof(c.text));
			c.result = 1;
			break;
		}
		case VB_OP_QUIT:
			editorClose();
			if (e)
			{
				EnterCriticalSection(&g_procLock);
				e->dispatcher(e, effMainsChanged, 0, 0, nullptr, 0.f);
				e->dispatcher(e, effClose, 0, 0, nullptr, 0.f);
				g_eff = nullptr;
				LeaveCriticalSection(&g_procLock);
			}
			c.result = 1;
			InterlockedExchange(&g_quit, 1);
			PostQuitMessage(0);
			break;
		default: break;
	}
	SetEvent(g_evCmdDone);
}

static LRESULT CALLBACK msgProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
	if (msg == WM_VB_CMD)
	{
		handleCommand();
		return 0;
	}
	return DefWindowProcW(hwnd, msg, wp, lp);
}

// Waits for command requests / parent death on a separate thread and hands
// commands to the GUI thread via PostMessage. Posted messages are still
// dispatched while VAZ runs modal dialogs, so the DAW never deadlocks.
static DWORD WINAPI listenerThread(void*)
{
	HANDLE hs[2] = {g_evCmd, g_parent};
	while (!g_quit)
	{
		DWORD r = WaitForMultipleObjects(g_parent ? 2 : 1, hs, FALSE, 1000);
		if (r == WAIT_OBJECT_0)
			PostMessageW(g_msgWnd, WM_VB_CMD, 0, 0);
		else if (r == WAIT_OBJECT_0 + 1)
		{
			// The DAW went away without telling us; leave immediately.
			TerminateProcess(GetCurrentProcess(), 0);
		}
	}
	return 0;
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, LPWSTR, int)
{
	g_inst = inst;
	int argc = 0;
	LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
	if (argc < 3)
	{
		MessageBoxW(nullptr,
		            L"VazBridge32.exe is started automatically by the VAZ Modular VST3 plugin.",
		            L"VazBridge", MB_OK | MB_ICONINFORMATION);
		return 1;
	}
	const wchar_t* id = argv[1];
	DWORD parentPid = (DWORD)_wtoi(argv[2]);

	{
		wchar_t logPath[MAX_PATH];
		DWORD n = GetTempPathW(MAX_PATH, logPath);
		if (n && n < MAX_PATH - 32)
		{
			wcscat(logPath, L"VazBridge32.log");
			g_log = _wfopen(logPath, L"a");
		}
		logf("---- VazBridge32 start id=%ls parent=%lu", id, parentPid);
	}

	wchar_t name[128];
	swprintf(name, 128, VB_NAME_SHM, id);
	HANDLE map = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, name);
	if (!map)
	{
		logf("OpenFileMapping failed %lu", GetLastError());
		return 2;
	}
	g_shm = (VBShared*)MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(VBShared));
	if (!g_shm || g_shm->magic != VB_MAGIC || g_shm->protocol != VB_PROTOCOL_VERSION)
	{
		logf("shared memory mismatch");
		return 3;
	}
	auto openEv = [&](const wchar_t* fmt) {
		swprintf(name, 128, fmt, id);
		return OpenEventW(EVENT_ALL_ACCESS, FALSE, name);
	};
	g_evProc = openEv(VB_NAME_EV_PROC);
	g_evProcDone = openEv(VB_NAME_EV_PROC_DONE);
	g_evCmd = openEv(VB_NAME_EV_CMD);
	g_evCmdDone = openEv(VB_NAME_EV_CMD_DONE);
	if (!g_evProc || !g_evProcDone || !g_evCmd || !g_evCmdDone)
	{
		fail("could not open IPC events");
		return 4;
	}
	g_parent = OpenProcess(SYNCHRONIZE, FALSE, parentPid);

	initDpi();
	InitializeCriticalSection(&g_procLock);
	OleInitialize(nullptr); // VAZ uses OLE drag & drop / COM

	WNDCLASSW wc = {};
	wc.lpfnWndProc = msgProc;
	wc.hInstance = inst;
	wc.lpszClassName = L"VazBridgeMsg";
	RegisterClassW(&wc);
	WNDCLASSW cc = {};
	cc.lpfnWndProc = containerProc;
	cc.hInstance = inst;
	cc.hCursor = LoadCursor(nullptr, IDC_ARROW);
	cc.lpszClassName = L"VazBridgeContainer";
	RegisterClassW(&cc);
	g_msgWnd = CreateWindowExW(0, L"VazBridgeMsg", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, inst, nullptr);

	CreateThread(nullptr, 0, listenerThread, nullptr, 0, nullptr);
	g_shm->hostAlive = 1;
	g_shm->hostReady = 1;

	MSG m;
	while (GetMessageW(&m, nullptr, 0, 0) > 0)
	{
		TranslateMessage(&m);
		DispatchMessageW(&m);
	}
	logf("exit");
	g_shm->hostAlive = 0;
	if (g_log)
		fclose(g_log);
	// Skip Delphi DLL finalization, which is known to hang in some hosts.
	TerminateProcess(GetCurrentProcess(), 0);
	return 0;
}
