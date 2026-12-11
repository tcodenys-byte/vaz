#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mutex>
#include <string>
#include <vector>
#include "../common/vb_ipc.h"

// Owns the 32-bit VazBridge32.exe process and the shared-memory channel to it.
class BridgeClient
{
public:
	BridgeClient () = default;
	~BridgeClient () { stop (); }

	// Launch the bridge, load VAZ Modular in the given mode. On failure,
	// error() describes what went wrong (shown in the editor).
	bool start (int mode, double sampleRate, int maxBlock);
	void stop ();

	bool ok () const { return shm && !dead; }
	const std::string& error () const { return err; }
	VBShared* shared () { return shm; }

	// Synchronous command. 'c' is copied into shared memory and the reply copied
	// back. Optional payload in/out uses the shared data area. While waiting,
	// messages sent to this thread are dispatched (needed because the bridge
	// creates a child window of our window across process boundaries).
	bool command (VBCmd& c, DWORD timeoutMs = 10000, const void* dataIn = nullptr,
	              uint32_t sizeIn = 0, std::vector<uint8_t>* dataOut = nullptr);

	// Audio thread: shared audio block is filled by the caller, then run().
	VBAudio& audio () { return shm->audio; }
	bool runBlock (DWORD timeoutMs);

private:
	bool waitWithPump (HANDLE ev, DWORD timeoutMs);

	HANDLE map = nullptr;
	HANDLE evProc = nullptr, evProcDone = nullptr, evCmd = nullptr, evCmdDone = nullptr;
	HANDLE process = nullptr;
	VBShared* shm = nullptr;
	std::mutex cmdMutex;
	bool dead = false;
	bool stalled = false;
	std::string err;
};
