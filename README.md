# CLI-OS

A CLI-based "operating system" shell written in modern C++20 — part hobby project, part playground for systems-adjacent C++ (raw terminal mode, threading, an in-memory filesystem, a modal text editor), wrapped in a persona of booting into a shell rather than just running a program.

CLI-OS doesn't boot real hardware — it's a userspace process that plays the part of an OS: a command shell, a virtual filesystem, real-time games, and a live status bar, all built from scratch on top of a small `Console` abstraction over the terminal.

## Features

- **Command-registry shell** — commands are registered at runtime into a `std::unordered_map<std::string, std::function<...>>`, so adding a new one is a single map entry (see [COMMANDS.md](COMMANDS.md) for the how-to).
- **In-memory virtual filesystem** — `ls`, `cd`, `pwd`, `mkdir`, `touch`, `rm`, `cat`, `mv`, `cp` over a real tree structure (`VFS::FileSystem`), with the shell prompt reflecting the current directory.
- **`osvim`** — a modal text/code editor in the vim/neovim spirit: NORMAL/INSERT/COMMAND modes, `hjkl`/arrow movement, `i`/`a`/`o`/`O` to insert, `x`/`dd` to delete, `:w`/`:q`/`:wq`/`:q!` to save and quit, reading and writing through the virtual filesystem.
- **Real-time games** — `snake` (arrow keys, pause, live high score) and `guess`, both running the terminal in raw mode for immediate keypress input.
- **Live status bar** — location, weather, and clock in the top-right corner, idle-ticking once a second with periodic weather refreshes, backed by the National Weather Service, Open-Meteo, and IP geolocation (no API keys required).
- **Configurable persistence** — settings and high scores are saved to `~/.clios_config.json` by default, with per-category opt-in/out via the `persist` command.
- **Networked extras** — `joke` and `ip-address`, demonstrating HTTP + JSON (`cpr` + `nlohmann-json`) wired into a command.

## Building

Requires CMake 3.15+, a C++20 compiler (developed against Clang), and two dependencies available via Homebrew:

```bash
brew install cpr nlohmann-json
cmake -B build
cmake --build build
```

Run it:

```bash
./build/clios
```

## Project layout

```
src/shell/
  main.cpp        entry point
  Kernel.h         command registry, shell loop, status bar, persistence
  Console.h/.cpp   terminal I/O: raw mode, colors, cursor control
  FileSystem.h/.cpp  in-memory virtual filesystem
```

## Adding a command

See [COMMANDS.md](COMMANDS.md) for a walkthrough of the command-registry pattern and the full `Console` API.

## License

MIT — see [LICENSE](LICENSE).
