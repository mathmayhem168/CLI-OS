// Console.h
#pragma once
#include <string>
#include <optional>

namespace Console {
    enum class Color {
        Default = 0,
        Red = 31,
        Green = 32,
        Yellow = 33,
        Blue = 34,
        Magenta = 35,
        Cyan = 36,
        White = 37
    };

    void Init();
    void Clear();
    void SetColor(Color text, std::optional<Color> bg = std::nullopt);
    void Reset();
    void Print(const std::string& message);
    void PrintLine(const std::string& message);

    // Returns std::nullopt on EOF/stream failure instead of an empty string,
    // so callers can distinguish "blank line" from "stdin closed".
    std::optional<std::string> Input(const std::string& prompt = "");

    // Raw terminal mode: turns off line buffering and local echo so single
    // keypresses are available immediately, without waiting for Enter.
    // Needed for real-time input (e.g. games). No-op when stdout isn't a TTY.
    void EnableRawMode();
    void DisableRawMode();

    // Single-key read, non-blocking: returns nullopt if no key is waiting yet.
    // Intended to be polled once per game-loop tick while in raw mode.
    std::optional<char> ReadKeyNonBlocking();

    // Single-key read, blocking: waits until exactly one key is pressed.
    // Intended for use while a game is paused.
    char ReadKey();

    // Pushes one byte back so the next ReadKey()/ReadKeyNonBlocking() call
    // returns it instead of reading the fd. For disambiguation cases like
    // "peek the byte after Esc to see if it's '[' (an arrow key)" -- if it
    // isn't, push it back rather than dropping it, so it's still processed
    // as the actual next keystroke.
    void PushBackKey(char c);

    // Current terminal width in columns. Falls back to 80 if stdout isn't a
    // TTY or the size can't be determined.
    int TerminalWidth();

    // Current terminal height in rows. Falls back to 24 if stdout isn't a
    // TTY or the size can't be determined.
    int TerminalHeight();

    // Draws `line` pinned to screen row 1 without disturbing the cursor's
    // current position (saves cursor, moves to 1,1, clears that line, prints,
    // restores cursor). No-op when stdout isn't a TTY. Used for the top status
    // bar (location/weather/time) so it stays put while the shell scrolls.
    void PrintStatusBar(const std::string& line);
}