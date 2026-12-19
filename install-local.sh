#!/bin/bash
# PlumTerm: build a release and install it for the current user (macOS, Linux, Windows).
#
#   ./install-local.sh                clean build and install, then open it
#   ./install-local.sh --incremental  reuse existing build/ for a faster incremental build
#   ./install-local.sh --no-open      same, but do not launch it
#   ./install-local.sh --no-build     re-install the existing build/ without rebuilding
#   ./install-local.sh --dest DIR     install somewhere else
#   ./install-local.sh -y, --yes      auto-install missing build requirements without prompting
#
# macOS:   bundles Qt into /Applications/PlumTerm.app (default; ad-hoc signed, not notarized).
# Linux:   installs to ~/.local/lib/plumterm with a launcher symlink in ~/.local/bin and a desktop entry
#          (--dest is the prefix, default ~/.local). Uses the system Qt 6, so keep it installed.
# Windows: from Git Bash/MSYS2, builds with MSVC/Ninja and bundles Qt into %LOCALAPPDATA%\PlumTerm.
#
# Missing requirements (Qt 6, CMake, Ninja, X11 headers, Rust/cargo) are installed on confirmation
# (or automatically with --yes).

set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
BUILD_DIR="$ROOT/build"
APP_NAME="PlumTerm.app"

DEST_DIR=""
BUILD=1
CLEAN=1
OPEN=1
PL_YES="${PL_YES:-0}"

while [ $# -gt 0 ]; do
  case "$1" in
    --no-build)    BUILD=0 ;;
    --incremental) CLEAN=0 ;;
    --no-open)     OPEN=0 ;;
    --dest)        DEST_DIR="${2:?--dest needs a folder}"; shift ;;
    -y|--yes)      PL_YES=1 ;;
    -h|--help)
      awk 'NR>1 { if (/^#/) { sub(/^# ?/, ""); print } else exit }' "${BASH_SOURCE[0]}"
      exit 0 ;;
    -*) echo "unknown option: $1" >&2; exit 1 ;;
    *)
      if [ -z "$DEST_DIR" ]; then
        DEST_DIR="$1"
      else
        echo "unknown argument: $1" >&2; exit 1
      fi ;;
  esac
  shift
done

export PATH="$HOME/.cargo/bin:/opt/homebrew/bin:/usr/local/bin:$PATH"

pt_confirm() {
  local prompt="$1" manual_hint="$2"
  if [ "${PL_YES:-0}" = 1 ]; then
    return 0
  fi
  if [ -t 0 ]; then
    local ans
    read -r -p "$prompt [Y/n] " ans
    case "$ans" in
      ""|[yY]*) return 0 ;;
      *) echo "error: $manual_hint" >&2; exit 1 ;;
    esac
  else
    echo "error: $manual_hint (or re-run with --yes to install automatically)." >&2
    exit 1
  fi
}

pt_fetch_stdout() {
  local url="$1"
  # Prefer native /usr/bin/curl or wget over Snap curl, which prints warnings and has sandbox limits.
  if [ -x /usr/bin/curl ]; then
    /usr/bin/curl --proto '=https' --tlsv1.2 -fsSL "$url"
  elif command -v wget >/dev/null 2>&1; then
    wget -qO- "$url"
  elif command -v curl >/dev/null 2>&1; then
    curl --proto '=https' --tlsv1.2 -fsSL "$url"
  else
    echo "error: neither curl nor wget is installed; cannot download $url." >&2
    return 1
  fi
}

pt_ensure_rust() {
  export PATH="$HOME/.cargo/bin:$PATH"
  if [ -f "$HOME/.cargo/env" ]; then
    # shellcheck disable=SC1091
    . "$HOME/.cargo/env"
  fi
  if command -v cargo >/dev/null 2>&1 && command -v rustc >/dev/null 2>&1; then
    return 0
  fi
  echo "Missing requirement: Rust toolchain (cargo / rustc)."
  pt_confirm \
    "Install Rust now via rustup (https://rustup.rs)?" \
    "install Rust from https://rustup.rs (e.g. curl --proto '=https' --tlsv1.2 -fsSL https://sh.rustup.rs | sh)"
  echo "==> Installing Rust via rustup"
  pt_fetch_stdout "https://sh.rustup.rs" | sh -s -- -y --profile minimal --default-toolchain stable
  export PATH="$HOME/.cargo/bin:$PATH"
  if [ -f "$HOME/.cargo/env" ]; then
    # shellcheck disable=SC1091
    . "$HOME/.cargo/env"
  fi
  command -v cargo >/dev/null 2>&1 || { echo "error: cargo still not found after rustup install." >&2; exit 1; }
}

pt_ensure_linux_requirements() {
  # Offer to install missing Debian/Ubuntu packages (only when Qt is not supplied via QT_PREFIX).
  if command -v apt-get >/dev/null 2>&1 && command -v dpkg-query >/dev/null 2>&1 && [ -z "${QT_PREFIX:-${CMAKE_PREFIX_PATH:-}}" ]; then
    local pkgs=(build-essential pkg-config cmake ninja-build libgl-dev qt6-base-dev qt6-svg-dev libx11-dev)
    # Ensure a native downloader is available if rustup will be needed.
    if ! command -v cargo >/dev/null 2>&1 && [ ! -x /usr/bin/curl ] && ! command -v wget >/dev/null 2>&1; then
      pkgs+=(ca-certificates curl)
    fi
    local missing=() p
    for p in "${pkgs[@]}"; do
      dpkg-query -W -f='${Status}' "$p" 2>/dev/null | grep -q "install ok installed" || missing+=("$p")
    done
    if [ "${#missing[@]}" -gt 0 ]; then
      echo "Missing packages: ${missing[*]}"
      pt_confirm \
        "Install them now with sudo apt-get?" \
        "install them first: sudo apt install ${missing[*]}"
      sudo apt-get update
      sudo apt-get install -y "${missing[@]}"
    fi
  fi

  pt_ensure_rust

  local t
  for t in cmake ninja cargo; do
    command -v "$t" >/dev/null 2>&1 || { echo "error: $t not found (cargo: https://rustup.rs)." >&2; exit 1; }
  done
}

pt_ensure_macos_requirements() {
  if command -v brew >/dev/null 2>&1; then
    local missing_brew=()
    command -v cmake >/dev/null 2>&1 || missing_brew+=(cmake)
    command -v ninja >/dev/null 2>&1 || missing_brew+=(ninja)
    if [ -z "${QT_PREFIX:-${CMAKE_PREFIX_PATH:-}}" ] && [ ! -d "$(brew --prefix qt 2>/dev/null || true)" ]; then
      missing_brew+=(qt)
    fi
    if [ "${#missing_brew[@]}" -gt 0 ]; then
      echo "Missing Homebrew packages: ${missing_brew[*]}"
      pt_confirm \
        "Install them now with brew?" \
        "install them first: brew install ${missing_brew[*]}"
      brew install "${missing_brew[@]}"
    fi
  fi

  pt_ensure_rust

  local t
  for t in cmake ninja cargo; do
    command -v "$t" >/dev/null 2>&1 || { echo "error: $t not found (need cmake, ninja, cargo and Qt 6)." >&2; exit 1; }
  done
}

pt_install_linux() {
  local prefix="${DEST_DIR:-$HOME/.local}" lib bin
  lib="$prefix/lib/plumterm"; bin="$prefix/bin"
  if [ "$BUILD" = 1 ]; then
    pt_ensure_linux_requirements
    local qt="${QT_PREFIX:-${CMAKE_PREFIX_PATH:-}}"
    if [ -z "$qt" ]; then
      for d in "$HOME"/Qt/6.*/gcc_64 /opt/Qt/6.*/gcc_64; do [ -d "$d" ] && qt="$d"; done
    fi
    if [ "$CLEAN" = 1 ] && [ -d "$BUILD_DIR" ]; then
      echo "==> Cleaning previous build"
      rm -rf "$BUILD_DIR"
    fi
    if [ ! -f "$BUILD_DIR/build.ninja" ]; then
      echo "==> Configuring"
      local hint_pkgs="build-essential pkg-config cmake ninja-build libgl-dev qt6-base-dev qt6-svg-dev libx11-dev"
      cmake -S "$ROOT" -B "$BUILD_DIR" -G Ninja -DCMAKE_BUILD_TYPE=Release ${qt:+-DCMAKE_PREFIX_PATH="$qt"} \
        || { echo "error: configuring failed. A missing Qt 6 module is the usual cause; on Ubuntu/Debian try:" >&2
             echo "  sudo apt install $hint_pkgs" >&2
             echo "or point QT_PREFIX at a Qt 6 install (e.g. ~/Qt/6.x/gcc_64)." >&2; exit 1; }
    fi
    echo "==> Building (Rust core + Qt app)"
    cmake --build "$BUILD_DIR" --target plumterm
  fi
  [ -x "$BUILD_DIR/plumterm" ] || { echo "error: $BUILD_DIR/plumterm not found." >&2; exit 1; }

  echo "==> Installing to $lib"
  rm -rf "$lib"; mkdir -p "$lib" "$bin"
  install -m 755 "$BUILD_DIR/plumterm" "$lib/plumterm"
  install -m 644 "$ROOT/packaging/plumterm-512.png" "$lib/icon.png"
  ln -sf "$lib/plumterm" "$bin/plumterm"

  # Register with the desktop: icons, menu entry (shows up in the app launcher, can be pinned), refresh caches.
  local xdg_data="$prefix/share"
  [ -z "$DEST_DIR" ] && [ -n "${XDG_DATA_HOME:-}" ] && xdg_data="$XDG_DATA_HOME"
  local apps="$xdg_data/applications"
  mkdir -p "$apps" "$xdg_data/icons/hicolor"
  [ -f "$xdg_data/icons/hicolor/index.theme" ] || [ ! -f /usr/share/icons/hicolor/index.theme ] || cp /usr/share/icons/hicolor/index.theme "$xdg_data/icons/hicolor/index.theme"
  local sz
  for sz in 48 64 128 256 512; do
    if [ -f "$ROOT/packaging/plumterm-${sz}.png" ]; then
      mkdir -p "$xdg_data/icons/hicolor/${sz}x${sz}/apps"
      install -m 644 "$ROOT/packaging/plumterm-${sz}.png" "$xdg_data/icons/hicolor/${sz}x${sz}/apps/plumterm.png"
    fi
  done
  cat > "$apps/plumterm.desktop" <<DESKTOP
[Desktop Entry]
Type=Application
Name=PlumTerm
GenericName=Terminal Emulator
Comment=Modern, tabbed terminal emulator
Exec=$lib/plumterm
Icon=$lib/icon.png
Terminal=false
Categories=System;TerminalEmulator;Utility;
Keywords=terminal;shell;console;command;
X-ExecArg=-e
StartupWMClass=plumterm
StartupNotify=true
DESKTOP
  chmod 755 "$apps/plumterm.desktop"
  command -v gio >/dev/null 2>&1 && gio set "$apps/plumterm.desktop" metadata::trusted true 2>/dev/null || true
  command -v update-desktop-database >/dev/null 2>&1 && update-desktop-database "$apps" 2>/dev/null || true
  command -v gtk-update-icon-cache >/dev/null 2>&1 && gtk-update-icon-cache -f -q -t "$xdg_data/icons/hicolor" 2>/dev/null || true
  command -v kbuildsycoca6 >/dev/null 2>&1 && kbuildsycoca6 --noincremental >/dev/null 2>&1 || true
  command -v kbuildsycoca5 >/dev/null 2>&1 && kbuildsycoca5 --noincremental >/dev/null 2>&1 || true

  echo "✅ PlumTerm installed: $bin/plumterm"
  echo "   Desktop entry: $apps/plumterm.desktop"
  echo "   To make it the default terminal: $ROOT/packaging/set-default-terminal.sh $lib/plumterm"
  case ":$PATH:" in *":$bin:"*) ;; *) echo "note: add $bin to your PATH to run 'plumterm'." ;; esac
  if [ "$OPEN" = 1 ]; then
    if [ -z "${DISPLAY:-}${WAYLAND_DISPLAY:-}" ] && [ -S /tmp/.X11-unix/X0 ]; then
      export DISPLAY=":0"
    fi
    if [ -n "${DISPLAY:-}${WAYLAND_DISPLAY:-}" ]; then
      echo "==> Starting PlumTerm"
      nohup "$lib/plumterm" </dev/null >/dev/null 2>&1 &
    fi
  fi
}

pt_install_macos() {
  local dest="${DEST_DIR:-/Applications}"
  local qt_prefix="${QT_PREFIX:-${CMAKE_PREFIX_PATH:-$(brew --prefix qt 2>/dev/null || true)}}"

  if [ "$BUILD" = 1 ]; then
    pt_ensure_macos_requirements
    qt_prefix="${QT_PREFIX:-${CMAKE_PREFIX_PATH:-$(brew --prefix qt 2>/dev/null || true)}}"
    if [ "$CLEAN" = 1 ] && [ -d "$BUILD_DIR" ]; then
      echo "==> Cleaning previous build"
      rm -rf "$BUILD_DIR"
    fi
    if [ ! -f "$BUILD_DIR/build.ninja" ]; then
      echo "==> Configuring"
      cmake -S "$ROOT" -B "$BUILD_DIR" -G Ninja -DCMAKE_BUILD_TYPE=Release ${qt_prefix:+-DCMAKE_PREFIX_PATH="$qt_prefix"}
    fi
    echo "==> Building (Rust core + Qt app)"
    cmake --build "$BUILD_DIR" --target plumterm
  fi

  local stage="$BUILD_DIR/bundle"
  local app="$stage/$APP_NAME"
  mkdir -p "$stage"
  QT_DIR="$qt_prefix" "$ROOT/packaging/macos-bundle.sh" "$BUILD_DIR" "$stage"

  local sudo_cmd=""
  if [ -d "$dest" ] && [ ! -w "$dest" ]; then
    sudo_cmd="sudo"
    echo "==> Installing to $dest (you may be asked for your password)"
  else
    echo "==> Installing to $dest"
  fi
  mkdir -p "$dest" 2>/dev/null || $sudo_cmd mkdir -p "$dest"
  if [ -d "$dest/$APP_NAME" ]; then
    $sudo_cmd rm -rf "$dest/$APP_NAME" 2>/dev/null || $sudo_cmd mv "$dest/$APP_NAME" "$dest/$APP_NAME.bak.$$" 2>/dev/null || true
  fi
  $sudo_cmd cp -R "$app" "$dest/$APP_NAME"
  $sudo_cmd xattr -cr "$dest/$APP_NAME" 2>/dev/null || true

  echo "✅ PlumTerm installed in $dest/$APP_NAME"
  [ "$OPEN" = 1 ] && open "$dest/$APP_NAME"
  return 0
}

pt_install_windows() {
  # Windows via Git Bash/MSYS2. Set QT_DIR or QT_PREFIX to your Qt prefix (e.g. C:/Qt/6.7.0/msvc2019_64).
  local dest="${DEST_DIR:-${LOCALAPPDATA:-$HOME/AppData/Local}/PlumTerm}"
  local qt_dir="${QT_DIR:-${QT_PREFIX:-${CMAKE_PREFIX_PATH:-}}}"

  if [ "$BUILD" = 1 ]; then
    if ! command -v cmake >/dev/null || ! command -v cl >/dev/null || ! command -v ninja >/dev/null; then
      local vswhere
      vswhere="$(cygpath -u "${ProgramFiles:-C:/Program Files (x86)}")/Microsoft Visual Studio/Installer/vswhere.exe"
      [ -x "$vswhere" ] || vswhere="/c/Program Files (x86)/Microsoft Visual Studio/Installer/vswhere.exe"
      if [ -x "$vswhere" ]; then
        local vs_dir
        vs_dir="$("$vswhere" -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | tr -d '\r' | head -n1)"
        [ -n "$vs_dir" ] || vs_dir="$("$vswhere" -latest -products '*' -property installationPath | tr -d '\r' | head -n1)"
        if [ -n "$vs_dir" ]; then
          local vs_dir_u vcvars_dir="" vcvars_bat=""
          vs_dir_u="$(cygpath -u "$vs_dir")"
          if [ -f "$vs_dir_u/VC/Auxiliary/Build/vcvars64.bat" ]; then
            vcvars_dir="$vs_dir_u/VC/Auxiliary/Build"
            vcvars_bat="vcvars64.bat"
          elif [ -f "$vs_dir_u/Common7/Tools/VsDevCmd.bat" ]; then
            vcvars_dir="$vs_dir_u/Common7/Tools"
            vcvars_bat="VsDevCmd.bat -arch=amd64 -host_arch=amd64"
          fi
          if [ -n "$vcvars_bat" ]; then
            local key val
            while IFS='=' read -r key val; do
              case "$key" in
                PATH|Path) PATH="$(cygpath -u -p "$val"):$PATH"; export PATH ;;
                INCLUDE|LIB|LIBPATH|VCToolsInstallDir|VCINSTALLDIR|VSINSTALLDIR|WindowsSdkDir|WindowsSDKVersion)
                  export "$key=$val" ;;
              esac
            done < <(cd "$vcvars_dir" && MSYS_NO_PATHCONV=1 cmd.exe /c "$vcvars_bat >nul 2>&1 && set" </dev/null | tr -d '\r')
          fi
          local extra
          for extra in \
            "$vs_dir_u/Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin" \
            "$vs_dir_u/Common7/IDE/CommonExtensions/Microsoft/CMake/Ninja"; do
            [ -d "$extra" ] && PATH="$extra:$PATH"
          done
          export PATH
        fi
      fi
    fi
    local tool
    for tool in cmake ninja cargo; do
      command -v "$tool" >/dev/null || { echo "error: $tool not found in PATH (run from a VS Developer shell)." >&2; exit 1; }
    done
    if [ -z "$qt_dir" ]; then
      local d
      for d in /c/Qt/*/msvc*_64; do
        [ -d "$d" ] && qt_dir="$(cygpath -m "$d")"
      done
    fi
    [ -n "$qt_dir" ] || { echo "error: set QT_DIR or QT_PREFIX to your Qt 6 install prefix." >&2; exit 1; }
    if [ "$CLEAN" = 1 ] && [ -d "$BUILD_DIR" ]; then
      echo "==> Cleaning previous build"
      rm -rf "$BUILD_DIR"
    fi
    if [ ! -f "$BUILD_DIR/build.ninja" ]; then
      echo "==> Configuring"
      cmake -S "$ROOT" -B "$BUILD_DIR" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="$qt_dir"
    fi
    echo "==> Building (Rust core + Qt app)"
    cmake --build "$BUILD_DIR" --target plumterm
  fi

  local bin="$BUILD_DIR/plumterm.exe"
  [ -f "$bin" ] || { echo "error: $bin not found." >&2; exit 1; }
  mkdir -p "$dest"
  cp "$bin" "$dest/plumterm.exe"
  if [ -n "$qt_dir" ] && [ -x "$qt_dir/bin/windeployqt.exe" ]; then
    echo "==> Bundling Qt libraries with windeployqt..."
    "$qt_dir/bin/windeployqt.exe" "$dest/plumterm.exe" >/dev/null 2>&1 || echo "warning: windeployqt failed; DLLs not bundled." >&2
  fi
  local dest_win workdir_win ico_win pkg_win shortcut_win
  dest_win="$(cygpath -w "$dest/plumterm.exe")"
  workdir_win="$(cygpath -w "$dest")"
  ico_win="$(cygpath -w "$dest/plumterm.ico")"
  pkg_win="$(cygpath -w "$ROOT/packaging")"
  shortcut_win="$(cygpath -w "${APPDATA:-$HOME/AppData/Roaming}/Microsoft/Windows/Start Menu/Programs/PlumTerm.lnk")"
  powershell.exe -NoProfile -Command "
    \$sizes = @(48, 64, 128, 256);
    \$pngs = foreach (\$sz in \$sizes) {
      \$p = Join-Path '$pkg_win' \"plumterm-\$sz.png\";
      if (Test-Path \$p) { ,@(\$sz, [IO.File]::ReadAllBytes(\$p)) }
    };
    if (\$pngs.Count -gt 0) {
      \$fs = [IO.File]::Create('$ico_win');
      \$bw = New-Object IO.BinaryWriter(\$fs);
      \$bw.Write([uint16]0); \$bw.Write([uint16]1); \$bw.Write([uint16]\$pngs.Count);
      \$offset = 6 + 16 * \$pngs.Count;
      foreach (\$item in \$pngs) {
        \$sz = \$item[0]; \$bytes = \$item[1];
        \$dim = if (\$sz -ge 256) { [byte]0 } else { [byte]\$sz };
        \$bw.Write(\$dim); \$bw.Write(\$dim); \$bw.Write([byte]0); \$bw.Write([byte]0);
        \$bw.Write([uint16]1); \$bw.Write([uint16]32);
        \$bw.Write([uint32]\$bytes.Length); \$bw.Write([uint32]\$offset);
        \$offset += \$bytes.Length;
      }
      foreach (\$item in \$pngs) { \$bw.Write(\$item[1]) }
      \$bw.Close(); \$fs.Close();
    }
    \$s = (New-Object -ComObject WScript.Shell).CreateShortcut('$shortcut_win');
    \$s.TargetPath = '$dest_win';
    \$s.WorkingDirectory = '$workdir_win';
    if (Test-Path '$ico_win') { \$s.IconLocation = '$ico_win,0' }
    \$s.Save()
  " >/dev/null 2>&1 \
    && echo "==> Registered Start Menu shortcut: $shortcut_win" \
    || echo "warning: could not create Start Menu shortcut." >&2
  echo "✅ PlumTerm installed: $dest/plumterm.exe"
  if [ "$OPEN" = 1 ]; then
    powershell.exe -NoProfile -Command "Start-Process '$dest_win'" >/dev/null 2>&1 || true
  fi
}

case "$(uname -s)" in
  Darwin)               pt_install_macos ;;
  Linux)                pt_install_linux ;;
  MINGW*|MSYS*|CYGWIN*) pt_install_windows ;;
  *) echo "error: unsupported OS: $(uname -s)" >&2; exit 1 ;;
esac
