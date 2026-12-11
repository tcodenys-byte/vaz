#include "vazplugin.h"
#include "vazview.h"
#include "base/source/fstreamer.h"
#include "pluginterfaces/base/ibstream.h"
#include "pluginterfaces/base/ustring.h"
#include "pluginterfaces/vst/ivstevents.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "pluginterfaces/vst/ivstprocesscontext.h"
#include "../common/vst2abi.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>
#include <string>

namespace VazBridge {

static const int32 kStateMagic = 0x33425A56; // 'VZB3'
static const int32 kStateVersion = 1;
enum StateKind { kStateNone = 0, kStateChunk = 1, kStateParams = 2 };

// Per-instance scratch used on the audio thread (no allocation while processing).
struct PendingEvent
{
	int32 offset;
	uint8 bytes[3];
};

// %APPDATA%\VazBridge\VazBridge.ini  [Display] ZoomPercent=150
static std::wstring settingsPath (bool create)
{
	wchar_t appdata[MAX_PATH] = {};
	if (!GetEnvironmentVariableW (L"APPDATA", appdata, MAX_PATH))
		return L"";
	std::wstring dir = std::wstring (appdata) + L"\\VazBridge";
	if (create)
		CreateDirectoryW (dir.c_str (), nullptr);
	return dir + L"\\VazBridge.ini";
}

static int clampZoom (int z) { return std::max (100, std::min (400, z)); }

VazPlugin::VazPlugin (int mode) : pluginMode (mode)
{
	std::wstring ini = settingsPath (false);
	if (!ini.empty ())
		zoomPercent = clampZoom ((int)GetPrivateProfileIntW (L"Display", L"ZoomPercent", 100, ini.c_str ()));
}

void VazPlugin::setZoom (int z)
{
	zoomPercent = clampZoom (z);
	std::wstring ini = settingsPath (true);
	if (!ini.empty ())
		WritePrivateProfileStringW (L"Display", L"ZoomPercent", std::to_wstring (zoomPercent).c_str (),
		                            ini.c_str ());
}
VazPlugin::~VazPlugin () = default;

FUnknown* VazPlugin::createInstrument (void*)
{
	return static_cast<IAudioProcessor*> (new VazPlugin (VB_MODE_INSTRUMENT));
}
FUnknown* VazPlugin::createEffect (void*)
{
	return static_cast<IAudioProcessor*> (new VazPlugin (VB_MODE_EFFECT));
}
FUnknown* VazPlugin::create32Out (void*)
{
	return static_cast<IAudioProcessor*> (new VazPlugin (VB_MODE_32OUT));
}

tresult PLUGIN_API VazPlugin::initialize (FUnknown* context)
{
	tresult r = SingleComponentEffect::initialize (context);
	if (r != kResultOk)
		return r;

	// --- buses
	if (pluginMode == VB_MODE_EFFECT)
	{
		addAudioInput (STR16 ("Input"), SpeakerArr::kStereo);
		addAudioOutput (STR16 ("Output"), SpeakerArr::kStereo);
	}
	else if (pluginMode == VB_MODE_32OUT)
	{
		addAudioOutput (STR16 ("Out 1-2"), SpeakerArr::kStereo);
		for (int i = 1; i < 16; ++i)
		{
			char name[32];
			snprintf (name, sizeof name, "Out %d-%d", i * 2 + 1, i * 2 + 2);
			UString128 uname (name);
			addAudioOutput (uname, SpeakerArr::kStereo, kAux, 0);
		}
	}
	else
	{
		addAudioOutput (STR16 ("Output"), SpeakerArr::kStereo);
	}
	addEventInput (STR16 ("MIDI In"), 16);

	// --- start the 32-bit engine
	if (client.start (pluginMode, sampleRate, maxBlock))
	{
		VBShared* s = client.shared ();
		numVstParams = std::min<int32> (s->numParams, kMaxVstParams);
		programChunks = (s->flags & effFlagsProgramChunks) != 0;
		for (int32 i = 0; i < numVstParams; ++i)
		{
			VBCmd c = {};
			c.op = VB_OP_PARAM_INFO;
			c.a = i;
			char title[600];
			double def = 0.0;
			if (client.command (c) && c.result)
			{
				snprintf (title, sizeof title, "%s", c.text[0] ? c.text : "Param");
				def = c.d;
			}
			else
				snprintf (title, sizeof title, "Param %d", i + 1);
			UString128 utitle (title);
			UString128 uunits (c.text2);
			parameters.addParameter (utitle, uunits, 0, def, ParameterInfo::kCanAutomate, i);
		}
	}

	// --- hidden MIDI controller parameters
	for (int32 ch = 0; ch < 16; ++ch)
	{
		for (int32 k = 0; k < kMidiCtrlsPerChannel; ++k)
		{
			char title[64];
			if (k < 128)
				snprintf (title, sizeof title, "MIDI CC %d [%d]", k, ch + 1);
			else if (k == 128)
				snprintf (title, sizeof title, "Aftertouch [%d]", ch + 1);
			else
				snprintf (title, sizeof title, "Pitch Bend [%d]", ch + 1);
			UString128 utitle (title);
			parameters.addParameter (utitle, nullptr, 0, k == 129 ? 0.5 : 0.0,
			                         ParameterInfo::kIsHidden | ParameterInfo::kCanAutomate,
			                         kMidiParamBase + ch * kMidiCtrlsPerChannel + k);
		}
	}
	return kResultOk;
}

tresult PLUGIN_API VazPlugin::terminate ()
{
	client.stop ();
	return SingleComponentEffect::terminate ();
}

tresult PLUGIN_API VazPlugin::setActive (TBool state)
{
	VBCmd c = {};
	c.op = VB_OP_ACTIVE;
	c.a = state ? 1 : 0;
	client.command (c);
	return kResultOk;
}

tresult PLUGIN_API VazPlugin::setupProcessing (ProcessSetup& setup)
{
	sampleRate = setup.sampleRate;
	maxBlock = setup.maxSamplesPerBlock;
	VBCmd c = {};
	c.op = VB_OP_SET_SETUP;
	c.d = setup.sampleRate;
	c.b = std::min<int32> (setup.maxSamplesPerBlock, VB_MAX_BLOCK);
	client.command (c);
	return SingleComponentEffect::setupProcessing (setup);
}

tresult PLUGIN_API VazPlugin::setBusArrangements (SpeakerArrangement* inputs, int32 numIns,
                                                  SpeakerArrangement* outputs, int32 numOuts)
{
	// VAZ Modular is stereo only.
	for (int32 i = 0; i < numIns; ++i)
		if (inputs[i] != SpeakerArr::kStereo)
			return kResultFalse;
	for (int32 i = 0; i < numOuts; ++i)
		if (outputs[i] != SpeakerArr::kStereo)
			return kResultFalse;
	return SingleComponentEffect::setBusArrangements (inputs, numIns, outputs, numOuts);
}

tresult PLUGIN_API VazPlugin::canProcessSampleSize (int32 symbolicSampleSize)
{
	return symbolicSampleSize == kSample32 ? kResultTrue : kResultFalse;
}

uint32 PLUGIN_API VazPlugin::getProcessContextRequirements ()
{
	using R = IProcessContextRequirements;
	return R::kNeedProjectTimeMusic | R::kNeedBarPositionMusic | R::kNeedCycleMusic |
	       R::kNeedTimeSignature | R::kNeedTempo | R::kNeedTransportState;
}

static inline uint8 to7 (double v)
{
	int x = (int)std::lround (v * 127.0);
	return (uint8)std::max (0, std::min (127, x));
}

tresult PLUGIN_API VazPlugin::process (ProcessData& data)
{
	static thread_local std::vector<PendingEvent> events;
	if (events.capacity () < 4096)
		events.reserve (4096);
	events.clear ();

	VBParamChange paramChanges[VB_MAX_PARAM_CHANGES];
	int32 numParamChanges = 0;

	// --- parameter changes: plugin parameters and MIDI-controller parameters
	if (data.inputParameterChanges)
	{
		int32 nq = data.inputParameterChanges->getParameterCount ();
		for (int32 q = 0; q < nq; ++q)
		{
			IParamValueQueue* queue = data.inputParameterChanges->getParameterData (q);
			if (!queue)
				continue;
			ParamID id = queue->getParameterId ();
			int32 np = queue->getPointCount ();
			if (np <= 0)
				continue;
			if (id >= kMidiParamBase)
			{
				int32 rel = (int32)(id - kMidiParamBase);
				int32 ch = rel / kMidiCtrlsPerChannel;
				int32 k = rel % kMidiCtrlsPerChannel;
				if (ch >= 16)
					continue;
				for (int32 p = 0; p < np; ++p)
				{
					int32 off;
					ParamValue v;
					if (queue->getPoint (p, off, v) != kResultOk)
						continue;
					PendingEvent e {off, {0, 0, 0}};
					if (k < 128)
					{
						e.bytes[0] = (uint8)(0xB0 | ch);
						e.bytes[1] = (uint8)k;
						e.bytes[2] = to7 (v);
					}
					else if (k == 128)
					{
						e.bytes[0] = (uint8)(0xD0 | ch);
						e.bytes[1] = to7 (v);
					}
					else
					{
						int bend = (int)std::lround (v * 16383.0);
						bend = std::max (0, std::min (16383, bend));
						e.bytes[0] = (uint8)(0xE0 | ch);
						e.bytes[1] = (uint8)(bend & 0x7F);
						e.bytes[2] = (uint8)((bend >> 7) & 0x7F);
					}
					events.push_back (e);
				}
			}
			else if ((int32)id < numVstParams && numParamChanges < VB_MAX_PARAM_CHANGES)
			{
				int32 off;
				ParamValue v;
				if (queue->getPoint (np - 1, off, v) == kResultOk)
					paramChanges[numParamChanges++] = {(int32_t)id, (float)v};
			}
		}
	}

	// --- note events
	if (data.inputEvents)
	{
		int32 n = data.inputEvents->getEventCount ();
		for (int32 i = 0; i < n; ++i)
		{
			Event ev;
			if (data.inputEvents->getEvent (i, ev) != kResultOk)
				continue;
			PendingEvent e {ev.sampleOffset, {0, 0, 0}};
			switch (ev.type)
			{
				case Event::kNoteOnEvent:
				{
					uint8 vel = to7 (ev.noteOn.velocity);
					e.bytes[0] = (uint8)(0x90 | (ev.noteOn.channel & 15));
					e.bytes[1] = (uint8)(ev.noteOn.pitch & 0x7F);
					e.bytes[2] = vel ? vel : 1;
					break;
				}
				case Event::kNoteOffEvent:
					e.bytes[0] = (uint8)(0x80 | (ev.noteOff.channel & 15));
					e.bytes[1] = (uint8)(ev.noteOff.pitch & 0x7F);
					e.bytes[2] = to7 (ev.noteOff.velocity);
					break;
				case Event::kPolyPressureEvent:
					e.bytes[0] = (uint8)(0xA0 | (ev.polyPressure.channel & 15));
					e.bytes[1] = (uint8)(ev.polyPressure.pitch & 0x7F);
					e.bytes[2] = to7 (ev.polyPressure.pressure);
					break;
				default: continue;
			}
			events.push_back (e);
		}
	}
	std::stable_sort (events.begin (), events.end (),
	                  [] (const PendingEvent& a, const PendingEvent& b) { return a.offset < b.offset; });

	const int32 total = data.numSamples;
	const bool bridgeOk = client.ok ();
	VBShared* s = bridgeOk ? client.shared () : nullptr;
	const int32 nOut = s ? std::min<int32> (s->numOutputs, VB_MAX_OUTPUTS) : 0;
	const int32 nIn = s ? std::min<int32> (s->numInputs, VB_MAX_INPUTS) : 0;

	auto outPtr = [&] (int32 flat) -> float* {
		int32 bus = flat / 2, ch = flat % 2;
		if (bus >= data.numOutputs || !data.outputs[bus].channelBuffers32 ||
		    ch >= data.outputs[bus].numChannels)
			return nullptr;
		return data.outputs[bus].channelBuffers32[ch];
	};
	auto inPtr = [&] (int32 ch) -> float* {
		if (data.numInputs < 1 || !data.inputs[0].channelBuffers32 || ch >= data.inputs[0].numChannels)
			return nullptr;
		return data.inputs[0].channelBuffers32[ch];
	};

	// Zero everything first; the bridge output overwrites what it produces.
	for (int32 b = 0; b < data.numOutputs; ++b)
	{
		data.outputs[b].silenceFlags = 0;
		if (data.outputs[b].channelBuffers32)
			for (int32 c = 0; c < data.outputs[b].numChannels; ++c)
				if (data.outputs[b].channelBuffers32[c] && total > 0)
					memset (data.outputs[b].channelBuffers32[c], 0, total * sizeof (float));
	}
	if (!bridgeOk || total <= 0)
		return kResultOk;

	// --- transport
	VBTime t = {};
	double ppqPerSample = 0.0;
	if (ProcessContext* ctx = data.processContext)
	{
		int32 f = 0;
		t.samplePos = (double)ctx->projectTimeSamples;
		t.sampleRate = ctx->sampleRate;
		bool playing = (ctx->state & ProcessContext::kPlaying) != 0;
		if (playing)
			f |= kVstTransportPlaying;
		if (playing != wasPlaying)
			f |= kVstTransportChanged;
		wasPlaying = playing;
		if (ctx->state & ProcessContext::kRecording)
			f |= kVstTransportRecording;
		if (ctx->state & ProcessContext::kCycleActive)
			f |= kVstTransportCycleActive;
		if (ctx->state & ProcessContext::kTempoValid)
		{
			t.tempo = ctx->tempo;
			f |= kVstTempoValid;
		}
		if (ctx->state & ProcessContext::kProjectTimeMusicValid)
		{
			t.ppqPos = ctx->projectTimeMusic;
			f |= kVstPpqPosValid;
		}
		if (ctx->state & ProcessContext::kBarPositionValid)
		{
			t.barStartPos = ctx->barPositionMusic;
			f |= kVstBarsValid;
		}
		if (ctx->state & ProcessContext::kCycleValid)
		{
			t.cycleStartPos = ctx->cycleStartMusic;
			t.cycleEndPos = ctx->cycleEndMusic;
			f |= kVstCyclePosValid;
		}
		if (ctx->state & ProcessContext::kTimeSigValid)
		{
			t.timeSigNum = ctx->timeSigNumerator;
			t.timeSigDen = ctx->timeSigDenominator;
			f |= kVstTimeSigValid;
		}
		t.vstFlags = f;
		if (t.tempo > 0 && t.sampleRate > 0)
			ppqPerSample = t.tempo / 60.0 / t.sampleRate;
	}
	else
	{
		t.sampleRate = sampleRate;
		t.tempo = 120.0;
	}

	const DWORD timeout = data.processMode == kOffline ? 10000 : 250;
	VBAudio& a = client.audio ();
	size_t evIdx = 0;
	for (int32 pos = 0; pos < total;)
	{
		int32 n = std::min<int32> (VB_MAX_BLOCK, total - pos);
		a.numFrames = n;

		int32 ne = 0;
		while (evIdx < events.size () && events[evIdx].offset < pos + n)
		{
			if (ne < VB_MAX_EVENTS)
			{
				a.events[ne].deltaFrames = std::max<int32> (0, events[evIdx].offset - pos);
				memcpy (a.events[ne].bytes, events[evIdx].bytes, 3);
				a.events[ne].bytes[3] = 0;
				++ne;
			}
			++evIdx;
		}
		a.numEvents = ne;

		a.numParamChanges = pos == 0 ? numParamChanges : 0;
		if (pos == 0 && numParamChanges)
			memcpy (a.params, paramChanges, numParamChanges * sizeof (VBParamChange));

		a.time = t;
		a.time.samplePos = t.samplePos + pos;
		a.time.ppqPos = t.ppqPos + pos * ppqPerSample;
		if (pos)
			a.time.vstFlags &= ~kVstTransportChanged;

		for (int32 c = 0; c < nIn; ++c)
		{
			float* src = inPtr (c);
			if (src)
				memcpy (a.in[c], src + pos, n * sizeof (float));
			else
				memset (a.in[c], 0, n * sizeof (float));
		}

		if (client.runBlock (timeout))
		{
			for (int32 c = 0; c < nOut; ++c)
				if (float* dst = outPtr (c))
					memcpy (dst + pos, a.out[c], n * sizeof (float));
		}
		pos += n;
	}
	return kResultOk;
}

// ---------------------------------------------------------------------------
// State
// ---------------------------------------------------------------------------
tresult PLUGIN_API VazPlugin::getState (IBStream* state)
{
	if (!state)
		return kInvalidArgument;
	IBStreamer s (state, kLittleEndian);

	int32 kind = kStateNone;
	std::vector<uint8_t> blob;
	if (client.ok ())
	{
		if (programChunks)
		{
			VBCmd c = {};
			c.op = VB_OP_GET_CHUNK;
			c.a = 0; // whole bank
			if (client.command (c, 30000, nullptr, 0, &blob) && c.result)
				kind = kStateChunk;
		}
		else
		{
			blob.resize (numVstParams * sizeof (float));
			float* p = reinterpret_cast<float*> (blob.data ());
			for (int32 i = 0; i < numVstParams; ++i)
				p[i] = (float)parameters.getParameter (i)->getNormalized ();
			kind = kStateParams;
		}
	}
	if (kind == kStateNone && lastKind != kStateNone)
	{
		// Engine unavailable: keep whatever the project had, never wipe it.
		kind = lastKind;
		blob = lastBlob;
	}
	s.writeInt32 (kStateMagic);
	s.writeInt32 (kStateVersion);
	s.writeInt32 (pluginMode);
	s.writeInt32 (editorW);
	s.writeInt32 (editorH);
	s.writeInt32 (kind);
	s.writeInt32 ((int32)blob.size ());
	if (!blob.empty ())
		state->write (blob.data (), (int32)blob.size (), nullptr);
	s.writeInt32 (zoomPercent); // appended in v1.1; older readers ignore it
	return kResultOk;
}

tresult PLUGIN_API VazPlugin::setState (IBStream* state)
{
	if (!state)
		return kInvalidArgument;
	IBStreamer s (state, kLittleEndian);
	int32 magic = 0, version = 0, mode = 0, w = 0, h = 0, kind = 0, size = 0;
	if (!s.readInt32 (magic) || magic != kStateMagic)
		return kResultFalse;
	s.readInt32 (version);
	s.readInt32 (mode);
	s.readInt32 (w);
	s.readInt32 (h);
	s.readInt32 (kind);
	s.readInt32 (size);
	if (w > 0 && h > 0)
	{
		editorW = w;
		editorH = h;
		editorSizeStored = true;
	}
	if (size < 0 || (uint32)size > VB_DATA_MAX)
		return kResultFalse;
	std::vector<uint8_t> blob (size);
	if (size)
	{
		int32 got = 0;
		state->read (blob.data (), size, &got);
		if (got != size)
			return kResultFalse;
	}
	int32 savedZoom = 0;
	if (s.readInt32 (savedZoom) && savedZoom >= 100 && savedZoom <= 400)
		zoomPercent = savedZoom;
	lastKind = kind;
	lastBlob = blob;
	if (!client.ok ())
		return kResultFalse;

	if (kind == kStateChunk)
	{
		VBCmd c = {};
		c.op = VB_OP_SET_CHUNK;
		c.a = 0;
		client.command (c, 60000, blob.data (), (uint32_t)blob.size ());
		refreshParamsFromBridge ();
	}
	else if (kind == kStateParams)
	{
		const float* p = reinterpret_cast<const float*> (blob.data ());
		int32 n = std::min<int32> (numVstParams, size / (int32)sizeof (float));
		for (int32 i = 0; i < n; ++i)
			setParamNormalized (i, p[i]);
		// pushed to the engine on the next process() call via the host
	}
	return kResultOk;
}

void VazPlugin::refreshParamsFromBridge ()
{
	for (int32 i = 0; i < numVstParams; ++i)
	{
		VBCmd c = {};
		c.op = VB_OP_PARAM_INFO;
		c.a = i;
		if (client.command (c) && c.result)
			setParamNormalized (i, c.d);
	}
}

// ---------------------------------------------------------------------------
// Controller side
// ---------------------------------------------------------------------------
IPlugView* PLUGIN_API VazPlugin::createView (FIDString name)
{
	if (FIDStringsEqual (name, ViewType::kEditor))
		return new VazView (this);
	return nullptr;
}

tresult PLUGIN_API VazPlugin::getParamStringByValue (ParamID id, ParamValue valueNormalized,
                                                     String128 string)
{
	if ((int32)id < numVstParams && id < kMidiParamBase && client.ok ())
	{
		Parameter* p = parameters.getParameter (id);
		if (p && std::fabs (p->getNormalized () - valueNormalized) < 1e-6)
		{
			VBCmd c = {};
			c.op = VB_OP_PARAM_DISPLAY;
			c.a = id;
			if (client.command (c, 2000) && c.result && c.text[0])
			{
				UString (string, 128).fromAscii (c.text);
				return kResultTrue;
			}
		}
	}
	return SingleComponentEffect::getParamStringByValue (id, valueNormalized, string);
}

tresult PLUGIN_API VazPlugin::getMidiControllerAssignment (int32 busIndex, int16 channel,
                                                           CtrlNumber midiControllerNumber,
                                                           ParamID& id)
{
	if (busIndex != 0 || channel < 0 || channel >= 16 || midiControllerNumber < 0 ||
	    midiControllerNumber >= kMidiCtrlsPerChannel)
		return kResultFalse;
	id = kMidiParamBase + channel * kMidiCtrlsPerChannel + midiControllerNumber;
	return kResultTrue;
}

void VazPlugin::pollAutomation ()
{
	if (!client.ok ())
		return;
	VBAutoRing& r = client.shared ()->autoRing;
	while (r.readPos != r.writePos)
	{
		MemoryBarrier ();
		VBParamChange pc = r.items[r.readPos];
		r.readPos = (r.readPos + 1) % VB_AUTO_RING;
		if (pc.index < 0 || pc.index >= numVstParams)
			continue;
		beginEdit (pc.index);
		setParamNormalized (pc.index, pc.value);
		performEdit (pc.index, pc.value);
		endEdit (pc.index);
	}
}

} // namespace VazBridge
