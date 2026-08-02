// Console.cpp
#include "Console.h"
#include <iostream>
#include <unistd.h>
#include <termios.h>
#include <sys/select.h>
#include <sys/ioctl.h>
#include <mutex>

namespace Console {
    namespace {
        bool IsTTY() {
            static const bool isTty = isatty(fileno(stdout));
            return isTty;
        }

        termios originalTermios{};
        // Reference count rather than a bool: Boot() enables raw mode for the
        // whole session, and snake's RawModeGuard also enables/disables it
        // around a single game. Without counting, snake's cleanup would drop
        // the whole shell back to cooked mode when the game ends.
        int rawModeRefCount = 0;

        // Guards every std::cout write. Needed once a background thread
        // (the idle clock tick) can write to the terminal concurrently with
        // whatever the main thread is printing, so bytes from the two never
        // get interleaved into a torn/garbled line.
        std::mutex outputMutex;

        // With raw mode's VMIN=0/VTIME=0, a plain read() returns 0 both when
        // there's genuinely no more input (EOF) AND whenever no byte happens
        // to be available *yet* -- those are indistinguishable from read()
        // alone. select() first (blocking, no timeout) tells us a byte is
        // actually ready; only then does a 0-byte read mean real EOF.
        bool BlockingReadByte(char& out) {
            while (true) {
                fd_set fds;
                FD_ZERO(&fds);
                FD_SET(STDIN_FILENO, &fds);
                if (select(STDIN_FILENO + 1, &fds, nullptr, nullptr, nullptr) <= 0) {
                    continue; // interrupted/transient; retry
                }
                ssize_t n = read(STDIN_FILENO, &out, 1);
                if (n == 1) return true;
                if (n == 0) return false; // genuine EOF
                // n < 0 (e.g. EINTR): loop and retry
            }
        }

        // One-byte pushback: lets a caller peek a byte to disambiguate (e.g.
        // "is this the '[' of an arrow-key escape sequence, or an unrelated
        // key that happened to arrive right after Esc?") and, if it turns
        // out not to be what they were checking for, put it back rather than
        // silently dropping it. Without this, a fast Esc-then-key sequence
        // (a human typing quickly, or any pasted/scripted input) could lose
        // whatever key immediately followed Esc.
        std::optional<char> pushedBackKey;
    }

    void PushBackKey(char c) {
        pushedBackKey = c;
    }

    void Init() {
        Clear();
        SetColor(Color::Magenta);
        PrintLine("Initializing Custom CLI OS Shell System...");
        Reset();
    }

    void Clear() {
        std::lock_guard<std::mutex> lock(outputMutex);
        // Row 1 is reserved for the status bar (see PrintStatusBar) -- normal
        // output always starts at row 2, so a clear can never leave the
        // cursor sitting on top of the bar's row and overwrite it.
        if (IsTTY()) std::cout << "\033[2J\033[2;1H" << std::flush;
    }

    void SetColor(Color text, std::optional<Color> bg) {
        if (!IsTTY()) return;
        std::lock_guard<std::mutex> lock(outputMutex);
        // \033[0;<text>[;<bg+10>]m always starts from a clean slate,
        // so background never leaks across calls that omit it.
        std::cout << "\033[0;" << static_cast<int>(text);
        if (bg) {
            std::cout << ";" << (static_cast<int>(*bg) + 10);
        }
        std::cout << "m";
    }

    void Reset() {
        std::lock_guard<std::mutex> lock(outputMutex);
        if (IsTTY()) std::cout << "\033[0m" << std::flush;
    }

    void Print(const std::string& message) {
        std::lock_guard<std::mutex> lock(outputMutex);
        std::cout << message << std::flush;
    }

    void PrintLine(const std::string& message) {
        std::lock_guard<std::mutex> lock(outputMutex);
        std::cout << message << "\n" << std::flush;
    }

    std::optional<std::string> Input(const std::string& prompt) {
        if (!prompt.empty()) Print(prompt);

        // Reads directly off the fd (not std::cin) so this shares one buffer
        // with ReadKey/ReadKeyNonBlocking. Mixing std::cin's internal buffering
        // with raw read() on the same fd lets bytes get siphoned into cin
        // where the raw reads can never see them again.
        //
        // The whole shell runs in raw mode (see EnableRawMode), so ECHO is
        // off at the terminal level: every typed character is echoed here,
        // manually, through Print() -- the same mutex-guarded path the status
        // bar's redraws use. That's what stops the two from ever interleaving
        // into a torn/garbled line (the OS's own automatic echo used to
        // bypass that mutex entirely, which is what caused the corruption).
        std::string line;
        char c;
        while (true) {
            if (!BlockingReadByte(c)) {
                return line.empty() ? std::optional<std::string>(std::nullopt) : line;
            }
            if (c == '\x04') { // Ctrl-D: canonical mode treated this as EOF; raw mode doesn't, so do it ourselves
                return line.empty() ? std::optional<std::string>(std::nullopt) : line;
            }
            if (c == '\n' || c == '\r') {
                Print("\n");
                break;
            }
            if (c == '\x7f' || c == '\b') { // Backspace/DEL
                if (!line.empty()) {
                    line.pop_back();
                    Print("\b \b"); // move back, erase with a space, move back again
                }
                continue;
            }
            line += c;
            Print(std::string(1, c));
        }
        return line;
    }

    void EnableRawMode() {
        if (!IsTTY()) return;
        if (rawModeRefCount == 0) {
            tcgetattr(STDIN_FILENO, &originalTermios);
            termios raw = originalTermios;
            raw.c_lflag &= ~(ECHO | ICANON); // no local echo, no line buffering
            raw.c_cc[VMIN] = 0;  // read() returns immediately...
            raw.c_cc[VTIME] = 0; // ...even if no byte is available
            tcsetattr(STDIN_FILENO, TCSANOW, &raw);
        }
        ++rawModeRefCount;
    }

    void DisableRawMode() {
        if (!IsTTY() || rawModeRefCount == 0) return;
        if (--rawModeRefCount == 0) {
            tcsetattr(STDIN_FILENO, TCSANOW, &originalTermios);
        }
    }

    std::optional<char> ReadKeyNonBlocking() {
        if (pushedBackKey) {
            char c = *pushedBackKey;
            pushedBackKey.reset();
            return c;
        }
        char c;
        if (read(STDIN_FILENO, &c, 1) == 1) {
            return c;
        }
        return std::nullopt;
    }

    char ReadKey() {
        if (pushedBackKey) {
            char c = *pushedBackKey;
            pushedBackKey.reset();
            return c;
        }
        char c;
        while (true) {
            fd_set fds;
            FD_ZERO(&fds);
            FD_SET(STDIN_FILENO, &fds);
            // Block with no timeout: waits for a key without spinning the CPU.
            if (select(STDIN_FILENO + 1, &fds, nullptr, nullptr, nullptr) > 0 &&
                read(STDIN_FILENO, &c, 1) == 1) {
                return c;
            }
        }
    }

    int TerminalWidth() {
        if (!IsTTY()) return 80;
        winsize w{};
        if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &w) == 0 && w.ws_col > 0) {
            return w.ws_col;
        }
        return 80;
    }

    int TerminalHeight() {
        if (!IsTTY()) return 24;
        winsize w{};
        if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &w) == 0 && w.ws_row > 0) {
            return w.ws_row;
        }
        return 24;
    }

    void PrintStatusBar(const std::string& line) {
        if (!IsTTY()) return;
        std::lock_guard<std::mutex> lock(outputMutex);
        std::cout << "\0337"       // save cursor position (DECSC)
                   << "\033[1;1H"  // move to row 1, col 1
                   << "\033[2K"    // clear that row
                   << line
                   << "\0338"      // restore cursor position (DECRC)
                   << std::flush;
    }
}