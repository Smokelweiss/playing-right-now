/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Starts the lookup helper and reads its verdict. The helper is looked up next
 * to the plugin module, not next to obs64.exe, because OBS installs plugins
 * into their own folder. Windows-only: elsewhere the lookup runs in-process.
 */
#include "core/lookup_process.hpp"

#include <string>

#define NOMINMAX
#include <windows.h>

namespace prn {
namespace {

// The helper may make two HTTPS attempts (the proxy retry owns that decision)
// and needs a moment to start, so it gets more than the request timeout.
constexpr DWORD kBudgetMs = 25000;
constexpr std::size_t kMaxAnswerBytes = 4096;
constexpr wchar_t kHelperName[] = L"playing-right-now-lookup.exe";
constexpr wchar_t kPluginModule[] = L"playing-right-now.dll";

// Folder of the module that contains the plugin (inside OBS) or the executable
// (the CLI and tests), so the helper is found in both layouts.
std::wstring module_directory()
{
  HMODULE module = GetModuleHandleW(kPluginModule);
  if (!module)
    module = GetModuleHandleW(nullptr);
  wchar_t path[MAX_PATH * 4];
  if (!module ||
      !GetModuleFileNameW(module, path, static_cast<DWORD>(sizeof(path) / sizeof(path[0]))))
    return {};
  std::wstring text(path);
  const std::size_t slash = text.find_last_of(L"\\/");
  if (slash == std::wstring::npos)
    return {};
  text.resize(slash + 1);
  return text;
}

// Absolute path of the helper, or empty when OBS has no module path (cannot
// happen in practice, but a bad path must not crash the loader).
std::wstring helper_path()
{
  const std::wstring directory = module_directory();
  if (directory.empty())
    return {};
  return directory + kHelperName;
}

// A track title with a line break would desync the two-line protocol.
std::string escape_line(const std::string &text)
{
  std::string out;
  out.reserve(text.size());
  for (const char ch : text)
    out += (ch == '\n' || ch == '\r') ? ' ' : ch;
  return out;
}

void terminate(HANDLE process)
{
  if (!process)
    return;
  TerminateProcess(process, 1);
  WaitForSingleObject(process, 1000);
}

} // namespace

bool external_lookup_available()
{
  const std::wstring exe = helper_path();
  if (exe.empty())
    return false;
  const DWORD attributes = GetFileAttributesW(exe.c_str());
  return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
}

namespace {

// Starts the helper, writes `request` to it and collects its whole answer.
// Returns false with `error` set when the helper is missing, cannot start, is
// cancelled or times out.
bool run_helper(const std::string &request, const std::atomic<bool> *cancel,
                std::string &answer, std::string &error)
{
  answer.clear();
  error.clear();

  const std::wstring exe = helper_path();
  if (exe.empty())
    return false;
  const DWORD attributes = GetFileAttributesW(exe.c_str());
  if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY)) {
    error = "helper not installed next to the plugin";
    return false;
  }

  SECURITY_ATTRIBUTES inherit{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
  HANDLE request_read = nullptr;
  HANDLE request_write = nullptr;
  HANDLE answer_read = nullptr;
  HANDLE answer_write = nullptr;
  if (!CreatePipe(&request_read, &request_write, &inherit, 0)) {
    error = "helper pipes failed";
    return false;
  }
  if (!CreatePipe(&answer_read, &answer_write, &inherit, 0)) {
    CloseHandle(request_read);
    CloseHandle(request_write);
    error = "helper pipes failed";
    return false;
  }
  // The child must inherit only the two ends it uses; an inherited copy of the
  // others would keep the request pipe open and hide the end-of-input.
  SetHandleInformation(request_write, HANDLE_FLAG_INHERIT, 0);
  SetHandleInformation(answer_read, HANDLE_FLAG_INHERIT, 0);

  STARTUPINFOW info{};
  info.cb = sizeof(info);
  info.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
  info.wShowWindow = SW_HIDE;
  info.hStdInput = request_read;
  info.hStdOutput = answer_write;
  info.hStdError = answer_write;

  PROCESS_INFORMATION process{};
  std::wstring command = L"\"" + exe + L"\"";
  const BOOL launched =
      CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, TRUE,
                     CREATE_NO_WINDOW, nullptr, nullptr, &info, &process);
  CloseHandle(request_read);
  CloseHandle(answer_write);
  if (!launched) {
    CloseHandle(request_write);
    CloseHandle(answer_read);
    error = "helper did not start (error " +
                std::to_string(static_cast<int>(GetLastError())) + ")";
    return false;
  }

  DWORD written = 0;
  const bool sent = WriteFile(request_write, request.data(),
                              static_cast<DWORD>(request.size()), &written, nullptr) &&
                    written == request.size();
  CloseHandle(request_write);

  bool cancelled = false;
  bool timed_out = false;
  const ULONGLONG deadline = GetTickCount64() + kBudgetMs;
  // Wait for the helper to finish before reading. Waiting first avoids a race
  // where an exit code is visible a moment before the buffered verdict is
  // readable, which used to lose the answer every so often.
  while (true) {
    if (cancel && cancel->load()) {
      cancelled = true;
      break;
    }
    if (WaitForSingleObject(process.hProcess, 100) == WAIT_OBJECT_0)
      break;
    if (GetTickCount64() > deadline) {
      timed_out = true;
      break;
    }
  }

  if (cancelled || timed_out) {
    CloseHandle(answer_read);
    terminate(process.hProcess);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    error = cancelled ? "helper cancelled" : "helper timed out";
    return false;
  }

  // The helper is gone and its stdout end is closed, so a blocking read
  // returns whatever it printed and then reports end-of-file.
  while (answer.size() < kMaxAnswerBytes) {
    char buffer[512];
    DWORD read = 0;
    if (!ReadFile(answer_read, buffer, sizeof(buffer), &read, nullptr) || read == 0)
      break;
    answer.append(buffer, read);
  }
  CloseHandle(answer_read);

  WaitForSingleObject(process.hProcess, 2000);
  CloseHandle(process.hThread);
  CloseHandle(process.hProcess);

  if (!sent) {
    error = "helper request not written";
    return false;
  }
  return true;
}

} // namespace

bool run_external_lookup(const std::string &title, const std::string &artist,
                         const std::atomic<bool> *cancel, ExternalLookup &out)
{
  out.outcome = LookupOutcome::Unknown;
  out.error.clear();
  out.transport_failure = false;
  if (!external_lookup_enabled() || title.empty())
    return false;

  std::string answer;
  std::string error;
  if (!run_helper(escape_line(title) + '\n' + escape_line(artist) + '\n', cancel, answer,
                  error)) {
    out.error = error;
    return false;
  }
  if (!parse_helper_answer(answer, out)) {
    out.error = "helper produced no verdict";
    return false;
  }
  return true;
}

bool run_external_identify(const std::string &page_title, const std::string &artist,
                           int64_t duration_ms, const std::atomic<bool> *cancel,
                           ExternalIdentify &out)
{
  out.verdict = IdentifyVerdict::Unknown;
  out.title.clear();
  out.error.clear();
  out.transport_failure = false;
  if (!external_lookup_enabled() || page_title.empty() || duration_ms <= 0)
    return false;

  std::string request = "identify\n";
  request += escape_line(page_title) + '\n' + escape_line(artist) + '\n';
  request += std::to_string(duration_ms) + '\n';

  std::string answer;
  std::string error;
  if (!run_helper(request, cancel, answer, error)) {
    out.error = error;
    return false;
  }
  // An older helper answers an identify request with a music verdict; that is
  // no title, so the caller runs the lookup itself.
  if (!parse_identify_answer(answer, out)) {
    out.error = "helper produced no answer";
    return false;
  }
  return true;
}

} // namespace prn
