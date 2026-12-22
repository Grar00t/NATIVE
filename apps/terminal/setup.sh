#!/bin/bash
# Builds the terminal, installs PowerShell beside it and adds a menu entry, all inside the home folder.
set -euo pipefail
export DOTNET_CLI_TELEMETRY_OPTOUT=1 DOTNET_NOLOGO=1
here=$(cd "$(dirname "$0")" && pwd)
data=${XDG_DATA_HOME:-$HOME/.local/share}
target=$data/native-terminal
powershell=7.6.11

if [ ! -x "$target/pwsh/pwsh" ]; then
    dotnet tool install powershell --version "$powershell" --tool-path "$target/pwsh" --configfile "$here/nuget.config"
fi
dotnet publish "$here/NativeTerminal.csproj" -c Release --use-current-runtime --no-self-contained -o "$target/app"

mkdir -p "$data/applications"
cat > "$data/applications/native-terminal.desktop" <<ENTRY
[Desktop Entry]
Type=Application
Name=NATIVE Terminal
Comment=PowerShell and Bash with a local model
Exec="$target/app/native-terminal"
Icon=utilities-terminal
Categories=System;TerminalEmulator;
ENTRY
echo "Installed. Start it from the menu or with $target/app/native-terminal"
