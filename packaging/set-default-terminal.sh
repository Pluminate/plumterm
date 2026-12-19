#!/bin/bash
# Make PlumTerm the default terminal on Ubuntu/Debian (GNOME, KDE, xdg-terminal-exec).
#   packaging/set-default-terminal.sh [path-to-plumterm]
set -euo pipefail
BIN="${1:-$(command -v plumterm || true)}"
[ -x "$BIN" ] || { echo "error: plumterm binary not found; pass its path." >&2; exit 1; }
BIN="$(readlink -f "$BIN")"

echo "==> x-terminal-emulator alternative (needs sudo)"
sudo update-alternatives --install /usr/bin/x-terminal-emulator x-terminal-emulator "$BIN" 60
sudo update-alternatives --set x-terminal-emulator "$BIN"

# GNOME: Nautilus "Open in Terminal", Ctrl+Alt+T
if command -v gsettings >/dev/null 2>&1 && gsettings list-schemas | grep -qx org.gnome.desktop.default-applications.terminal; then
  echo "==> GNOME default terminal"
  gsettings set org.gnome.desktop.default-applications.terminal exec "$BIN"
  gsettings set org.gnome.desktop.default-applications.terminal exec-arg "-e"
fi

# xdg-terminal-exec spec (used by newer GNOME/KDE/Nautilus)
echo "==> xdg-terminals.list"
mkdir -p "${XDG_CONFIG_HOME:-$HOME/.config}"
printf 'plumterm.desktop\n' > "${XDG_CONFIG_HOME:-$HOME/.config}/xdg-terminals.list"

echo "Done. PlumTerm is now the default terminal."
