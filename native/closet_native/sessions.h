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

struct AudioEndpoint {
    std::wstring id;
    std::wstring name;
};

// All functions expect COM to be initialized (MTA) by the caller.
std::vector<AudioSession> ListAudioSessions();
std::vector<AudioSession> FindAudioSessions(DWORD pid, const std::wstring& name);

std::vector<AudioEndpoint> ListRenderEndpoints();
bool FindVirtualCable(AudioEndpoint& endpoint);
bool GetProcessDefaultEndpoint(DWORD pid, std::wstring& device_id);
bool SetProcessDefaultEndpoint(DWORD pid, const std::wstring& device_id, std::wstring& error);
bool ClearProcessDefaultEndpoint(DWORD pid, std::wstring& error);

bool SetSessionVolume(const AudioSession& session, float volume);
std::wstring ProcessName(DWORD pid);
std::wstring DefaultOutputName();

// Crash recovery: the file is written while the source is ducked and removed
// only after the volume has been restored successfully.
bool RecoverDuckedVolume();
void SaveDuckState(const std::wstring& process_name, float volume, DWORD owner_pid);
void ClearDuckState();
bool DuckStateExists();

// Crash recovery for the virtual-cable route. The previous per-app endpoint is
// written before routing and removed only after it has been restored.
bool RecoverRoutedEndpoint();
void SaveRouteState(const std::wstring& process_name, DWORD pid,
                    const std::wstring& previous_device, DWORD owner_pid);
void ClearRouteState();
bool RouteStateExists();

bool StartDuckWatchdog();
