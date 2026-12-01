#pragma once

#include <windows.h>
#include <mmdeviceapi.h>
#include <audiopolicy.h>
#include <endpointvolume.h>
#include <wrl/client.h>

#include <string>
#include <vector>

struct AudioSession {
    DWORD pid = 0;
    std::wstring name;
    float volume = 1.0f;
    bool muted = false;
    float peak = 0.0f;
    Microsoft::WRL::ComPtr<ISimpleAudioVolume> volume_iface;
};

// All functions expect COM to be initialized (MTA) by the caller.
std::vector<AudioSession> ListAudioSessions();
std::vector<AudioSession> FindAudioSessions(DWORD pid, const std::wstring& name);

bool SetSessionVolume(const AudioSession& session, float volume);
std::wstring ProcessName(DWORD pid);
std::wstring DefaultOutputName();

// Crash recovery: the file is written while the source is ducked and removed
// only after the volume has been restored successfully.
bool RecoverDuckedVolume();
void SaveDuckState(const std::wstring& process_name, float volume, DWORD owner_pid);
void ClearDuckState();
bool DuckStateExists();
bool StartDuckWatchdog();
