#pragma once
#include "bridgeclient.h"
#include "public.sdk/source/vst/vstsinglecomponenteffect.h"
#include "pluginterfaces/vst/ivstmidicontrollers.h"
#include <atomic>
#include <vector>

namespace VazBridge {

using namespace Steinberg;
using namespace Steinberg::Vst;

// Hidden parameters used to receive MIDI CC / aftertouch / pitch bend, which
// VST3 does not deliver as events. 16 channels x 130 controllers.
static const ParamID kMidiParamBase = 0x40000000;
static const int32 kMidiCtrlsPerChannel = 130; // 0..127 CC, 128 aftertouch, 129 pitch bend
static const int32 kMaxVstParams = 4096;

class VazPlugin : public SingleComponentEffect, public IMidiMapping
{
public:
	explicit VazPlugin (int mode);
	~VazPlugin () override;

	static FUnknown* createInstrument (void*);
	static FUnknown* createEffect (void*);
	static FUnknown* create32Out (void*);

	// IComponent / IAudioProcessor
	tresult PLUGIN_API initialize (FUnknown* context) SMTG_OVERRIDE;
	tresult PLUGIN_API terminate () SMTG_OVERRIDE;
	tresult PLUGIN_API setActive (TBool state) SMTG_OVERRIDE;
	tresult PLUGIN_API setupProcessing (ProcessSetup& setup) SMTG_OVERRIDE;
	tresult PLUGIN_API setBusArrangements (SpeakerArrangement* inputs, int32 numIns,
	                                       SpeakerArrangement* outputs, int32 numOuts) SMTG_OVERRIDE;
	tresult PLUGIN_API canProcessSampleSize (int32 symbolicSampleSize) SMTG_OVERRIDE;
	tresult PLUGIN_API process (ProcessData& data) SMTG_OVERRIDE;
	uint32 PLUGIN_API getProcessContextRequirements () SMTG_OVERRIDE;
	tresult PLUGIN_API setState (IBStream* state) SMTG_OVERRIDE;
	tresult PLUGIN_API getState (IBStream* state) SMTG_OVERRIDE;

	// IEditController
	IPlugView* PLUGIN_API createView (FIDString name) SMTG_OVERRIDE;
	tresult PLUGIN_API getParamStringByValue (ParamID id, ParamValue valueNormalized,
	                                          String128 string) SMTG_OVERRIDE;

	// IMidiMapping
	tresult PLUGIN_API getMidiControllerAssignment (int32 busIndex, int16 channel,
	                                                CtrlNumber midiControllerNumber,
	                                                ParamID& id) SMTG_OVERRIDE;

	OBJ_METHODS (VazPlugin, SingleComponentEffect)
	DEFINE_INTERFACES
		DEF_INTERFACE (IMidiMapping)
	END_DEFINE_INTERFACES (SingleComponentEffect)
	REFCOUNT_METHODS (SingleComponentEffect)

	// Used by the editor view
	BridgeClient& bridge () { return client; }
	int mode () const { return pluginMode; }
	void pollAutomation (); // pull parameter edits made in the VAZ editor
	void getEditorSize (int32& w, int32& h) const { w = editorW; h = editorH; }
	void setEditorSize (int32 w, int32 h) { editorW = w; editorH = h; }
	bool hasStoredEditorSize () const { return editorSizeStored; }
	void markEditorSizeStored () { editorSizeStored = true; }
	int getZoom () const { return zoomPercent; }
	void setZoom (int z); // also remembered as the default for new instances

private:
	void refreshParamsFromBridge ();

	int pluginMode;
	BridgeClient client;
	int32 numVstParams = 0;
	bool programChunks = false;
	double sampleRate = 44100.0;
	int32 maxBlock = 1024;
	int32 editorW = 1024, editorH = 720;
	bool editorSizeStored = false;
	bool wasPlaying = false;
	int zoomPercent = 100;
	int32 lastKind = 0;            // state last handed to us by the host
	std::vector<uint8_t> lastBlob; // (returned unchanged if the engine is down)
};

} // namespace VazBridge
