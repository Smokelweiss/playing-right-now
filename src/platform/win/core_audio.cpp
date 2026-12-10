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
#include <objbase.h>
#include <mmdeviceapi.h>
#include <audiopolicy.h>
#include <endpointvolume.h>
#include <psapi.h>
#include <tchar.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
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

std::string exe_name_from_pid(DWORD pid)
{
  if (pid == 0)
    return {};
  std::string name;
  HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (!process)
    return {};
  WCHAR buffer[MAX_PATH];
  if (GetModuleFileNameExW(process, nullptr, buffer, MAX_PATH) > 0) {
    const WCHAR *base = wcsrchr(buffer, L'\\');
    name = narrow(base ? base + 1 : buffer);
    while (!name.empty() && (name.back() == '\r' || name.back() == '\n'))
      name.pop_back();
  }
  CloseHandle(process);
  return name;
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
      const auto name = exe_name_from_pid(pid);

      AudioSessionState state = AudioSessionStateInactive;
      control2->GetState(&state);

      AppAudio entry;
      entry.pid = static_cast<int32_t>(pid);
      entry.exe_name = name;
      entry.display_name = name;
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

  return result;
}

} // namespace prn::coreaudio
