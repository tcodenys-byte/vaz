#include "bridgeclient.h"
#include <cstddef>
#include <initializer_list>
#include <stdio.h>
#include <string.h>

static std::wstring moduleDir ()
{
	HMODULE self = nullptr;
	GetModuleHandleExW (GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
	                        GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
	                    reinterpret_cast<LPCWSTR> (&moduleDir), &self);
	wchar_t p[MAX_PATH];
	GetModuleFileNameW (self, p, MAX_PATH);
	wchar_t* s = wcsrchr (p, L'\\');
	if (s)
		*s = 0;
	return p;
}

bool BridgeClient::start (int mode, double sampleRate, int maxBlock)
{
	stop ();
	dead = false;
	err.clear ();

	static volatile LONG counter = 0;
	wchar_t id[64];
	swprintf (id, 64, L"%08lx_%08lx_%08lx", GetCurrentProcessId (),
	          (unsigned long)InterlockedIncrement (&counter), GetTickCount ());

	wchar_t name[128];
	swprintf (name, 128, VB_NAME_SHM, id);
	ULARGE_INTEGER size;
	size.QuadPart = sizeof (VBShared);
	map = CreateFileMappingW (INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, size.HighPart,
	                          size.LowPart, name);
	if (!map)
	{
		err = "Could not create shared memory";
		return false;
	}
	shm = (VBShared*)MapViewOfFile (map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof (VBShared));
	if (!shm)
	{
		err = "Could not map shared memory";
		stop ();
		return false;
	}
	memset (shm, 0, offsetof (VBShared, audio));
	memset (&shm->audio, 0, sizeof (VBAudio));
	shm->magic = VB_MAGIC;
	shm->protocol = VB_PROTOCOL_VERSION;

	auto mk = [&] (const wchar_t* fmt) {
		swprintf (name, 128, fmt, id);
		return CreateEventW (nullptr, FALSE, FALSE, name); // auto-reset
	};
	evProc = mk (VB_NAME_EV_PROC);
	evProcDone = mk (VB_NAME_EV_PROC_DONE);
	evCmd = mk (VB_NAME_EV_CMD);
	evCmdDone = mk (VB_NAME_EV_CMD_DONE);
	if (!evProc || !evProcDone || !evCmd || !evCmdDone)
	{
		err = "Could not create IPC events";
		stop ();
		return false;
	}

	std::wstring exe = moduleDir () + L"\\VazBridge32.exe";
	wchar_t cmdline[1024];
	swprintf (cmdline, 1024, L"\"%ls\" %ls %lu", exe.c_str (), id, GetCurrentProcessId ());
	STARTUPINFOW si = {sizeof (si)};
	PROCESS_INFORMATION pi = {};
	if (!CreateProcessW (exe.c_str (), cmdline, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si,
	                     &pi))
	{
		char buf[512];
		snprintf (buf, sizeof buf,
		          "Could not start VazBridge32.exe (error %lu). It must sit next to the plugin "
		          "DLL inside the .vst3 bundle.",
		          GetLastError ());
		err = buf;
		stop ();
		return false;
	}
	CloseHandle (pi.hThread);
	process = pi.hProcess;

	// Wait for the bridge to map the memory and report in.
	for (int i = 0; i < 300 && shm->hostReady == 0; ++i)
	{
		if (WaitForSingleObject (process, 50) == WAIT_OBJECT_0)
			break;
	}
	if (shm->hostReady != 1)
	{
		err = shm->errorText[0] ? shm->errorText : "VazBridge32.exe did not start";
		stop ();
		return false;
	}

	VBCmd c = {};
	c.op = VB_OP_OPEN;
	c.a = mode;
	c.b = maxBlock;
	c.d = sampleRate;
	// VAZ may show its registration dialog while loading, so be generous.
	if (!command (c, 180000) || !c.result)
	{
		err = shm->errorText[0] ? shm->errorText : (c.text[0] ? c.text : "VAZ Modular failed to load");
		stop ();
		return false;
	}
	return true;
}

void BridgeClient::stop ()
{
	if (process)
	{
		if (shm && !dead && shm->hostReady == 1)
		{
			VBCmd c = {};
			c.op = VB_OP_QUIT;
			command (c, 3000);
		}
		if (WaitForSingleObject (process, 3000) != WAIT_OBJECT_0)
			TerminateProcess (process, 0);
		CloseHandle (process);
		process = nullptr;
	}
	if (shm)
	{
		UnmapViewOfFile (shm);
		shm = nullptr;
	}
	for (HANDLE* h : {&map, &evProc, &evProcDone, &evCmd, &evCmdDone})
	{
		if (*h)
			CloseHandle (*h);
		*h = nullptr;
	}
	stalled = false;
}

bool BridgeClient::waitWithPump (HANDLE ev, DWORD timeoutMs)
{
	HANDLE hs[2] = {ev, process};
	DWORD start = GetTickCount ();
	for (;;)
	{
		DWORD elapsed = GetTickCount () - start;
		if (elapsed >= timeoutMs)
			return false;
		DWORD r = MsgWaitForMultipleObjects (2, hs, FALSE, timeoutMs - elapsed, QS_SENDMESSAGE);
		if (r == WAIT_OBJECT_0)
			return true;
		if (r == WAIT_OBJECT_0 + 1)
		{
			dead = true;
			return false;
		}
		if (r == WAIT_OBJECT_0 + 2)
		{
			MSG m;
			PeekMessageW (&m, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
			continue;
		}
		return false;
	}
}

bool BridgeClient::command (VBCmd& c, DWORD timeoutMs, const void* dataIn, uint32_t sizeIn,
                            std::vector<uint8_t>* dataOut)
{
	std::lock_guard<std::mutex> lock (cmdMutex);
	if (!shm || dead || !process)
		return false;
	if (dataIn)
	{
		if (sizeIn > VB_DATA_MAX)
			return false;
		memcpy (shm->data, dataIn, sizeIn);
		c.dataSize = sizeIn;
	}
	shm->cmd = c;
	ResetEvent (evCmdDone);
	SetEvent (evCmd);
	if (!waitWithPump (evCmdDone, timeoutMs))
	{
		if (!dead)
			err = "VazBridge32.exe stopped responding";
		return false;
	}
	c = shm->cmd;
	if (dataOut)
	{
		uint32_t n = c.dataSize > VB_DATA_MAX ? 0 : c.dataSize;
		dataOut->assign (shm->data, shm->data + n);
	}
	return true;
}

bool BridgeClient::runBlock (DWORD timeoutMs)
{
	if (!shm || dead)
		return false;
	VBAudio& a = shm->audio;
	if (stalled)
	{
		// A previous block timed out: only continue once the bridge caught up.
		if (a.doneSeq != a.seq)
			return false;
		stalled = false;
	}
	int32_t seq = a.seq + 1;
	a.seq = seq;
	MemoryBarrier ();
	SetEvent (evProc);
	HANDLE hs[2] = {evProcDone, process};
	DWORD start = GetTickCount ();
	for (;;)
	{
		DWORD elapsed = GetTickCount () - start;
		if (elapsed >= timeoutMs)
		{
			stalled = true;
			return false;
		}
		DWORD r = WaitForMultipleObjects (2, hs, FALSE, timeoutMs - elapsed);
		if (r == WAIT_OBJECT_0)
		{
			if (a.doneSeq == seq)
				return true;
			continue; // stale signal from an earlier block
		}
		if (r == WAIT_OBJECT_0 + 1)
		{
			dead = true;
			err = "VazBridge32.exe crashed or exited";
			return false;
		}
		stalled = true;
		return false;
	}
}
