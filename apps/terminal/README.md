# NATIVE Terminal

A Linux desktop terminal in C# and Avalonia: real PowerShell and real Bash in tabs, a chat pane that runs a model
of yours on this computer, and a list of every program installed here.

It runs on Linux, not on Hadeed. PowerShell, .NET, llama.cpp and the office suites need an operating system with
processes, threads, a C library and a GPU driver, and Hadeed does not have those yet. Hadeed's own terminal
(`hadeed/desktop`) has pipes, redirection, history and completion written for it.

    ./setup.sh                      # needs the .NET 10 SDK; installs into ~/.local/share only

| Keys | |
| --- | --- |
| Ctrl+Shift+T, Ctrl+Shift+B | new PowerShell tab, new Bash tab |
| Ctrl+Shift+W, Ctrl+Tab | close the tab, next tab |
| Ctrl+Shift+C, Ctrl+Shift+V | copy, paste |

- **AI**: starts `llama-server`, preferring a build that sees a GPU (`~/llama.cpp/build-cuda`, `~/llama.cpp/build`,
  then the one on `PATH`). It listens on 127.0.0.1 with a random key and stops with the window. Terminal text goes to
  the model only when the box is ticked. A command from an answer is typed at the prompt; Enter stays yours.
- **Models**: `.gguf` files in `~/.cache/huggingface/hub`, `~/models`, `~/niyah-data` and `/workspace`.
- **Telemetry** of PowerShell and .NET, and PowerShell's update check, are off in the tabs. Programs you run in them
  keep their own behaviour.

Test, with real shells and no screen; `--model NAME` also loads a model and asks it one question:

    dotnet build -c Release tests && dotnet tests/bin/Release/net10.0/NativeTerminal.Tests.dll /tmp/shots --model gemma
