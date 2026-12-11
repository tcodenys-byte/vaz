// Minimal, independently written declarations of the legacy VST 2.x binary
// interface (struct layouts, opcodes and flags) needed to host a VST2 plugin.
// Written from public documentation of the ABI; contains no Steinberg SDK code.
#pragma once
#include <stdint.h>

#if defined(_WIN32) && !defined(_WIN64)
#define VST2CALL __cdecl
#else
#define VST2CALL
#endif

struct AEffect;
typedef intptr_t(VST2CALL* AudioMasterCallback)(AEffect*, int32_t opcode, int32_t index,
                                                 intptr_t value, void* ptr, float opt);
typedef intptr_t(VST2CALL* AEffectDispatcherProc)(AEffect*, int32_t opcode, int32_t index,
                                                   intptr_t value, void* ptr, float opt);
typedef void(VST2CALL* AEffectProcessProc)(AEffect*, float** in, float** out, int32_t frames);
typedef void(VST2CALL* AEffectSetParameterProc)(AEffect*, int32_t index, float value);
typedef float(VST2CALL* AEffectGetParameterProc)(AEffect*, int32_t index);

#define kEffectMagic 0x56737450 /* 'VstP' */

#pragma pack(push, 8)
struct AEffect
{
	int32_t magic;
	AEffectDispatcherProc dispatcher;
	AEffectProcessProc process; // deprecated accumulating process
	AEffectSetParameterProc setParameter;
	AEffectGetParameterProc getParameter;
	int32_t numPrograms;
	int32_t numParams;
	int32_t numInputs;
	int32_t numOutputs;
	int32_t flags;
	intptr_t resvd1;
	intptr_t resvd2;
	int32_t initialDelay;
	int32_t realQualities;
	int32_t offQualities;
	float ioRatio;
	void* object;
	void* user;
	int32_t uniqueID;
	int32_t version;
	AEffectProcessProc processReplacing;
	void* processDoubleReplacing;
	char future[56];
};

struct ERect
{
	int16_t top, left, bottom, right;
};

struct VstEvent
{
	int32_t type;
	int32_t byteSize;
	int32_t deltaFrames;
	int32_t flags;
	char data[16];
};

struct VstMidiEvent
{
	int32_t type; // kVstMidiType
	int32_t byteSize;
	int32_t deltaFrames;
	int32_t flags;
	int32_t noteLength;
	int32_t noteOffset;
	char midiData[4];
	char detune;
	char noteOffVelocity;
	char reserved1;
	char reserved2;
};

struct VstEvents
{
	int32_t numEvents;
	intptr_t reserved;
	VstEvent* events[2]; // actually numEvents entries
};

struct VstTimeInfo
{
	double samplePos;
	double sampleRate;
	double nanoSeconds;
	double ppqPos;
	double tempo;
	double barStartPos;
	double cycleStartPos;
	double cycleEndPos;
	int32_t timeSigNumerator;
	int32_t timeSigDenominator;
	int32_t smpteOffset;
	int32_t smpteFrameRate;
	int32_t samplesToNextClock;
	int32_t flags;
};
#pragma pack(pop)

enum
{
	kVstMidiType = 1,
};

enum // AEffect flags
{
	effFlagsHasEditor = 1 << 0,
	effFlagsCanReplacing = 1 << 4,
	effFlagsProgramChunks = 1 << 5,
	effFlagsIsSynth = 1 << 8,
	effFlagsNoSoundInStop = 1 << 9,
};

enum // dispatcher opcodes
{
	effOpen = 0,
	effClose = 1,
	effSetProgram = 2,
	effGetProgram = 3,
	effSetProgramName = 4,
	effGetProgramName = 5,
	effGetParamLabel = 6,
	effGetParamDisplay = 7,
	effGetParamName = 8,
	effSetSampleRate = 10,
	effSetBlockSize = 11,
	effMainsChanged = 12,
	effEditGetRect = 13,
	effEditOpen = 14,
	effEditClose = 15,
	effEditIdle = 19,
	effGetChunk = 23,
	effSetChunk = 24,
	effProcessEvents = 25,
	effCanBeAutomated = 26,
	effGetProgramNameIndexed = 29,
	effGetEffectName = 45,
	effGetVendorString = 47,
	effGetProductString = 48,
	effGetVendorVersion = 49,
	effCanDo = 51,
	effGetVstVersion = 58,
	effStartProcess = 71,
	effStopProcess = 72,
};

enum // audioMaster opcodes
{
	audioMasterAutomate = 0,
	audioMasterVersion = 1,
	audioMasterCurrentId = 2,
	audioMasterIdle = 3,
	audioMasterWantMidi = 6,
	audioMasterGetTime = 7,
	audioMasterProcessEvents = 8,
	audioMasterIOChanged = 13,
	audioMasterNeedIdle = 14,
	audioMasterSizeWindow = 15,
	audioMasterGetSampleRate = 16,
	audioMasterGetBlockSize = 17,
	audioMasterGetInputLatency = 18,
	audioMasterGetOutputLatency = 19,
	audioMasterGetCurrentProcessLevel = 23,
	audioMasterGetAutomationState = 24,
	audioMasterGetVendorString = 32,
	audioMasterGetProductString = 33,
	audioMasterGetVendorVersion = 34,
	audioMasterCanDo = 37,
	audioMasterGetLanguage = 38,
	audioMasterGetDirectory = 41,
	audioMasterUpdateDisplay = 42,
	audioMasterBeginEdit = 43,
	audioMasterEndEdit = 44,
};

enum // VstTimeInfo flags
{
	kVstTransportChanged = 1,
	kVstTransportPlaying = 1 << 1,
	kVstTransportCycleActive = 1 << 2,
	kVstTransportRecording = 1 << 3,
	kVstNanosValid = 1 << 8,
	kVstPpqPosValid = 1 << 9,
	kVstTempoValid = 1 << 10,
	kVstBarsValid = 1 << 11,
	kVstCyclePosValid = 1 << 12,
	kVstTimeSigValid = 1 << 13,
};
