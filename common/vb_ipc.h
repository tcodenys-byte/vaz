// Shared-memory protocol between the 64-bit VST3 plugin and the 32-bit bridge
// host (VazBridge32.exe). Every struct uses fixed-size fields only so the
// layout is identical in 32-bit and 64-bit builds.
#pragma once
#include <stdint.h>

#define VB_MAGIC 0x315A4256u /* 'VBZ1' */
#define VB_PROTOCOL_VERSION 1

#define VB_MAX_INPUTS 2
#define VB_MAX_OUTPUTS 32
#define VB_MAX_BLOCK 4096
#define VB_MAX_EVENTS 1024
#define VB_MAX_PARAM_CHANGES 512
#define VB_AUTO_RING 1024
#define VB_DATA_MAX (32u * 1024u * 1024u) // chunk transfer buffer

// VAZ Modular plugin modes (the constant each original stub DLL passes to
// VazModCore.dll!CreateVAZModVST).
enum VBMode
{
	VB_MODE_INSTRUMENT = 0, // VAZModularVSTi.dll
	VB_MODE_EFFECT = 1,     // VAZModularEffect.dll
	VB_MODE_32OUT = 3,      // VAZModularVSTi32Out.dll
};

#pragma pack(push, 8)

struct VBMidi
{
	int32_t deltaFrames;
	uint8_t bytes[4];
};

struct VBParamChange
{
	int32_t index;
	float value;
};

struct VBTime
{
	double samplePos;
	double sampleRate;
	double ppqPos;
	double tempo;
	double barStartPos;
	double cycleStartPos;
	double cycleEndPos;
	int32_t timeSigNum;
	int32_t timeSigDen;
	int32_t vstFlags; // already translated to VstTimeInfo flags
	int32_t pad;
};

struct VBAudio
{
	int32_t numFrames;
	int32_t numEvents;
	int32_t numParamChanges;
	volatile int32_t seq;     // incremented by the plugin for every block
	volatile int32_t doneSeq; // set to seq by the bridge when the block is done
	int32_t pad[3];
	VBTime time;
	VBMidi events[VB_MAX_EVENTS];
	VBParamChange params[VB_MAX_PARAM_CHANGES];
	float in[VB_MAX_INPUTS][VB_MAX_BLOCK];
	float out[VB_MAX_OUTPUTS][VB_MAX_BLOCK];
};

// Single-producer (bridge GUI thread) / single-consumer (plugin UI thread)
// ring of parameter edits made inside the VAZ editor.
struct VBAutoRing
{
	volatile int32_t writePos;
	volatile int32_t readPos;
	VBParamChange items[VB_AUTO_RING];
};

enum VBOp
{
	VB_OP_NONE = 0,
	VB_OP_OPEN,          // a = mode, d = sample rate, b = max block
	VB_OP_SET_SETUP,     // d = sample rate, b = max block
	VB_OP_ACTIVE,        // a = 0/1 (effMainsChanged + start/stopProcess)
	VB_OP_GET_CHUNK,     // a = 0 bank / 1 program -> data, dataSize
	VB_OP_SET_CHUNK,     // a = 0 bank / 1 program, data, dataSize
	VB_OP_PARAM_INFO,    // a = index -> text (name), text2 (label), d = value
	VB_OP_PARAM_DISPLAY, // a = index -> text
	VB_OP_EDIT_OPEN,     // a = parent HWND, b = zoom % (100 = embedded) -> a = editor HWND, b = width, c = height
	VB_OP_EDIT_CLOSE,
	VB_OP_EDIT_RESIZE,   // b = width, c = height
	VB_OP_SET_PROGRAM,   // a = index
	VB_OP_GET_PROGRAM,   // -> a
	VB_OP_PROGRAM_NAME,  // a = index -> text
	VB_OP_QUIT,
	VB_OP_SET_ZOOM, // b = zoom percent (custom-zoom editor only)
};

// Custom zoom: the plugin forwards mouse/keyboard input to the bridge's
// off-screen editor window with these posted messages (WM_APP + n).
// Mouse coordinates are already divided by the zoom (VAZ client pixels).
enum VBInputMsg
{
	VB_WM_MOUSE = 0x8000 + 10,   // wParam = MAKEWPARAM(msg, keys), lParam = MAKELPARAM(x, y)
	VB_WM_WHEEL = 0x8000 + 11,   // wParam = MAKEWPARAM(keys, delta), lParam = MAKELPARAM(x, y)
	VB_WM_LEAVE = 0x8000 + 12,   // mouse left the editor area
	VB_WM_KEYDOWN = 0x8000 + 13, // wParam/lParam as in the original key message
	VB_WM_KEYUP = 0x8000 + 14,
	VB_WM_CHAR = 0x8000 + 15,
};

struct VBCmd
{
	int32_t op;
	int32_t result; // 1 = ok, 0 = failed
	int64_t a, b, c;
	double d;
	uint32_t dataSize;
	uint32_t pad;
	char text[512];
	char text2[64];
};

struct VBShared
{
	uint32_t magic;
	uint32_t protocol;
	volatile int32_t hostReady; // 1 = bridge running, -1 = bridge failed (see errorText)
	volatile int32_t hostAlive;

	// Filled by VB_OP_OPEN
	int32_t numInputs, numOutputs, numParams, numPrograms;
	int32_t flags, uniqueID, version, hasEditor;
	char effectName[64];
	char vendor[64];
	char errorText[512];

	// Editor size requests coming from the plugin (audioMasterSizeWindow)
	volatile int32_t sizeReqW, sizeReqH, sizeReqSeq, pad1;

	VBAutoRing autoRing;
	VBCmd cmd;
	VBAudio audio;
	uint8_t data[VB_DATA_MAX];
};

#pragma pack(pop)

// The layout must be identical in the 32-bit bridge and the 64-bit plugin.
#ifdef __cplusplus
#include <cstddef>
static_assert(sizeof(VBShared)==34133408,"sizeof(VBShared)");
static_assert(offsetof(VBShared,hostReady)==8,"offsetof(VBShared,hostReady)");
static_assert(offsetof(VBShared,effectName)==48,"offsetof(VBShared,effectName)");
static_assert(offsetof(VBShared,sizeReqSeq)==696,"offsetof(VBShared,sizeReqSeq)");
static_assert(offsetof(VBShared,autoRing)==704,"offsetof(VBShared,autoRing)");
static_assert(offsetof(VBShared,cmd)==8904,"offsetof(VBShared,cmd)");
static_assert(offsetof(VBShared,audio)==9528,"offsetof(VBShared,audio)");
static_assert(offsetof(VBShared,data)==578976,"offsetof(VBShared,data)");
static_assert(offsetof(VBAudio,time)==32,"offsetof(VBAudio,time)");
static_assert(offsetof(VBAudio,events)==104,"offsetof(VBAudio,events)");
static_assert(offsetof(VBAudio,params)==8296,"offsetof(VBAudio,params)");
static_assert(offsetof(VBAudio,in)==12392,"offsetof(VBAudio,in)");
static_assert(offsetof(VBAudio,out)==45160,"offsetof(VBAudio,out)");
static_assert(offsetof(VBCmd,a)==8,"offsetof(VBCmd,a)");
static_assert(offsetof(VBCmd,d)==32,"offsetof(VBCmd,d)");
static_assert(offsetof(VBCmd,text)==48,"offsetof(VBCmd,text)");
#endif

// Kernel object names; %s is the per-instance id.
#define VB_NAME_SHM L"Local\\VazBridge_%s_shm"
#define VB_NAME_EV_PROC L"Local\\VazBridge_%s_proc"
#define VB_NAME_EV_PROC_DONE L"Local\\VazBridge_%s_procdone"
#define VB_NAME_EV_CMD L"Local\\VazBridge_%s_cmd"
#define VB_NAME_EV_CMD_DONE L"Local\\VazBridge_%s_cmddone"
