# Build

Requirements: CMake 3.28+, a C++20 compiler, OBS Studio 33+ installed (its
`obs.dll`/`libobs.so`/`libobs.dylib` is the link target), and the platform SDK.

| Platform | Toolchain |
| --- | --- |
| Windows | Visual Studio 2022+ (MSVC) + Windows SDK; Ninja recommended |
| Linux | GCC 11+ / Clang 14+, `libobs-dev`, `libglib2.0-dev`, `ninja-build` |
| macOS | Xcode 15+, `libobs` from OBS.app |

The plugin builds against libobs headers only; no Qt, no frontend API.

## Windows (local, verified)

OBS ships `obs.dll` but no headers or import library. The helper script
`tools/bootstrap-obs-deps.ps1` sparse-clones the libobs headers from the OBS
release tag and generates an import library from the installed DLL:

```powershell
powershell -ExecutionPolicy Bypass -File tools\bootstrap-obs-deps.ps1
```

Then configure and build:

```powershell
cmd /c 'call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul && cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DOBS_PLUGIN_DEPS_PATH=<repo>\.build-deps\obs-deps && cmake --build build --parallel'
```

Outputs in `build/lib/` and `build/rundir/RelWithDebInfo/bin/`:

- `playing-right-now.dll` — the plugin module;
- `playing-right-now-cli.exe` — headless detector;
- `prn-tests.exe` — unit tests.

Install (OBS 33+ layout):

```powershell
cmake --install build --prefix "$env:ProgramData\obs-studio\plugins\playing-right-now"
```

That copies `playing-right-now.dll` and `data/` next to it. Restart OBS and add
the source **Playing Right Now**.

### Packaging

`tools\package-release.ps1` produces the complete Windows release set from a
built tree: the plugin archive, the setup executable, `SHA256SUMS.txt` and
`update-manifest.json`.

```powershell
powershell -ExecutionPolicy Bypass -File tools\package-release.ps1 -BuildDir build
```

The setup executable needs Inno Setup 6 (`ISCC.exe`, found in the usual
install locations or passed with `-Iscc <path>`). `tools\package-installer.ps1`
builds only the installer from `tools\installer.iss`; `tools\package.ps1` builds
only the archive.

### Running OBS for verification

OBS must be started with the OBS binary directory as the process working
directory, otherwise a hidden dialog (`Failed to find locale/en-US.ini`) blocks
startup:

```powershell
Start-Process "C:\Program Files\obs-studio\bin\64bit\obs64.exe" `
  -WorkingDirectory "C:\Program Files\obs-studio\bin\64bit" `
  -ArgumentList "--disable-shutdown-check","--minimize-to-tray"
```

Check `%APPDATA%\obs-studio\logs\*.txt` for
`[playing-right-now] version 0.1.0 loaded`.

## Linux

```bash
sudo apt install build-essential cmake ninja-build libglib2.0-dev \
  libobs-dev            # or the distro equivalent
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build --parallel
ctest --test-dir build --output-on-failure
cmake --install build --prefix ~/.config/obs-studio/plugins/playing-right-now
```

`libobs-dev` may not exist in every distribution. On Arch: `obs-studio` provides
`libobs`. If CMake cannot find libobs, pass
`-DOBS_PLUGIN_DEPS_PATH=/usr` (or the prefix that contains `include/obs` and the
library).

## macOS

```bash
brew install cmake ninja
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DOBS_PLUGIN_DEPS_PATH="/Applications/OBS.app/Contents"
cmake --build build --parallel
```

The plugin is built as a `.plugin` bundle and installed into
`~/Library/Application Support/obs-studio/plugins/`.

macOS is **preview**: CI compiles it, runtime behaviour is unverified.

## Tests

```powershell
.\build\rundir\RelWithDebInfo\bin\prn-tests.exe
```

or `ctest --test-dir build --output-on-failure`. Tests cover the selector
(hysteresis, pause grace, clear), source filters, the JSON reader/escape, the
JSON contract helpers and the quoting of locale values. They need no OBS
installation.

The CLI, native host and tests can be built without libobs (useful in CI or on a
machine without OBS development files):

```powershell
cmake -S . -B build -G Ninja -DBUILD_OBS_PLUGIN=OFF
cmake --build build --parallel
```

The plugin module itself is skipped in that mode; everything else builds.

## Browser extension

`tools\package-extension.ps1` / `tools\package-extension.sh` assemble loadable
Chrome and Firefox folders under `dist/`. Registration of the native messaging
host is handled by `tools\install-extension.ps1` / `tools\install-extension.sh`;
see [extension/README.md](../extension/README.md).

## Headless detector

```powershell
.\build\rundir\RelWithDebInfo\bin\playing-right-now-cli.exe --once
.\build\rundir\RelWithDebInfo\bin\playing-right-now-cli.exe --watch --interval 250
.\build\rundir\RelWithDebInfo\bin\playing-right-now-cli.exe --watch --all --interval 250
```

It prints one line per state change and is the fastest way to check a backend
without starting OBS. `--all` prints one `SESSION` line per raw session instead
of the selected one - browsers expose several sessions under one app id, so that
is the only way to watch a single tab's position and duration. `PRN_TRACE=1`
adds the raw timeline each backend read, which is how the interpolation in
`core/timeline.hpp` is checked against a real player.

## Delegate

`CMakePresets.json` contains `windows-x64`, `ubuntu-x64` and `macos` presets for
IDE use; the commands above are the canonical ones.

## Packaging

`tools/package.ps1` and `tools/package.sh` build a release archive for the
current platform; see [UPDATES.md](UPDATES.md).

## Continuous integration

The GitHub Actions definition lives in `ci/build.yml`, not in
`.github/workflows/`, because GitHub rejects pushes that create workflow files
unless the credential has the `workflow` scope. To enable hosted CI, move it
once:

```bash
mkdir -p .github/workflows
git mv ci/build.yml .github/workflows/build.yml
git commit -m "ci: enable GitHub Actions"
```

Until that happens the same steps run locally: configure, build, `ctest`, then
`tools/package.ps1` or `tools/package.sh`. The workflow itself only orchestrates
those commands.
