#include "vazview.h"
#include "vazplugin.h"
#include <algorithm>
#include <string>

namespace VazBridge {

using namespace Steinberg;

static const int kMinW = 400, kMinH = 300, kMaxW = 8192, kMaxH = 8192;
static const UINT_PTR kTimerId = 1;
static const wchar_t* kClassName = L"VazBridgeVST3View";

static HINSTANCE moduleInstance ()
{
	HMODULE m = nullptr;
	GetModuleHandleExW (GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
	                        GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
	                    reinterpret_cast<LPCWSTR> (&moduleInstance), &m);
	return m;
}

VazView::VazView (VazPlugin* p) : CPluginView (nullptr), plugin (p)
{
	plugin->addRef ();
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
		wc.lpfnWndProc = wndProc;
		wc.hInstance = inst;
		wc.hCursor = LoadCursor (nullptr, IDC_ARROW);
		wc.hbrBackground = (HBRUSH)GetStockObject (BLACK_BRUSH);
		wc.lpszClassName = kClassName;
		RegisterClassW (&wc);
	}
	hwnd = CreateWindowExW (0, kClassName, L"VAZ Modular",
	                        WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, 0, 0,
	                        rect.getWidth (), rect.getHeight (), (HWND)systemWindow, nullptr, inst,
	                        nullptr);
	if (!hwnd)
		return;
	SetWindowLongPtrW (hwnd, GWLP_USERDATA, (LONG_PTR)this);

	BridgeClient& b = plugin->bridge ();
	if (b.ok () && b.shared ()->hasEditor)
	{
		VBCmd c = {};
		c.op = VB_OP_EDIT_OPEN;
		c.a = (int64_t)(uintptr_t)hwnd;
		if (b.command (c, 30000) && c.result)
		{
			editorOpen = true;
			lastSizeSeq = b.shared ()->sizeReqSeq;
			if (!plugin->hasStoredEditorSize ())
			{
				// First time: adopt VAZ's natural editor size.
				ViewRect r (0, 0, std::clamp<int> ((int)c.b, kMinW, kMaxW),
				            std::clamp<int> ((int)c.c, kMinH, kMaxH));
				plugin->markEditorSizeStored ();
				plugin->setEditorSize (r.getWidth (), r.getHeight ());
				if (plugFrame && (r.getWidth () != rect.getWidth () || r.getHeight () != rect.getHeight ()))
					plugFrame->resizeView (this, &r);
			}
			// Make VAZ fill whatever size we currently have.
			VBCmd rc = {};
			rc.op = VB_OP_EDIT_RESIZE;
			rc.b = rect.getWidth ();
			rc.c = rect.getHeight ();
			b.command (rc, 5000);
		}
	}
	SetTimer (hwnd, kTimerId, 30, nullptr);
}

void VazView::removedFromParent ()
{
	if (hwnd)
		KillTimer (hwnd, kTimerId);
	if (editorOpen)
	{
		VBCmd c = {};
		c.op = VB_OP_EDIT_CLOSE;
		plugin->bridge ().command (c, 10000);
		editorOpen = false;
	}
	if (hwnd)
	{
		SetWindowLongPtrW (hwnd, GWLP_USERDATA, 0);
		DestroyWindow (hwnd);
		hwnd = nullptr;
	}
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
	if (editorOpen && !resizingFromEngine)
	{
		VBCmd c = {};
		c.op = VB_OP_EDIT_RESIZE;
		c.b = w;
		c.c = h;
		plugin->bridge ().command (c, 5000);
	}
	if (hwnd)
		InvalidateRect (hwnd, nullptr, TRUE);
	return kResultTrue;
}

void VazView::onTimer ()
{
	plugin->pollAutomation ();
	BridgeClient& b = plugin->bridge ();
	if (!b.ok ())
	{
		if (editorOpen)
		{
			editorOpen = false; // engine died; show the error text
			InvalidateRect (hwnd, nullptr, TRUE);
		}
		return;
	}
	// The VAZ editor asked for a new size (audioMasterSizeWindow).
	VBShared* s = b.shared ();
	if (editorOpen && s->sizeReqSeq != lastSizeSeq)
	{
		lastSizeSeq = s->sizeReqSeq;
		ViewRect r (0, 0, std::clamp<int> ((int)s->sizeReqW, kMinW, kMaxW),
		            std::clamp<int> ((int)s->sizeReqH, kMinH, kMaxH));
		if (plugFrame && (r.getWidth () != rect.getWidth () || r.getHeight () != rect.getHeight ()))
		{
			resizingFromEngine = true;
			plugFrame->resizeView (this, &r);
			resizingFromEngine = false;
		}
	}
}

void VazView::paintError (HDC dc)
{
	RECT r;
	GetClientRect (hwnd, &r);
	FillRect (dc, &r, (HBRUSH)GetStockObject (BLACK_BRUSH));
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
		{
			// Keep the bridge's container glued to our client area.
			for (HWND c = GetWindow (hwnd, GW_CHILD); c; c = GetWindow (c, GW_HWNDNEXT))
				SetWindowPos (c, nullptr, 0, 0, LOWORD (lp), HIWORD (lp),
				              SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
			return 0;
		}
		case WM_PAINT:
		{
			PAINTSTRUCT ps;
			HDC dc = BeginPaint (hwnd, &ps);
			if (self && !self->editorOpen)
				self->paintError (dc);
			EndPaint (hwnd, &ps);
			return 0;
		}
		case WM_ERASEBKGND: return 1;
	}
	return DefWindowProcW (hwnd, msg, wp, lp);
}

} // namespace VazBridge
