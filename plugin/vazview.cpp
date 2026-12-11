#include "vazview.h"
#include "vazplugin.h"
#include <windowsx.h>
#include <algorithm>
#include <cmath>
#include <string>

namespace VazBridge {

using namespace Steinberg;

static const int kMinW = 400, kMinH = 300, kMaxW = 8192, kMaxH = 8192;
static const int kBarH = 26;
static const UINT_PTR kTimerId = 1;
static const wchar_t* kClassName = L"VazBridgeVST3View";
static const wchar_t* kEditorClass = L"VazBridgeVST3Editor";
static const int kZooms[] = {100, 125, 150, 175, 200, 250, 300};
static const int kNumZooms = sizeof (kZooms) / sizeof (kZooms[0]);

// ---------------------------------------------------------------------------
// dwmapi, loaded dynamically
// ---------------------------------------------------------------------------
struct DwmThumbProps
{
	DWORD dwFlags;
	RECT rcDestination;
	RECT rcSource;
	BYTE opacity;
	BOOL fVisible;
	BOOL fSourceClientAreaOnly;
};
enum
{
	TNP_RECTDESTINATION = 0x1,
	TNP_RECTSOURCE = 0x2,
	TNP_OPACITY = 0x4,
	TNP_VISIBLE = 0x8,
	TNP_SOURCECLIENTAREAONLY = 0x10
};
typedef HRESULT (WINAPI* DwmRegisterThumbnailFn) (HWND, HWND, void**);
typedef HRESULT (WINAPI* DwmUnregisterThumbnailFn) (void*);
typedef HRESULT (WINAPI* DwmUpdateThumbnailPropertiesFn) (void*, const DwmThumbProps*);

static DwmRegisterThumbnailFn pDwmRegisterThumbnail;
static DwmUnregisterThumbnailFn pDwmUnregisterThumbnail;
static DwmUpdateThumbnailPropertiesFn pDwmUpdateThumbnailProperties;

static bool loadDwm ()
{
	static bool tried = false;
	if (!tried)
	{
		tried = true;
		if (HMODULE m = LoadLibraryW (L"dwmapi.dll"))
		{
			pDwmRegisterThumbnail = (DwmRegisterThumbnailFn)GetProcAddress (m, "DwmRegisterThumbnail");
			pDwmUnregisterThumbnail = (DwmUnregisterThumbnailFn)GetProcAddress (m, "DwmUnregisterThumbnail");
			pDwmUpdateThumbnailProperties =
			    (DwmUpdateThumbnailPropertiesFn)GetProcAddress (m, "DwmUpdateThumbnailProperties");
		}
	}
	return pDwmRegisterThumbnail && pDwmUnregisterThumbnail && pDwmUpdateThumbnailProperties;
}

static HINSTANCE moduleInstance ()
{
	HMODULE m = nullptr;
	GetModuleHandleExW (GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
	                        GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
	                    reinterpret_cast<LPCWSTR> (&moduleInstance), &m);
	return m;
}

static int roundi (double v) { return (int)std::lround (v); }

// ---------------------------------------------------------------------------
VazView::VazView (VazPlugin* p) : CPluginView (nullptr), plugin (p)
{
	plugin->addRef ();
	zoom = plugin->getZoom ();
	int32 w, h;
	plugin->getEditorSize (w, h);
	ViewRect r (0, 0, w, h);
	setRect (r);
}

VazView::~VazView () { plugin->release (); }

tresult PLUGIN_API VazView::isPlatformTypeSupported (FIDString type)
{
	return FIDStringsEqual (type, kPlatformTypeHWND) ? kResultTrue : kResultFalse;
}

tresult PLUGIN_API VazView::checkSizeConstraint (ViewRect* r)
{
	if (!r)
		return kInvalidArgument;
	int w = std::clamp<int> (r->getWidth (), kMinW, kMaxW);
	int h = std::clamp<int> (r->getHeight (), kMinH, kMaxH);
	r->right = r->left + w;
	r->bottom = r->top + h;
	return kResultTrue;
}

void VazView::attachedToParent ()
{
	HINSTANCE inst = moduleInstance ();
	WNDCLASSW wc = {};
	if (!GetClassInfoW (inst, kClassName, &wc))
	{
		wc = {};
		wc.lpfnWndProc = wndProc;
		wc.hInstance = inst;
		wc.hCursor = LoadCursor (nullptr, IDC_ARROW);
		wc.lpszClassName = kClassName;
		RegisterClassW (&wc);
	}
	if (!GetClassInfoW (inst, kEditorClass, &wc))
	{
		wc = {};
		wc.style = CS_DBLCLKS;
		wc.lpfnWndProc = editorProc;
		wc.hInstance = inst;
		wc.hCursor = LoadCursor (nullptr, IDC_ARROW);
		wc.lpszClassName = kEditorClass;
		RegisterClassW (&wc);
	}
	int w = rect.getWidth (), h = rect.getHeight ();
	hwnd = CreateWindowExW (0, kClassName, L"VAZ Modular",
	                        WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, 0, 0, w, h,
	                        (HWND)systemWindow, nullptr, inst, nullptr);
	if (!hwnd)
		return;
	SetWindowLongPtrW (hwnd, GWLP_USERDATA, (LONG_PTR)this);
	editorHost = CreateWindowExW (0, kEditorClass, L"", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN, 0, 0, w,
	                              std::max (1, h - kBarH), hwnd, nullptr, inst, nullptr);
	SetWindowLongPtrW (editorHost, GWLP_USERDATA, (LONG_PTR)this);

	openEditor ();
	SetTimer (hwnd, kTimerId, 30, nullptr);
}

void VazView::removedFromParent ()
{
	if (hwnd)
		KillTimer (hwnd, kTimerId);
	closeEditor ();
	if (hwnd)
	{
		SetWindowLongPtrW (editorHost, GWLP_USERDATA, 0);
		SetWindowLongPtrW (hwnd, GWLP_USERDATA, 0);
		DestroyWindow (hwnd); // destroys editorHost too
		hwnd = editorHost = nullptr;
	}
}

// ---------------------------------------------------------------------------
// Editor lifetime and sizing
// ---------------------------------------------------------------------------
void VazView::openEditor ()
{
	BridgeClient& b = plugin->bridge ();
	if (editorOpen || !editorHost || !b.ok () || !b.shared ()->hasEditor)
		return;
	if (custom () && !loadDwm ())
		zoom = 100; // no DWM: fall back to plain embedding

	VBCmd c = {};
	c.op = VB_OP_EDIT_OPEN;
	c.a = (int64_t)(uintptr_t)editorHost;
	c.b = zoom;
	if (!b.command (c, 30000) || !c.result)
		return;
	editorOpen = true;
	bridgeWnd = (HWND)(uintptr_t)c.a;
	lastSizeSeq = b.shared ()->sizeReqSeq;

	if (!plugin->hasStoredEditorSize ())
	{
		// First time: adopt VAZ's natural editor size (x zoom).
		double z = custom () ? zf () : 1.0;
		plugin->markEditorSizeStored ();
		requestViewSize (roundi (c.b * z), roundi (c.c * z));
	}
	if (custom ())
		registerThumbnail ();
	applyEditorSize ();
	InvalidateRect (hwnd, nullptr, TRUE);
}

void VazView::closeEditor ()
{
	unregisterThumbnail ();
	if (editorOpen)
	{
		VBCmd c = {};
		c.op = VB_OP_EDIT_CLOSE;
		plugin->bridge ().command (c, 10000);
		editorOpen = false;
	}
	bridgeWnd = nullptr;
	trackingLeave = false;
	if (editorHost && GetCapture () == editorHost)
		ReleaseCapture ();
}

void VazView::requestViewSize (int editorW, int editorH)
{
	ViewRect r (0, 0, std::clamp<int> (editorW, kMinW, kMaxW),
	            std::clamp<int> (editorH + kBarH, kMinH, kMaxH));
	if (r.getWidth () == rect.getWidth () && r.getHeight () == rect.getHeight ())
		return;
	if (plugFrame && plugFrame->resizeView (this, &r) == kResultTrue)
		return; // host calls onSize()
	onSize (&r);
}

// Push the current editor-area size to the bridge.
void VazView::applyEditorSize ()
{
	int w = rect.getWidth ();
	int h = std::max (1, rect.getHeight () - kBarH);
	if (editorHost)
		SetWindowPos (editorHost, nullptr, 0, 0, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
	if (!editorOpen)
		return;
	VBCmd c = {};
	c.op = VB_OP_EDIT_RESIZE;
	c.b = custom () ? std::max (1, roundi (w / zf ())) : w;
	c.c = custom () ? std::max (1, roundi (h / zf ())) : h;
	plugin->bridge ().command (c, 5000);
	updateThumbnail (true);
}

void VazView::setZoom (int newZoom)
{
	newZoom = std::clamp (newZoom, 100, 400);
	if (newZoom == zoom)
		return;
	// Keep the same amount of rack visible, just bigger/smaller.
	int areaW = rect.getWidth (), areaH = std::max (1, rect.getHeight () - kBarH);
	double logicalW = areaW / zf (), logicalH = areaH / zf ();
	closeEditor ();
	zoom = newZoom;
	plugin->setZoom (zoom);
	plugin->markEditorSizeStored ();
	requestViewSize (roundi (logicalW * zf ()), roundi (logicalH * zf ()));
	openEditor ();
	InvalidateRect (hwnd, nullptr, TRUE);
}

void VazView::stepZoom (int dir)
{
	int idx = 0;
	for (int i = 0; i < kNumZooms; ++i)
		if (kZooms[i] <= zoom)
			idx = i;
	idx = std::clamp (idx + dir, 0, kNumZooms - 1);
	setZoom (kZooms[idx]);
}

tresult PLUGIN_API VazView::onSize (ViewRect* newSize)
{
	CPluginView::onSize (newSize);
	if (!newSize)
		return kResultTrue;
	int w = newSize->getWidth (), h = newSize->getHeight ();
	plugin->setEditorSize (w, h);
	plugin->markEditorSizeStored ();
	if (hwnd)
		SetWindowPos (hwnd, nullptr, 0, 0, w, h, SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOMOVE);
	if (!resizingFromEngine)
		applyEditorSize ();
	else if (editorHost)
	{
		SetWindowPos (editorHost, nullptr, 0, 0, w, std::max (1, h - kBarH), SWP_NOZORDER | SWP_NOACTIVATE);
		updateThumbnail (true);
	}
	if (hwnd)
		InvalidateRect (hwnd, nullptr, TRUE);
	return kResultTrue;
}

// ---------------------------------------------------------------------------
// DWM thumbnail (custom zoom)
// ---------------------------------------------------------------------------
void VazView::registerThumbnail ()
{
	unregisterThumbnail ();
	if (!bridgeWnd || !loadDwm ())
		return;
	thumbRoot = GetAncestor (hwnd, GA_ROOT);
	if (FAILED (pDwmRegisterThumbnail (thumbRoot, bridgeWnd, &thumb)))
		thumb = nullptr;
	lastVisible = false;
	updateThumbnail (true);
}

void VazView::unregisterThumbnail ()
{
	if (thumb && pDwmUnregisterThumbnail)
		pDwmUnregisterThumbnail (thumb);
	thumb = nullptr;
	thumbRoot = nullptr;
}

void VazView::updateThumbnail (bool force)
{
	if (!custom () || !editorOpen)
		return;
	if (thumb && GetAncestor (hwnd, GA_ROOT) != thumbRoot)
	{
		registerThumbnail (); // re-docked into another top-level window
		return;
	}
	if (!thumb)
		return;

	// Editor area in the top-level window's client coordinates...
	RECT dest;
	GetClientRect (editorHost, &dest);
	MapWindowPoints (editorHost, thumbRoot, (POINT*)&dest, 2);
	// ...clipped to what is actually visible through the parent windows.
	RECT vis = dest;
	for (HWND a = editorHost; a && (GetWindowLongW (a, GWL_STYLE) & WS_CHILD); a = GetParent (a))
	{
		HWND parent = GetParent (a);
		if (!parent)
			break;
		RECT pc;
		GetClientRect (parent, &pc);
		MapWindowPoints (parent, thumbRoot, (POINT*)&pc, 2);
		IntersectRect (&vis, &vis, &pc);
	}
	bool visible = IsWindowVisible (editorHost) && !IsRectEmpty (&vis);

	double z = zf ();
	RECT src;
	src.left = roundi ((vis.left - dest.left) / z);
	src.top = roundi ((vis.top - dest.top) / z);
	src.right = src.left + std::max (1, roundi ((vis.right - vis.left) / z));
	src.bottom = src.top + std::max (1, roundi ((vis.bottom - vis.top) / z));

	if (!force && visible == lastVisible && EqualRect (&vis, &lastDest) && EqualRect (&src, &lastSrc))
		return;
	lastVisible = visible;
	lastDest = vis;
	lastSrc = src;

	DwmThumbProps p = {};
	p.dwFlags = TNP_RECTDESTINATION | TNP_RECTSOURCE | TNP_OPACITY | TNP_VISIBLE | TNP_SOURCECLIENTAREAONLY;
	p.rcDestination = vis;
	p.rcSource = src;
	p.opacity = 255;
	p.fVisible = visible;
	p.fSourceClientAreaOnly = TRUE;
	pDwmUpdateThumbnailProperties (thumb, &p);
}

// ---------------------------------------------------------------------------
// Timer: automation from the VAZ editor, size requests, thumbnail tracking
// ---------------------------------------------------------------------------
void VazView::onTimer ()
{
	plugin->pollAutomation ();
	BridgeClient& b = plugin->bridge ();
	if (!b.ok ())
	{
		if (editorOpen)
		{
			unregisterThumbnail ();
			editorOpen = false; // engine died; show the error text
			InvalidateRect (editorHost, nullptr, TRUE);
		}
		return;
	}
	VBShared* s = b.shared ();
	if (editorOpen && s->sizeReqSeq != lastSizeSeq)
	{
		lastSizeSeq = s->sizeReqSeq;
		double z = custom () ? zf () : 1.0;
		resizingFromEngine = true;
		requestViewSize (roundi (s->sizeReqW * z), roundi (s->sizeReqH * z));
		resizingFromEngine = false;
	}
	updateThumbnail (false);
}

// ---------------------------------------------------------------------------
// Input forwarding (custom zoom)
// ---------------------------------------------------------------------------
bool VazView::handleEditorInput (UINT msg, WPARAM wp, LPARAM lp, LRESULT& result)
{
	if (!custom () || !editorOpen || !bridgeWnd)
		return false;
	double z = zf ();
	result = 0;
	switch (msg)
	{
		case WM_MOUSEMOVE:
		case WM_LBUTTONDOWN:
		case WM_LBUTTONUP:
		case WM_LBUTTONDBLCLK:
		case WM_RBUTTONDOWN:
		case WM_RBUTTONUP:
		case WM_RBUTTONDBLCLK:
		case WM_MBUTTONDOWN:
		case WM_MBUTTONUP:
		case WM_MBUTTONDBLCLK:
		{
			if (msg == WM_LBUTTONDOWN || msg == WM_RBUTTONDOWN || msg == WM_MBUTTONDOWN ||
			    msg == WM_LBUTTONDBLCLK || msg == WM_RBUTTONDBLCLK || msg == WM_MBUTTONDBLCLK)
			{
				SetCapture (editorHost);
				SetFocus (editorHost);
			}
			if (!trackingLeave)
			{
				TRACKMOUSEEVENT t = {sizeof (t), TME_LEAVE, editorHost, 0};
				TrackMouseEvent (&t);
				trackingLeave = true;
			}
			int x = (int)std::floor (GET_X_LPARAM (lp) / z);
			int y = (int)std::floor (GET_Y_LPARAM (lp) / z);
			PostMessageW (bridgeWnd, VB_WM_MOUSE, MAKEWPARAM (msg, LOWORD (wp)),
			              MAKELPARAM ((SHORT)x, (SHORT)y));
			if ((msg == WM_LBUTTONUP || msg == WM_RBUTTONUP || msg == WM_MBUTTONUP) &&
			    !(wp & (MK_LBUTTON | MK_RBUTTON | MK_MBUTTON)) && GetCapture () == editorHost)
				ReleaseCapture ();
			return true;
		}
		case WM_MOUSELEAVE:
			trackingLeave = false;
			PostMessageW (bridgeWnd, VB_WM_LEAVE, 0, 0);
			return true;
		case WM_MOUSEWHEEL:
		{
			if (GET_KEYSTATE_WPARAM (wp) & MK_CONTROL)
			{
				stepZoom (GET_WHEEL_DELTA_WPARAM (wp) > 0 ? 1 : -1);
				return true;
			}
			POINT pt = {GET_X_LPARAM (lp), GET_Y_LPARAM (lp)};
			ScreenToClient (editorHost, &pt);
			int x = (int)std::floor (pt.x / z), y = (int)std::floor (pt.y / z);
			PostMessageW (bridgeWnd, VB_WM_WHEEL, wp, MAKELPARAM ((SHORT)x, (SHORT)y));
			return true;
		}
		case WM_KEYDOWN: PostMessageW (bridgeWnd, VB_WM_KEYDOWN, wp, lp); return true;
		case WM_KEYUP: PostMessageW (bridgeWnd, VB_WM_KEYUP, wp, lp); return true;
		case WM_CHAR: PostMessageW (bridgeWnd, VB_WM_CHAR, wp, lp); return true;
		case WM_GETDLGCODE: result = DLGC_WANTALLKEYS | DLGC_WANTCHARS | DLGC_WANTARROWS; return true;
	}
	return false;
}

// ---------------------------------------------------------------------------
// Painting
// ---------------------------------------------------------------------------
static RECT zoomButtonRect (int i, int barTop)
{
	const int x0 = 52, bw = 46, gap = 4;
	RECT r = {x0 + i * (bw + gap), barTop + 4, x0 + i * (bw + gap) + bw, barTop + kBarH - 4};
	return r;
}

void VazView::paintBar (HDC dc)
{
	RECT cr;
	GetClientRect (hwnd, &cr);
	int top = cr.bottom - kBarH;
	RECT bar = {0, top, cr.right, cr.bottom};
	HBRUSH bg = CreateSolidBrush (RGB (32, 32, 36));
	FillRect (dc, &bar, bg);
	DeleteObject (bg);

	HFONT font = (HFONT)GetStockObject (DEFAULT_GUI_FONT);
	HFONT oldFont = (HFONT)SelectObject (dc, font);
	SetBkMode (dc, TRANSPARENT);
	SetTextColor (dc, RGB (170, 170, 178));
	RECT label = {10, top, 50, cr.bottom};
	DrawTextW (dc, L"Zoom", -1, &label, DT_SINGLELINE | DT_VCENTER | DT_LEFT);

	HBRUSH on = CreateSolidBrush (RGB (90, 140, 220));
	HBRUSH off = CreateSolidBrush (RGB (52, 52, 58));
	for (int i = 0; i < kNumZooms; ++i)
	{
		RECT r = zoomButtonRect (i, top);
		bool active = kZooms[i] == zoom;
		FillRect (dc, &r, active ? on : off);
		SetTextColor (dc, active ? RGB (255, 255, 255) : RGB (200, 200, 205));
		wchar_t t[16];
		swprintf (t, 16, L"%d%%", kZooms[i]);
		DrawTextW (dc, t, -1, &r, DT_SINGLELINE | DT_VCENTER | DT_CENTER);
	}
	DeleteObject (on);
	DeleteObject (off);

	SetTextColor (dc, RGB (120, 120, 128));
	RECT hint = {0, top, cr.right - 10, cr.bottom};
	DrawTextW (dc, L"Ctrl + mouse wheel to zoom", -1, &hint, DT_SINGLELINE | DT_VCENTER | DT_RIGHT);
	SelectObject (dc, oldFont);
}

void VazView::paintEditorArea (HDC dc)
{
	RECT r;
	GetClientRect (editorHost, &r);
	FillRect (dc, &r, (HBRUSH)GetStockObject (BLACK_BRUSH));
	if (editorOpen)
		return;
	SetBkMode (dc, TRANSPARENT);
	SetTextColor (dc, RGB (230, 230, 230));
	std::string msg;
	BridgeClient& b = plugin->bridge ();
	if (b.ok () && !b.shared ()->hasEditor)
		msg = "VAZ Modular reports no editor.";
	else
		msg = "VAZ Modular could not be started.\r\n\r\n" + b.error () +
		      "\r\n\r\nSee %TEMP%\\VazBridge32.log for details.";
	InflateRect (&r, -20, -20);
	DrawTextA (dc, msg.c_str (), -1, &r, DT_LEFT | DT_TOP | DT_WORDBREAK);
}

// ---------------------------------------------------------------------------
// Window procedures
// ---------------------------------------------------------------------------
LRESULT CALLBACK VazView::wndProc (HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
	auto* self = (VazView*)GetWindowLongPtrW (hwnd, GWLP_USERDATA);
	switch (msg)
	{
		case WM_TIMER:
			if (self && wp == kTimerId)
				self->onTimer ();
			return 0;
		case WM_SIZE:
			if (self && self->editorHost)
				SetWindowPos (self->editorHost, nullptr, 0, 0, LOWORD (lp),
				              std::max (1, (int)HIWORD (lp) - kBarH), SWP_NOZORDER | SWP_NOACTIVATE);
			InvalidateRect (hwnd, nullptr, FALSE);
			return 0;
		case WM_LBUTTONDOWN:
			if (self)
			{
				RECT cr;
				GetClientRect (hwnd, &cr);
				POINT pt = {GET_X_LPARAM (lp), GET_Y_LPARAM (lp)};
				for (int i = 0; i < kNumZooms; ++i)
				{
					RECT r = zoomButtonRect (i, cr.bottom - kBarH);
					if (PtInRect (&r, pt))
					{
						self->setZoom (kZooms[i]);
						break;
					}
				}
			}
			return 0;
		case WM_MOUSEWHEEL:
			if (self && (GET_KEYSTATE_WPARAM (wp) & MK_CONTROL))
			{
				self->stepZoom (GET_WHEEL_DELTA_WPARAM (wp) > 0 ? 1 : -1);
				return 0;
			}
			break;
		case WM_PAINT:
		{
			PAINTSTRUCT ps;
			HDC dc = BeginPaint (hwnd, &ps);
			if (self)
				self->paintBar (dc);
			EndPaint (hwnd, &ps);
			return 0;
		}
		case WM_ERASEBKGND: return 1;
	}
	return DefWindowProcW (hwnd, msg, wp, lp);
}

LRESULT CALLBACK VazView::editorProc (HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
	auto* self = (VazView*)GetWindowLongPtrW (hwnd, GWLP_USERDATA);
	if (self)
	{
		LRESULT r;
		if (self->handleEditorInput (msg, wp, lp, r))
			return r;
	}
	switch (msg)
	{
		case WM_SIZE:
			// Embedded mode: keep the bridge's container glued to the editor area.
			if (!self || !self->custom ())
				for (HWND c = GetWindow (hwnd, GW_CHILD); c; c = GetWindow (c, GW_HWNDNEXT))
					SetWindowPos (c, nullptr, 0, 0, LOWORD (lp), HIWORD (lp),
					              SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
			return 0;
		case WM_PAINT:
		{
			PAINTSTRUCT ps;
			HDC dc = BeginPaint (hwnd, &ps);
			if (self)
				self->paintEditorArea (dc);
			EndPaint (hwnd, &ps);
			return 0;
		}
		case WM_ERASEBKGND: return 1;
	}
	return DefWindowProcW (hwnd, msg, wp, lp);
}

} // namespace VazBridge
