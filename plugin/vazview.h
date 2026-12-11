#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include "public.sdk/source/common/pluginview.h"

namespace VazBridge {

class VazPlugin;

// Resizable VST3 editor. Creates a child window inside the DAW's window and asks
// the 32-bit bridge to open the original VAZ editor inside it (cross-process
// child window). Resizing the VST3 view resizes the VAZ editor window, which
// shows more or less of the modular rack.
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
	void onTimer ();
	void paintError (HDC dc);

	VazPlugin* plugin;
	HWND hwnd = nullptr;
	bool editorOpen = false;
	int lastSizeSeq = 0;
	bool resizingFromEngine = false;
};

} // namespace VazBridge
