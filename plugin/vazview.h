#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include "public.sdk/source/common/pluginview.h"

namespace VazBridge {

class VazPlugin;

// Resizable, zoomable VST3 editor.
//
//  +---------------------------------------------+
//  | editor area (editorHost child window)       |
//  |   zoom 100 %: VAZ editor embedded directly  |
//  |   zoom >100 %: live GPU-scaled copy of the  |
//  |   VAZ editor (DWM thumbnail), input is      |
//  |   forwarded to the bridge                   |
//  +---------------------------------------------+
//  | zoom bar: 100 125 150 175 200 250 300 %     |
//  +---------------------------------------------+
class VazView : public Steinberg::CPluginView
{
public:
	explicit VazView (VazPlugin* plugin);
	~VazView () override;

	Steinberg::tresult PLUGIN_API isPlatformTypeSupported (Steinberg::FIDString type) SMTG_OVERRIDE;
	Steinberg::tresult PLUGIN_API onSize (Steinberg::ViewRect* newSize) SMTG_OVERRIDE;
	Steinberg::tresult PLUGIN_API canResize () SMTG_OVERRIDE { return Steinberg::kResultTrue; }
	Steinberg::tresult PLUGIN_API checkSizeConstraint (Steinberg::ViewRect* rect) SMTG_OVERRIDE;

	void attachedToParent () SMTG_OVERRIDE;
	void removedFromParent () SMTG_OVERRIDE;

private:
	static LRESULT CALLBACK wndProc (HWND, UINT, WPARAM, LPARAM);
	static LRESULT CALLBACK editorProc (HWND, UINT, WPARAM, LPARAM);

	bool custom () const { return zoom > 100; }
	double zf () const { return zoom / 100.0; }
	void openEditor ();
	void closeEditor ();
	void setZoom (int newZoom);
	void stepZoom (int dir);
	void applyEditorSize ();
	void requestViewSize (int editorW, int editorH); // editor area size in view pixels
	void registerThumbnail ();
	void unregisterThumbnail ();
	void updateThumbnail (bool force);
	void onTimer ();
	void paintBar (HDC dc);
	void paintEditorArea (HDC dc);
	bool handleEditorInput (UINT msg, WPARAM wp, LPARAM lp, LRESULT& result);

	VazPlugin* plugin;
	HWND hwnd = nullptr;       // whole view
	HWND editorHost = nullptr; // editor area
	HWND bridgeWnd = nullptr;  // bridge's editor window (embedded child or off-screen source)
	bool editorOpen = false;
	int zoom = 100;
	int lastSizeSeq = 0;
	bool resizingFromEngine = false;

	// thumbnail
	void* thumb = nullptr;
	HWND thumbRoot = nullptr;
	RECT lastDest = {}, lastSrc = {};
	bool lastVisible = false;

	// input forwarding
	bool trackingLeave = false;
};

} // namespace VazBridge
