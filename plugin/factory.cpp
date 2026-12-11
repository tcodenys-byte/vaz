#include "vazplugin.h"
#include "version.h"
#include "public.sdk/source/main/pluginfactory.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"

using namespace Steinberg;
using namespace Steinberg::Vst;
using namespace VazBridge;

// Class IDs (randomly generated, never change them or projects lose the plugin)
static const FUID kInstrumentUID (0x7A1C5E21, 0x4B0D4F7E, 0x9C3A2D61, 0x0E5B8F14);
static const FUID kEffectUID (0x3F9B6A02, 0xD14E4C88, 0xA75E0B39, 0x6C2F1D57);
static const FUID k32OutUID (0xC4E1209B, 0x6A3D47F2, 0x8B915E0C, 0x2D7A4E63);

bool InitModule () { return true; }
bool DeinitModule () { return true; }

BEGIN_FACTORY_DEF (VAZB_VENDOR, VAZB_URL, VAZB_EMAIL)

	DEF_CLASS2 (INLINE_UID_FROM_FUID (kInstrumentUID), PClassInfo::kManyInstances,
	            kVstAudioEffectClass, "VAZ Modular", 0, PlugType::kInstrumentSynth,
	            VAZB_VERSION_STR, kVstVersionString, VazPlugin::createInstrument)

	DEF_CLASS2 (INLINE_UID_FROM_FUID (k32OutUID), PClassInfo::kManyInstances,
	            kVstAudioEffectClass, "VAZ Modular 32-Out", 0, PlugType::kInstrumentSynth,
	            VAZB_VERSION_STR, kVstVersionString, VazPlugin::create32Out)

	DEF_CLASS2 (INLINE_UID_FROM_FUID (kEffectUID), PClassInfo::kManyInstances,
	            kVstAudioEffectClass, "VAZ Modular FX", 0, PlugType::kFx, VAZB_VERSION_STR,
	            kVstVersionString, VazPlugin::createEffect)

END_FACTORY
