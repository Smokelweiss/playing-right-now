/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Windows Core Audio activity layer (WASAPI session enumeration).
 * COM interfaces are declared locally to avoid depending on the C++ interface
 * headers that require <mmdeviceapi.h> ordering.
 */
#include "platform/win/core_audio.hpp"

#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <appmodel.h>
#include <objbase.h>
#include <mmdeviceapi.h>
#include <audiopolicy.h>
#include <endpointvolume.h>
#include <psapi.h>
#include <shellapi.h>
#include <shobjidl_core.h>
#include <tchar.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cwchar>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace prn::coreaudio {

namespace {

template <class T> void safe_release(T *&ptr)
{
  if (ptr) {
    ptr->Release();
    ptr = nullptr;
  }
}

std::string narrow(const WCHAR *text)
{
  if (!text)
    return {};
  int len = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
  if (len <= 1)
    return {};
  std::string out(static_cast<size_t>(len), '\0');
  WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), len, nullptr, nullptr);
  out.resize(static_cast<size_t>(len - 1));
  return out;
}

// PKEY_AppUserModel_ID. Defining the key locally keeps propkey.lib out of the
// build; only the window property store is asked for this single value.
const PROPERTYKEY kAppUserModelId = {
    {0x9F4C2855, 0x9F79, 0x4B39, {0xA8, 0xD0, 0xE1, 0xD4, 0x2D, 0xE1, 0xD5, 0xF3}}, 5};

struct WindowSearch {
  DWORD pid{0};
  std::wstring aumid;
};

BOOL CALLBACK find_window_aumid(HWND window, LPARAM param)
{
  auto *search = reinterpret_cast<WindowSearch *>(param);
  DWORD pid = 0;
  GetWindowThreadProcessId(window, &pid);
  if (pid != search->pid)
    return TRUE;
  IPropertyStore *store = nullptr;
  if (FAILED(SHGetPropertyStoreForWindow(window, IID_IPropertyStore,
                                         reinterpret_cast<void **>(&store))) ||
      !store)
    return TRUE;
  PROPVARIANT value;
  value.vt = VT_EMPTY;
  const HRESULT got = store->GetValue(kAppUserModelId, &value);
  if (SUCCEEDED(got) && value.vt == VT_LPWSTR && value.pwszVal) {
    search->aumid = value.pwszVal;
    CoTaskMemFree(value.pwszVal);
  }
  store->Release();
  return search->aumid.empty() ? TRUE : FALSE;
}

// A browser's window carries the same opaque AppUserModelID that SMTC reports
// for its media session, while the process itself has none (Firefox and
// LibreWolf both answer APPMODEL_ERROR_NO_APPLICATION). Resolving it means
// enumerating every window, so the answer is cached per process and a failed
// probe is retried only after a while: the audio session can exist before the
// browser has created its first window.
struct CachedAumid {
  std::string aumid;
  ULONGLONG probed_at{0};
};

constexpr ULONGLONG kAumidRetryMs = 5000;

std::mutex g_aumid_mutex;
std::map<DWORD, CachedAumid> g_aumid_cache;

std::string window_aumid(DWORD pid)
{
  const ULONGLONG now = GetTickCount64();
  {
    std::lock_guard<std::mutex> lock(g_aumid_mutex);
    const auto cached = g_aumid_cache.find(pid);
    if (cached != g_aumid_cache.end() &&
        (!cached->second.aumid.empty() || now - cached->second.probed_at < kAumidRetryMs))
      return cached->second.aumid;
  }

  WindowSearch search;
  search.pid = pid;
  EnumWindows(find_window_aumid, reinterpret_cast<LPARAM>(&search));
  const std::string result = narrow(search.aumid.c_str());

  std::lock_guard<std::mutex> lock(g_aumid_mutex);
  g_aumid_cache[pid] = {result, now};
  return result;
}

void forget_dead_processes(const std::vector<DWORD> &alive)
{
  std::lock_guard<std::mutex> lock(g_aumid_mutex);
  for (auto it = g_aumid_cache.begin(); it != g_aumid_cache.end();) {
    if (std::find(alive.begin(), alive.end(), it->first) == alive.end())
      it = g_aumid_cache.erase(it);
    else
      ++it;
  }
}

struct ProcessInfo {
  std::string exe_name;
  std::string aumid;
};

ProcessInfo process_info_from_pid(DWORD pid)
{
  ProcessInfo info;
  if (pid == 0)
    return info;
  HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (!process)
    return info;
  WCHAR buffer[MAX_PATH];
  if (GetModuleFileNameExW(process, nullptr, buffer, MAX_PATH) > 0) {
    const WCHAR *base = wcsrchr(buffer, L'\\');
    info.exe_name = narrow(base ? base + 1 : buffer);
    while (!info.exe_name.empty() &&
           (info.exe_name.back() == '\r' || info.exe_name.back() == '\n'))
      info.exe_name.pop_back();
  }
  // SMTC identifies a session by AppUserModelID, which for a browser is an
  // opaque id. Packaged apps expose it on the process; plain Win32 apps such
  // as Firefox and LibreWolf answer APPMODEL_ERROR_NO_APPLICATION and carry
  // the id on their windows instead.
  UINT32 length = 0;
  if (GetApplicationUserModelId(process, &length, nullptr) == ERROR_INSUFFICIENT_BUFFER &&
      length > 1) {
    std::wstring id(length, L'\0');
    if (GetApplicationUserModelId(process, &length, id.data()) == ERROR_SUCCESS) {
      // The length reported on success is the character count without the
      // terminator on some builds and with it on others; the string itself is
      // always terminated, so measure it instead of trusting the count.
      id.resize(wcsnlen(id.c_str(), id.size()));
      info.aumid = narrow(id.c_str());
    }
  }
  CloseHandle(process);
  if (info.aumid.empty())
    info.aumid = window_aumid(pid);
  return info;
}

struct ScopeExit {
  IMMDeviceEnumerator *enumerator{nullptr};
  IMMDeviceCollection *devices{nullptr};
  IMMDevice *device{nullptr};
  IAudioSessionManager2 *manager{nullptr};
  IAudioSessionEnumerator *sessions{nullptr};
  ~ScopeExit()
  {
    safe_release(sessions);
    safe_release(manager);
    safe_release(device);
    safe_release(devices);
    safe_release(enumerator);
  }
};

} // namespace

std::vector<AppAudio> snapshot()
{
  std::vector<AppAudio> result;

  // Per-call COM initialisation keeps this safe from any thread.
  const bool com_owned = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)) == S_FALSE ||
                         SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));

  ScopeExit scope;
  if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                              __uuidof(IMMDeviceEnumerator),
                              reinterpret_cast<void **>(&scope.enumerator)))
      || !scope.enumerator) {
    if (com_owned)
      CoUninitialize();
    return result;
  }

  if (FAILED(scope.enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &scope.devices)) ||
      !scope.devices) {
    if (com_owned)
      CoUninitialize();
    return result;
  }

  UINT device_count = 0;
  scope.devices->GetCount(&device_count);

  for (UINT i = 0; i < device_count; ++i) {
    scope.devices->Item(i, &scope.device);
    if (!scope.device) {
      continue;
    }

    if (FAILED(scope.device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr,
                                      reinterpret_cast<void **>(&scope.manager))) ||
        !scope.manager) {
      safe_release(scope.device);
      continue;
    }

    if (FAILED(scope.manager->GetSessionEnumerator(&scope.sessions)) || !scope.sessions) {
      safe_release(scope.manager);
      safe_release(scope.device);
      continue;
    }

    int session_count = 0;
    scope.sessions->GetCount(&session_count);

    for (int s = 0; s < session_count; ++s) {
      IAudioSessionControl *control = nullptr;
      IAudioSessionControl2 *control2 = nullptr;
      if (FAILED(scope.sessions->GetSession(s, &control)) || !control)
        continue;

      if (FAILED(control->QueryInterface(__uuidof(IAudioSessionControl2),
                                         reinterpret_cast<void **>(&control2)) ||
                     !control2)) {
        safe_release(control);
        continue;
      }

      DWORD pid = 0;
      if (FAILED(control2->GetProcessId(&pid)) || pid == 0) {
        safe_release(control2);
        safe_release(control);
        continue;
      }

      // A session per process is enough: the first relevant one wins.
      const ProcessInfo info = process_info_from_pid(pid);

      AudioSessionState state = AudioSessionStateInactive;
      control2->GetState(&state);

      AppAudio entry;
      entry.pid = static_cast<int32_t>(pid);
      entry.exe_name = info.exe_name;
      entry.display_name = info.exe_name;
      entry.aumid = info.aumid;
      entry.active = state == AudioSessionStateActive;

      // Per-session peak meter (QAI to IAudioMeterInformation).
      IAudioMeterInformation *meter = nullptr;
      if (SUCCEEDED(control->QueryInterface(__uuidof(IAudioMeterInformation),
                                            reinterpret_cast<void **>(&meter)) &&
                    meter)) {
        float peak = 0.0f;
        if (SUCCEEDED(meter->GetPeakValue(&peak)))
          entry.peak = static_cast<int32_t>(std::lround(peak * 100.0f));
        safe_release(meter);
      }

      safe_release(control2);
      safe_release(control);
      result.push_back(entry);
    }

    safe_release(scope.sessions);
    safe_release(scope.manager);
    safe_release(scope.device);
  }

  if (com_owned)
    CoUninitialize();

  // A process usually owns one session per render endpoint: the one on the
  // default device is active and carries the level, the others sit at zero.
  // Reporting one entry per process with the highest level keeps "is this app
  // audible" answerable; taking the first session used to report silence
  // whenever the inactive one came first.
  std::vector<AppAudio> merged;
  merged.reserve(result.size());
  for (auto &entry : result) {
    const auto same = std::find_if(merged.begin(), merged.end(), [&](const AppAudio &other) {
      return other.pid == entry.pid;
    });
    if (same == merged.end()) {
      merged.push_back(std::move(entry));
      continue;
    }
    // `max` is a macro in <Windows.h>; the parentheses keep std::max intact.
    same->peak = (std::max)(same->peak, entry.peak);
    same->active = same->active || entry.active;
  }

  // A reused process id must not inherit the previous owner's AUMID.
  std::vector<DWORD> alive;
  alive.reserve(merged.size());
  for (const auto &entry : merged)
    alive.push_back(static_cast<DWORD>(entry.pid));
  forget_dead_processes(alive);

  return merged;
}

} // namespace prn::coreaudio
