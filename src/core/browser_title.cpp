/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "core/browser_title.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>

#if defined(_WIN32)
#define NOMINMAX
#include <windows.h>

#include <map>
#endif

namespace prn {
namespace {

constexpr const char *kSites[] = {"YouTube Music", "YouTube"};
// Browsers separate the page title from the site name with a dash, a pipe or
// a middle dot. Windows uses all of them depending on the browser and the
// locale, so every separator is accepted for every site.
constexpr const char *kSeparators[] = {" - ", " | ", " \xE2\x80\x93 ", " \xE2\x80\x94 ",
                                       " \xC2\xB7 "};
constexpr std::size_t kMaxTitles = 4;
constexpr std::size_t kMaxWindowTitle = 1024;

std::string trim(const std::string &text)
{
  std::size_t begin = 0;
  std::size_t end = text.size();
  while (begin < end && std::isspace(static_cast<unsigned char>(text[begin]))
         != 0)
    ++begin;
  while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1])) != 0)
    --end;
  return text.substr(begin, end - begin);
}

// Browsers prefix a window title with the unread-notification count ("(3) ").// A real page title may start with parentheses as well, so only a short run of
// digits followed by a space counts as that prefix.
std::string strip_notification_count(const std::string &text)
{
  if (text.size() >= 4 && text[0] == '(') {
    std::size_t digits = 0;
    std::size_t pos = 1;
    while (pos < text.size() && std::isdigit(static_cast<unsigned char>(text[pos])) != 0) {
      ++pos;
      ++digits;
    }
    if (digits >= 1 && digits <= 3 && pos + 1 < text.size() && text[pos] == ')' &&
        text[pos + 1] == ' ')
      return text.substr(pos + 2);
  }
  return text;
}

} // namespace

bool strip_media_page_suffix(const std::string &window_title, std::string &page_title)
{
  page_title.clear();
  const std::string caption = trim(strip_notification_count(trim(window_title)));
  if (caption.empty())
    return false;

  for (const char *site : kSites) {
    for (const char *separator : kSeparators) {
      const std::string suffix = std::string(separator) + site;
      // The rightmost site wins: a page title may itself contain "- YouTube".
      const std::size_t at = caption.rfind(suffix);
      if (at == std::string::npos)
        continue;
      const std::string page = trim(caption.substr(0, at));
      if (page.empty())
        return false;

      // Firefox and LibreWolf append their product name to the caption
      // ("<page> - YouTube - LibreWolf"), so one more single segment is
      // allowed after the site. Anything longer belongs to another page.
      const std::string tail = caption.substr(at + suffix.size());
      if (!trim(tail).empty()) {
        std::size_t tail_separator = 0;
        for (const char *candidate : kSeparators) {
          const std::size_t length = std::strlen(candidate);
          if (tail.compare(0, length, candidate) == 0) {
            tail_separator = length;
            break;
          }
        }
        if (tail_separator == 0)
          continue;
        const std::string name = trim(tail.substr(tail_separator));
        bool single = !name.empty();
        for (const char *candidate : kSeparators) {
          if (name.find(candidate) != std::string::npos) {
            single = false;
            break;
          }
        }
        if (!single)
          continue;
      }
      page_title = page;
      return true;
    }
  }
  return false;
}

#if defined(_WIN32)
namespace {

constexpr const char *kBrowserExes[] = {
    "firefox.exe",        "librewolf.exe",  "waterfox.exe",  "floorp.exe",
    "icecat.exe",         "palemoon.exe",   "basilisk.exe",  "seamonkey.exe",
    "chrome.exe",         "chromium.exe",   "msedge.exe",    "brave.exe",
    "vivaldi.exe",        "opera.exe",      "opera_gx.exe",  "thorium.exe",
    "yandex.exe",         "yandexbrowser.exe", "arc.exe",    "sidekick.exe",
    "iridium.exe",        "ungoogled-chromium.exe"};

bool is_browser_exe(const std::string &exe)
{
  for (const char *name : kBrowserExes) {
    if (exe == name)
      return true;
  }
  return false;
}

std::string utf8_of(const std::wstring &text)
{
  if (text.empty())
    return {};
  const int size = static_cast<int>(text.size());
  std::string out(static_cast<std::size_t>(size) * 3 + 4, '\0');
  const int written = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), size, out.data(),
                                          static_cast<int>(out.size()), nullptr, nullptr);
  if (written <= 0)
    return {};
  out.resize(static_cast<std::size_t>(written));
  return out;
}

// Lower-cased base name of the image a process runs, e.g. "librewolf.exe".
bool process_exe(int32_t pid, std::string &exe)
{
  if (pid <= 0)
    return false;
  const HANDLE process =
      OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
  if (!process)
    return false;
  wchar_t path[MAX_PATH * 2];
  DWORD size = static_cast<DWORD>(sizeof(path) / sizeof(path[0]));
  const bool ok = QueryFullProcessImageNameW(process, 0, path, &size) != 0;
  CloseHandle(process);
  if (!ok || size == 0)
    return false;

  std::wstring wide(path, size);
  const std::size_t slash = wide.find_last_of(L"\\/");
  if (slash != std::wstring::npos)
    wide.erase(0, slash + 1);
  exe = utf8_of(wide);
  for (char &c : exe)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return !exe.empty();
}

struct WindowScan {
  std::string exe;
  std::map<int32_t, std::string> exe_by_pid;
  std::vector<std::string> pages;
};

BOOL CALLBACK collect_window(HWND hwnd, LPARAM param)
{
  auto *scan = reinterpret_cast<WindowScan *>(param);
  if (!IsWindowVisible(hwnd) || GetWindow(hwnd, GW_OWNER) != nullptr)
    return TRUE;

  const int length = GetWindowTextLengthW(hwnd);
  if (length <= 0 || static_cast<std::size_t>(length) > kMaxWindowTitle)
    return TRUE;

  std::wstring wide(static_cast<std::size_t>(length) + 1, L'\0');
  const int copied =
      GetWindowTextW(hwnd, wide.data(), static_cast<int>(wide.size()));
  if (copied <= 0)
    return TRUE;
  wide.resize(static_cast<std::size_t>(copied));
  std::string caption = utf8_of(wide);
  if (caption.empty())
    return TRUE;

  DWORD window_pid = 0;
  GetWindowThreadProcessId(hwnd, &window_pid);
  const int32_t pid = static_cast<int32_t>(window_pid);
  std::string exe;
  const auto known = scan->exe_by_pid.find(pid);
  if (known != scan->exe_by_pid.end()) {
    exe = known->second;
  } else {
    process_exe(pid, exe);
    scan->exe_by_pid[pid] = exe;
  }
  // A browser's audio session is owned by a content process; the windows of
  // that browser belong to another process of the same image, so the image
  // name is what ties them together.
  if (exe != scan->exe)
    return TRUE;

  std::string page;
  if (strip_media_page_suffix(caption, page))
    scan->pages.push_back(std::move(page));
  return TRUE;
}

} // namespace

bool browser_page_titles(int32_t pid, std::vector<std::string> &page_titles)
{
  page_titles.clear();
  std::string exe;
  if (!process_exe(pid, exe) || !is_browser_exe(exe))
    return false;

  WindowScan scan;
  scan.exe = exe;
  EnumWindows(&collect_window, reinterpret_cast<LPARAM>(&scan));

  std::sort(scan.pages.begin(), scan.pages.end(),
            [](const std::string &a, const std::string &b) {
              return a.size() > b.size();
            });
  scan.pages.erase(std::unique(scan.pages.begin(), scan.pages.end()), scan.pages.end());
  if (scan.pages.size() > kMaxTitles)
    scan.pages.resize(kMaxTitles);
  page_titles = std::move(scan.pages);
  return true;
}
#else
bool browser_page_titles(int32_t, std::vector<std::string> &page_titles)
{
  page_titles.clear();
  return false;
}
#endif

} // namespace prn
