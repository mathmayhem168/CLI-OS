# CLI-OS Command & Console Reference

This is a reference for adding new shell commands and using the `Console` API.
It reflects the current code in `src/shell/Kernel.h` and `src/shell/Console.h`.

## How commands work

Commands live in a registry inside `Kernel`:

```cpp
std::unordered_map<std::string, std::function<void(const std::vector<std::string>&)>> commands;
```

Each entry maps a typed word (e.g. `"help"`) to a lambda that runs when it's typed.
All commands are registered once, in `Kernel::registerCommands()`.

`handleCommand()` splits the whole input line on whitespace. The first token is
the command name used to look up the map; every token after it is passed to the
lambda as `args` (a `std::vector<std::string>`). So typing:

```
alu and 6 3
```

calls the `"alu"` handler with `args == {"and", "6", "3"}`.

### Adding a new command

Add one line (a `commands["name"] = [...] { ... };` block) inside `registerCommands()`:

```cpp
commands["date"] = [](const std::vector<std::string>&) {
    Console::SetColor(Console::Color::Blue);
    Console::PrintLine("2026-07-29 (simulated)");
};
```

- Every command lambda takes a `const std::vector<std::string>&` parameter, even
  if it ignores it (leave the parameter unnamed to avoid an unused-parameter warning).
- No `this` capture is needed unless you touch `Kernel` state (like `isRunning`) —
  in that case capture `this`, e.g. `[this](const std::vector<std::string>& args) { ... }`.
- You do **not** need to update `help` — it lists whatever's in `commands` automatically.
- Command names (the first token) are matched by exact, case-sensitive string equality.

### Aliasing a command (multiple names, same behavior)

Store the lambda in a variable first, then assign it to more than one key:

```cpp
auto shutdown = [this](const std::vector<std::string>&) {
    Console::SetColor(Console::Color::Red);
    Console::PrintLine("Shutting down CLI OS...");
    isRunning = false;
};
commands["exit"] = shutdown;
commands["shutdown"] = shutdown;
```

### Example: implementing `reboot`

"Rebooting" means clearing the screen and replaying the boot sequence
(`Console::Init()` already does exactly that):

```cpp
commands["reboot"] = [](const std::vector<std::string>&) {
    Console::SetColor(Console::Color::Red);
    Console::PrintLine("Rebooting system..");
    Console::Clear();
    Console::Init(); // clears screen + reprints the boot banner
};
```

If you want the *shell state* to reset too (not just the screen), you'd need
`Boot()` to expose a way to re-run `registerCommands()` / reset `isRunning`,
rather than just calling `Console::Init()` from inside a command.

### Example: a command with a fake "process" listing

```cpp
commands["ps"] = [](const std::vector<std::string>&) {
    Console::SetColor(Console::Color::White);
    Console::PrintLine("PID   NAME");
    Console::PrintLine("1     kernel");
    Console::PrintLine("2     shell");
};
```

### Example: a command that reads its arguments — `alu`

`alu` is a skeleton "arithmetic logic unit" that only knows basic logic gates so
far: `and`, `or`, `xor`, `not`, `nand`, `nor`, `xnor`.

```
alu and 6 3     -> and -> 2
alu xor 6 3     -> xor -> 5
alu not 6       -> not -> -7
alu             -> usage message
alu foo 1 2     -> Error: unknown ALU op 'foo'.
```

Usage: `alu <op> <a> [b]` — `not` is unary (takes just `<a>`); the rest take two
operands. Operands are parsed with `std::stoi`, so a non-numeric operand
(`alu and x 3`) is caught and reported instead of crashing:

```cpp
commands["alu"] = [](const std::vector<std::string>& args) {
    if (args.empty()) {
        Console::SetColor(Console::Color::Red);
        Console::PrintLine("Usage: alu <op> <a> [b]");
        Console::PrintLine("Ops: and, or, xor, not, nand, nor, xnor");
        return;
    }

    const std::string& op = args[0];
    const bool isUnary = (op == "not");

    if (args.size() < (isUnary ? 2u : 3u)) {
        Console::SetColor(Console::Color::Red);
        Console::PrintLine("Error: '" + op + "' needs " + (isUnary ? "1 operand" : "2 operands") + ".");
        return;
    }

    try {
        int a = std::stoi(args[1]);
        int result = 0;

        if (isUnary) {
            result = ~a;
        } else {
            int b = std::stoi(args[2]);
            if (op == "and") result = a & b;
            else if (op == "or") result = a | b;
            else if (op == "xor") result = a ^ b;
            else if (op == "nand") result = ~(a & b);
            else if (op == "nor") result = ~(a | b);
            else if (op == "xnor") result = ~(a ^ b);
            else {
                Console::SetColor(Console::Color::Red);
                Console::PrintLine("Error: unknown ALU op '" + op + "'.");
                return;
            }
        }

        Console::SetColor(Console::Color::Green);
        Console::PrintLine(op + " -> " + std::to_string(result));
    } catch (const std::exception&) {
        Console::SetColor(Console::Color::Red);
        Console::PrintLine("Error: operands must be integers.");
    }
};
```

This is intentionally a skeleton — future growth could add arithmetic ops
(`add`, `sub`, `mul`, `div`), shifts (`shl`, `shr`), binary/hex display of the
result, or a dedicated `Alu` class instead of inlining logic in the lambda.

## The `Console` API

Declared in `src/shell/Console.h`, implemented in `src/shell/Console.cpp`.
All output functions are no-ops when stdout isn't a real terminal (e.g. piped
to a file), so redirecting `clios > out.txt` won't fill the file with escape codes.

### Printing text

```cpp
Console::Print("no newline here");      // stays on the same line
Console::PrintLine("this has a newline");
```

### Colors

```cpp
enum class Color {
    Default = 0, Red = 31, Green = 32, Yellow = 33,
    Blue = 34, Magenta = 35, Cyan = 36, White = 37
};
```

Set text color only:

```cpp
Console::SetColor(Console::Color::Cyan);
```

Set text color **and** background color:

```cpp
Console::SetColor(Console::Color::White, Console::Color::Blue);
```

`SetColor` always resets prior attributes before applying new ones, so
background color from a previous call never "leaks" into a later call that
omits it.

Return to the terminal's default styling entirely:

```cpp
Console::Reset();
```

### Clearing the screen

```cpp
Console::Clear(); // wipes screen, moves cursor to top-left
```

### Reading input

```cpp
std::optional<std::string> input = Console::Input("root@cli_os:~$ ");
if (!input) {
    // EOF (Ctrl-D) or a broken stream — treat as "shut down", not "empty command"
} else {
    // *input is the typed line (could be an empty string if the user just hit Enter)
}
```

### Boot banner

```cpp
Console::Init(); // Clear() + green "Initializing..." message + Reset()
```

## Quick checklist for a new command

1. Pick a name (lowercase, no spaces — the first whitespace-separated token is
   the command name; everything after it becomes `args`).
2. Add `commands["name"] = [](const std::vector<std::string>& args) { ... };`
   in `registerCommands()`.
3. Capture `[this]` only if you need to touch `Kernel` fields like `isRunning`.
4. Use `Console::SetColor(...)` before printing if you want colored output.
5. If your command takes operands, parse them out of `args` and handle bad
   input (missing args, non-numeric strings) instead of assuming they're valid.
6. Build and test: `cmake --build build && ./build/clios`.
