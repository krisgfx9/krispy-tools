#pragma once
// Per-app volume (like Windows' Volume Mixer): the apps that have audio sessions on the playback devices, one
// entry per app (Chrome's processes together), with their volume and mute, plus the default device's master
// volume. Runs Core Audio on its own MTA thread (session notifications only arrive there) and follows
// Windows' change notifications, so new apps appear and changes made elsewhere show up without polling
// the endpoints. The UI thread reads snapshots and queues changes; nothing here blocks it.
#include <windows.h>

#include <string>
#include <vector>

#include "app_volume_model.h"

namespace app_volume {

struct Snapshot {
    bool ready = false;            // the first enumeration is done
    bool masterPresent = false;    // there is a default playback device
    float masterVolume = 0;        // 0..1, the endpoint's scalar (what the Windows volume flyout shows)
    bool masterMuted = false;
    std::wstring deviceName;       // "Speakers (Realtek(R) Audio)"
    std::vector<App> apps;         // one per app, sorted by name, system sounds last
    unsigned version = 0;          // changes whenever anything above changes
};

// Posts `msg` to `hwnd` whenever the snapshot changes. The worker runs while anyone is subscribed (or
// "Remember app volumes" is on). Call on the UI thread.
void Subscribe(HWND hwnd, UINT msg);
void Unsubscribe(HWND hwnd);
Snapshot Get();

// Queued for the worker; the snapshot follows through Windows' notifications. `key` is App::key.
void SetVolume(const std::wstring& key, float scalar);
void SetMute(const std::wstring& key, bool muted);
void SetMasterVolume(float scalar);
void SetMasterMute(bool muted);

// "Remember app volumes" (off by default; registry RememberAppVolumes, the levels in AppVolumes): when an
// app starts a new audio session, its last level is put back. Reads the setting on first use.
bool Remember();
void SetRemember(bool on);
void Init();      // at startup: starts the worker if the setting is on
void Shutdown();  // at exit: stops the worker whoever still uses it

}  // namespace app_volume
