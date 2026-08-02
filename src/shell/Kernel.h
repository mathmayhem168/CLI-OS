#pragma once
#include "Console.h"
#include "FileSystem.h"
#include <functional>
#include <optional>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>
#include <random>
#include <deque>
#include <utility>
#include <chrono>
#include <thread>
#include <cpr/cpr.h>          // Imports like these may have squiggly-lines under them, but
#include <nlohmann/json.hpp>  // most of the time the OS compiles successfully.
#include <curl/curl.h>
#include <ctime>
#include <cctype>
#include <cmath>
#include <array>
#include <atomic>
#include <mutex>
#include <tuple>
#include <fstream>
#include <cstdlib>
#include <cstdio>


size_t WriteCallback(void* contents, size_t size, size_t nmemb, std::string* userp) {
    size_t totalSize = size * nmemb;
    userp->append((char*)contents, totalSize);
    return totalSize;
}


class Kernel {
private:
    std::atomic<bool> isRunning; // read/written from both the main thread and the clock-tick thread
    int snakeHighScore = 0;
    std::unordered_map<std::string, std::function<void(const std::vector<std::string>&)>> commands;
    VFS::FileSystem fileSystem;

    // --- Top status bar (location / weather / time) -----------------------
    enum class TimeFormat { Short, Long }; // Short: "12:42 PM"  Long: "Thu, Jul 30, 12:42 PM"

    struct StatusBarSettings {
        bool showLocation = true;
        bool showWeather = true;
        bool showTime = true;
        TimeFormat timeFormat = TimeFormat::Long;
    } statusBarSettings;

    // Location/weather come from one network call and are cached rather than
    // refetched on every render (that would mean a network round-trip per
    // second, once idle ticking is running). Refreshed at boot and on demand
    // via `settings refresh`.
    std::string cachedLocation;
    std::string cachedWeather;

    // Empty = auto-detect location from the machine's outbound IP (wttr.in's
    // default). That's unreliable for anything running off-network from
    // where you actually are (VPNs, cloud/dev environments, etc.) since it
    // reflects wherever the traffic egresses, not your physical location.
    // Set via `settings city <name>` to query wttr.in by name instead.
    std::string configuredCity;

    // Guards statusBarSettings/cachedLocation/cachedWeather: the clock-tick
    // thread reads them once a second while the main thread (via `settings`)
    // can write them at any time.
    std::mutex statusBarMutex;

    std::thread clockThread;

    // --- Persistence --------------------------------------------------------
    // What gets saved to disk is itself configurable: each category can be
    // opted in/out independently, and whether saving even happens
    // automatically on exit is its own toggle. High scores default to
    // persisted (per-category, on by default) so a game's result survives a
    // restart without the player having to know a save command exists.
    struct PersistenceSettings {
        bool persistSettings = true;   // status bar toggles, time format, city
        bool persistHighScores = true; // e.g. snake's high score
        bool autoSaveOnExit = true;    // save automatically on exit/EOF
    } persistenceSettings;

    static std::string configFilePath() {
        const char* home = std::getenv("HOME");
        return (home ? std::string(home) : std::string(".")) + "/.clios_config.json";
    }

    nlohmann::json buildConfigJson() {
        nlohmann::json j;
        j["persistence"] = {
            {"persistSettings", persistenceSettings.persistSettings},
            {"persistHighScores", persistenceSettings.persistHighScores},
            {"autoSaveOnExit", persistenceSettings.autoSaveOnExit}
        };

        if (persistenceSettings.persistSettings) {
            std::lock_guard<std::mutex> lock(statusBarMutex);
            j["settings"] = {
                {"showLocation", statusBarSettings.showLocation},
                {"showWeather", statusBarSettings.showWeather},
                {"showTime", statusBarSettings.showTime},
                {"timeFormat", statusBarSettings.timeFormat == TimeFormat::Long ? "long" : "short"},
                {"configuredCity", configuredCity}
            };
        }

        if (persistenceSettings.persistHighScores) {
            j["highScores"] = {{"snake", snakeHighScore}};
        }

        return j;
    }

    void applyConfigJson(const nlohmann::json& j) {
        if (j.contains("persistence")) {
            const auto& p = j["persistence"];
            persistenceSettings.persistSettings = p.value("persistSettings", true);
            persistenceSettings.persistHighScores = p.value("persistHighScores", true);
            persistenceSettings.autoSaveOnExit = p.value("autoSaveOnExit", true);
        }

        if (persistenceSettings.persistSettings && j.contains("settings")) {
            const auto& s = j["settings"];
            std::lock_guard<std::mutex> lock(statusBarMutex);
            statusBarSettings.showLocation = s.value("showLocation", true);
            statusBarSettings.showWeather = s.value("showWeather", true);
            statusBarSettings.showTime = s.value("showTime", true);
            statusBarSettings.timeFormat = (s.value("timeFormat", "long") == "short") ? TimeFormat::Short : TimeFormat::Long;
            configuredCity = s.value("configuredCity", "");
        }

        if (persistenceSettings.persistHighScores && j.contains("highScores")) {
            snakeHighScore = j["highScores"].value("snake", 0);
        }
    }

    bool saveConfig() {
        try {
            std::ofstream out(configFilePath());
            if (!out) return false;
            out << buildConfigJson().dump(2);
            return out.good();
        } catch (const std::exception&) {
            return false;
        }
    }

    bool loadConfig() {
        try {
            std::ifstream in(configFilePath());
            if (!in) return false;
            nlohmann::json j;
            in >> j;
            applyConfigJson(j);
            return true;
        } catch (const std::exception&) {
            return false;
        }
    }

    // NWS observations report a free-text condition (e.g. "Mostly Cloudy");
    // map it to an emoji.
    static std::string weatherEmoji(std::string desc) {
        for (char& c : desc) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (desc.find("thunder") != std::string::npos) return "⛈️";
        if (desc.find("snow") != std::string::npos || desc.find("sleet") != std::string::npos) return "❄️";
        if (desc.find("rain") != std::string::npos || desc.find("drizzle") != std::string::npos) return "🌧️";
        if (desc.find("fog") != std::string::npos || desc.find("mist") != std::string::npos || desc.find("haze") != std::string::npos) return "🌫️";
        if (desc.find("partly") != std::string::npos || desc.find("mostly clear") != std::string::npos) return "⛅";
        if (desc.find("cloud") != std::string::npos || desc.find("overcast") != std::string::npos) return "☁️";
        if (desc.find("clear") != std::string::npos || desc.find("sun") != std::string::npos || desc.find("fair") != std::string::npos) return "☀️";
        return "🌡️";
    }

    static std::string formatTime(TimeFormat fmt) {
        std::time_t now = std::time(nullptr);
        std::tm local{};
        localtime_r(&now, &local);
        std::array<char, 64> buf{};
        const char* fmtStr = (fmt == TimeFormat::Long) ? "%a, %b %d, %I:%M %p" : "%I:%M %p";
        std::strftime(buf.data(), buf.size(), fmtStr, &local);
        return buf.data();
    }

    // Best-effort: on any failure (no network, bad response, timeout) this
    // just leaves the cached strings as they were, and renderStatusBar()
    // skips whatever section has nothing to show.
    void refreshStatusBarData() {
        std::string city;
        {
            std::lock_guard<std::mutex> lock(statusBarMutex);
            city = configuredCity;
        }

        if (!city.empty()) {
            refreshWithManualCity(city);
        } else {
            refreshWithAutoDetect();
        }
    }

    // Shared by both refresh paths: current temperature (F) + condition text
    // from the *nearest real observation station* to the given coordinates,
    // via the National Weather Service (free, no key, US-only).
    //
    // Chosen over a forecast-model nowcast (Open-Meteo) because a live
    // station reading is an actual thermometer measurement, not an
    // interpolated estimate -- and cross-checking nearby NWS stations
    // (LaGuardia/Central Park/Teterboro) showed 2-3F of *real* variation
    // across a few miles at the same moment, which is the actual source of
    // "the OS says something different from Apple Weather/Google": different
    // apps often read different nearby stations, not a bug in either one.
    static std::optional<std::pair<double, std::string>> fetchWeather(double lat, double lon) {
        try {
            cpr::Header ua{{"User-Agent", "CLI-OS-weather (educational project, no contact)"}};

            cpr::Response pointsResp = cpr::Get(
                cpr::Url{"https://api.weather.gov/points/" + std::to_string(lat) + "," + std::to_string(lon)},
                ua, cpr::Timeout{4000});
            if (pointsResp.status_code != 200) return std::nullopt;
            auto pj = nlohmann::json::parse(pointsResp.text);
            std::string stationsUrl = pj["properties"]["observationStations"];

            cpr::Response stationsResp = cpr::Get(cpr::Url{stationsUrl}, ua, cpr::Timeout{4000});
            if (stationsResp.status_code != 200) return std::nullopt;
            auto sj = nlohmann::json::parse(stationsResp.text);
            if (!sj.contains("features") || sj["features"].empty()) return std::nullopt;
            std::string stationUrl = sj["features"][0]["id"];

            cpr::Response obsResp = cpr::Get(cpr::Url{stationUrl + "/observations/latest"}, ua, cpr::Timeout{4000});
            if (obsResp.status_code != 200) return std::nullopt;
            auto oj = nlohmann::json::parse(obsResp.text);
            const auto& props = oj["properties"];
            if (!props.contains("temperature") || props["temperature"]["value"].is_null()) return std::nullopt;

            double tempC = props["temperature"]["value"];
            double tempF = tempC * 9.0 / 5.0 + 32.0;
            std::string desc = props.value("textDescription", "");
            return std::make_pair(tempF, desc);
        } catch (const std::exception&) {
            return std::nullopt;
        }
    }

    // Manual override (`settings city <name>`): Open-Meteo's own geocoding
    // API resolves a name to exact coordinates + a canonical display name.
    static std::optional<std::tuple<double, double, std::string>> geocodeCity(const std::string& name) {
        try {
            std::string encoded = name;
            for (char& c : encoded) if (c == ' ') c = '+';

            cpr::Response r = cpr::Get(
                cpr::Url{"https://geocoding-api.open-meteo.com/v1/search?name=" + encoded + "&count=1"},
                cpr::Timeout{4000});
            if (r.status_code != 200) return std::nullopt;

            auto j = nlohmann::json::parse(r.text);
            if (!j.contains("results") || j["results"].empty()) return std::nullopt;

            const auto& first = j["results"][0];
            double lat = first.value("latitude", 0.0);
            double lon = first.value("longitude", 0.0);
            std::string cityName = first.value("name", name);
            std::string admin1 = first.value("admin1", "");
            std::string display = admin1.empty() ? cityName : (cityName + ", " + admin1);
            return std::make_tuple(lat, lon, display);
        } catch (const std::exception&) {
            return std::nullopt;
        }
    }

    void refreshWithManualCity(const std::string& city) {
        auto geo = geocodeCity(city);
        if (!geo) return;
        auto [lat, lon, display] = *geo;

        auto weather = fetchWeather(lat, lon);
        if (!weather) return;
        auto [tempF, desc] = *weather;

        std::lock_guard<std::mutex> lock(statusBarMutex);
        cachedLocation = display;
        cachedWeather = std::to_string(static_cast<int>(std::lround(tempF))) + "°F " + weatherEmoji(desc);
    }

    // Auto-detect: ip-api.com's geo-IP gives precise lat/lon plus a stable
    // city/region name directly. Weather then comes from Open-Meteo *by
    // those exact coordinates* -- no place-name lookup involved at all.
    //
    // An earlier version routed the auto-detected zip through wttr.in's own
    // name search, which turned out to be unstable: identical requests for
    // the same zip returned different, sometimes distant, neighborhoods
    // (Steinway one run, Elmhurst the next) even though the underlying IP
    // and zip never changed. wttr.in has since been dropped entirely from
    // the weather pipeline in favor of Open-Meteo, which is coordinate-based
    // with no ambiguous text matching involved.
    void refreshWithAutoDetect() {
        try {
            cpr::Response geo = cpr::Get(
                cpr::Url{"http://ip-api.com/json/?fields=status,city,regionName,lat,lon"},
                cpr::Timeout{3000});
            if (geo.status_code != 200) return;

            auto gj = nlohmann::json::parse(geo.text);
            if (gj.value("status", "") != "success") return;

            double lat = gj.value("lat", 0.0);
            double lon = gj.value("lon", 0.0);
            std::string geoCity = gj.value("city", "");
            std::string geoRegion = gj.value("regionName", "");

            auto weather = fetchWeather(lat, lon);
            if (!weather) return;
            auto [tempF, desc] = *weather;

            std::lock_guard<std::mutex> lock(statusBarMutex);
            cachedLocation = geoRegion.empty() ? geoCity : (geoCity + ", " + geoRegion);
            cachedWeather = std::to_string(static_cast<int>(std::lround(tempF))) + "°F " + weatherEmoji(desc);
        } catch (const std::exception&) {
            // Leave whatever was cached before (possibly still empty).
        }
    }

    void renderStatusBar() {
        std::string left = "CLI-OS";
        std::vector<std::string> parts;

        {
            std::lock_guard<std::mutex> lock(statusBarMutex);
            if (statusBarSettings.showLocation && !cachedLocation.empty()) parts.push_back(cachedLocation);
            if (statusBarSettings.showWeather && !cachedWeather.empty()) parts.push_back(cachedWeather);
            if (statusBarSettings.showTime) parts.push_back(formatTime(statusBarSettings.timeFormat));
        }

        std::string right;
        for (size_t i = 0; i < parts.size(); ++i) {
            if (i > 0) right += "     ";
            right += parts[i];
        }

        int width = Console::TerminalWidth();
        int padding = width - static_cast<int>(left.size()) - static_cast<int>(right.size());
        if (padding < 1) padding = 1;

        std::string line = left + std::string(static_cast<size_t>(padding), ' ') + right;
        if (static_cast<int>(line.size()) > width) line = line.substr(0, static_cast<size_t>(width));

        Console::PrintStatusBar(line);
    }

    void registerCommands() {
        auto shutdown = [this](const std::vector<std::string>&) {
            Console::SetColor(Console::Color::Red);
            Console::PrintLine("Shutting down CLI OS...");
            isRunning = false;
        };
        commands["exit"] = shutdown;
        commands["shutdown"] = shutdown;

        commands["clear"] = [](const std::vector<std::string>&) {
            Console::Clear();
        };

        commands["sysinfo"] = [](const std::vector<std::string>&) {
            Console::SetColor(Console::Color::Magenta);
            Console::PrintLine("OS: Custom C++ CLI OS Shell v1.0");
            Console::PrintLine("Arch: Simulated Bare-Metal Environment");
        };

        commands["test"] = [](const std::vector<std::string>&) {
            Console::SetColor(Console::Color::Yellow);
            Console::PrintLine("Hello from the 'test' command!");
        };

        commands["help"] = [this](const std::vector<std::string>&) {
            Console::SetColor(Console::Color::Cyan);
            std::string list;
            for (const auto& [name, handler] : commands) {
                if (!list.empty()) list += ", ";
                list += name;
            }
            Console::PrintLine("Available Commands: " + list);
        };

        commands["reboot"] = [](const std::vector<std::string>&) {
            Console::SetColor(Console::Color::Red);
            Console::PrintLine("Rebooting system..");
            Console::Clear();
            Console::Init();
        };

        // alu <op> <a> [b]
        // Skeleton: basic logic gates only (and, or, xor, not, nand, nor, xnor).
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

        commands["guess"] = [](const std::vector<std::string>&) {
            // Generate a random number from 1-100
            std::random_device rd;
            std::mt19937 gen(rd());
            std::uniform_int_distribution<int> distrib(1, 100);
            int number = distrib(gen);
            Console::SetColor(Console::Color::Green);
            Console::PrintLine("Welcome to the Number Guessing Game!");
            bool isGameRunning = true;
            
            while (isGameRunning) {
                Console::SetColor(Console::Color::Cyan);
                std::optional<std::string> guessString = Console::Input("I'm thinking of a number from 1 to 100.. what do you think it is?: ");
                if (!guessString) {
                    Console::SetColor(Console::Color::Red);
                    Console::PrintLine("Input closed.");
                    return;
                }

                int guess;
                try {
                    guess = std::stoi(*guessString);
                } catch (const std::exception&) {
                    if (guessString == "quit" || guessString == "exit") {
                        return;
                    }
                    Console::SetColor(Console::Color::Red);
                    Console::PrintLine("Error: '" + *guessString + "' isn't a valid number, try again.");
                    continue;
                }

                Console::SetColor(Console::Color::Yellow);
                if (guess > number) {
                    Console::PrintLine("> Your guess is bigger!");
                    continue;
                } else if (guess < number) {
                    Console::PrintLine("< Your guess is smaller!");
                    continue;
                } else {
                    Console::PrintLine("🎉 You got it right! 🎉");
                    Console::PrintLine("Exiting Number Guessing Game..");
                    isGameRunning = false;
                }
            }
        };


        // Real-time Snake: w/a/s/d to move, p to pause (shows status + high
        // score), q to quit. Runs in raw terminal mode so keys register
        // immediately without needing Enter.
        commands["snake"] = [this](const std::vector<std::string>&) {
            struct RawModeGuard {
                RawModeGuard() { Console::EnableRawMode(); }
                ~RawModeGuard() { Console::DisableRawMode(); }
            } rawGuard;

            constexpr int width = 30;
            constexpr int height = 15;

            enum class Direction { Up, Down, Left, Right };
            Direction dir = Direction::Right;

            std::deque<std::pair<int, int>> snake; // {row, col}, front = head
            snake.push_back({height / 2, width / 2});
            snake.push_back({height / 2, width / 2 - 1});
            snake.push_back({height / 2, width / 2 - 2});

            std::random_device rd;
            std::mt19937 gen(rd());
            std::uniform_int_distribution<int> rowDist(1, height - 2);
            std::uniform_int_distribution<int> colDist(1, width - 2);

            auto placeFood = [&]() {
                std::pair<int, int> food{0, 0};
                bool onSnake;
                do {
                    food = {rowDist(gen), colDist(gen)};
                    onSnake = false;
                    for (const auto& segment : snake) {
                        if (segment == food) { onSnake = true; break; }
                    }
                } while (onSnake);
                return food;
            };

            std::pair<int, int> food = placeFood();
            int score = 0;
            bool gameOver = false;

            auto render = [&](const std::string& statusMessage) {
                Console::Clear();
                Console::SetColor(Console::Color::White);
                Console::PrintLine("SNAKE  |  score: " + std::to_string(score) +
                                    "   high score: " + std::to_string(snakeHighScore) +
                                    "   [wasd/arrows move, p pause, q quit]");

                for (int r = 0; r < height; ++r) {
                    std::string line;
                    for (int c = 0; c < width; ++c) {
                        if (r == 0 || r == height - 1 || c == 0 || c == width - 1) {
                            line += '#';
                        } else if (r == food.first && c == food.second) {
                            line += '*';
                        } else {
                            bool isSnake = false;
                            for (const auto& segment : snake) {
                                if (segment.first == r && segment.second == c) {
                                    isSnake = true;
                                    break;
                                }
                            }
                            line += isSnake ? 'o' : ' ';
                        }
                    }
                    Console::PrintLine(line);
                }

                if (!statusMessage.empty()) {
                    Console::SetColor(Console::Color::Yellow);
                    Console::PrintLine(statusMessage);
                }
            };

            render("");

            while (!gameOver) {
                std::optional<char> key = Console::ReadKeyNonBlocking();
                if (key) {
                    char k = *key;
                    if (k == 'q' || k == 'Q') {
                        break;
                    } else if (k == 'p' || k == 'P') {
                        render("-- PAUSED -- score: " + std::to_string(score) +
                               "  high score: " + std::to_string(snakeHighScore) +
                               " -- press any key to resume, q to quit --");
                        char resumeKey = Console::ReadKey(); // block while paused
                        if (resumeKey == 'q' || resumeKey == 'Q') break;
                    } else if ((k == 'w' || k == 'W') && dir != Direction::Down) {
                        dir = Direction::Up;
                    } else if ((k == 's' || k == 'S') && dir != Direction::Up) {
                        dir = Direction::Down;
                    } else if ((k == 'a' || k == 'A') && dir != Direction::Right) {
                        dir = Direction::Left;
                    } else if ((k == 'd' || k == 'D') && dir != Direction::Left) {
                        dir = Direction::Right;
                    } else if (k == 27) {
                        // Arrow keys send ESC '[' <A/B/C/D>. The two bytes after
                        // ESC arrive together as part of the same sequence, so
                        // it's safe to poll for them right away. If the byte
                        // right after Esc isn't '[', it's an unrelated key that
                        // happened to arrive quickly (fast typing/pasted input)
                        // -- push it back so it's still processed as the next
                        // real keystroke instead of silently discarding it.
                        std::optional<char> bracket = Console::ReadKeyNonBlocking();
                        if (bracket && *bracket != '[') Console::PushBackKey(*bracket);
                        if (bracket && *bracket == '[') {
                            std::optional<char> arrow = Console::ReadKeyNonBlocking();
                            if (arrow == 'A' && dir != Direction::Down) {
                                dir = Direction::Up;
                            } else if (arrow == 'B' && dir != Direction::Up) {
                                dir = Direction::Down;
                            } else if (arrow == 'C' && dir != Direction::Left) {
                                dir = Direction::Right;
                            } else if (arrow == 'D' && dir != Direction::Right) {
                                dir = Direction::Left;
                            }
                        }
                    }
                }

                auto [headRow, headCol] = snake.front();
                switch (dir) {
                    case Direction::Up:    --headRow; break;
                    case Direction::Down:  ++headRow; break;
                    case Direction::Left:  --headCol; break;
                    case Direction::Right: ++headCol; break;
                }

                bool hitWall = headRow <= 0 || headRow >= height - 1 ||
                               headCol <= 0 || headCol >= width - 1;
                bool hitSelf = false;
                for (const auto& segment : snake) {
                    if (segment.first == headRow && segment.second == headCol) {
                        hitSelf = true;
                        break;
                    }
                }

                if (hitWall || hitSelf) {
                    gameOver = true;
                    break;
                }

                snake.push_front({headRow, headCol});
                if (headRow == food.first && headCol == food.second) {
                    ++score;
                    food = placeFood();
                } else {
                    snake.pop_back();
                }

                render("");
                std::this_thread::sleep_for(std::chrono::milliseconds(150));
            }

            if (score > snakeHighScore) {
                snakeHighScore = score;
                // Save immediately (not just on clean exit) so an abrupt
                // kill/crash doesn't lose a high score you just earned.
                if (persistenceSettings.persistHighScores) saveConfig();
            }

            Console::SetColor(Console::Color::Green);
            Console::PrintLine("Game over! Final score: " + std::to_string(score) +
                                "   High score: " + std::to_string(snakeHighScore));
        };

        commands["joke"] = []([[maybe_unused]] const std::vector<std::string>& args) {
            // 1. Send the HTTP GET request via CPR
            cpr::Response r = cpr::Get(cpr::Url{"https://official-joke-api.appspot.com/random_joke"});
            
            // 2. Check if the network request succeeded
            if (r.status_code == 200) {
                try {
                    // 3. Parse the JSON text payload
                    auto jsonResponse = nlohmann::json::parse(r.text);
                    std::string setup = jsonResponse["setup"];
                    std::string punchline = jsonResponse["punchline"];

                    // 4. Print the output using your Console UI methods
                    Console::SetColor(Console::Color::Cyan);
                    Console::PrintLine(setup);
                    Console::PrintLine(punchline);
                    
                } catch (const std::exception& e) {
                    Console::SetColor(Console::Color::Red);
                    Console::PrintLine("Error: Failed to parse joke data.");
                    return;
                }
            } else {
                Console::SetColor(Console::Color::Red);
                Console::PrintLine("Error: Could not reach the Joke API.");
                return;
            }
        };

        commands["ip-address"] = [](const std::vector<std::string>&) {
            Console::SetColor(Console::Color::White);
            CURL* curl;
            CURLcode res;
            std::string responseString;

            curl_global_init(CURL_GLOBAL_DEFAULT);
            curl = curl_easy_init();

            if (curl) {
                curl_easy_setopt(curl, CURLOPT_URL, "https://api.ipify.org");
                curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, WriteCallback);
                curl_easy_setopt(curl, CURLOPT_WRITEDATA, &responseString);

                res = curl_easy_perform(curl);

                if (res != CURLE_OK) {
                    Console::SetColor(Console::Color::Red);
                    Console::PrintLine("Error: curl_easy_perform() failed: " + std::string(curl_easy_strerror(res)));
                } else {
                    Console::PrintLine("IPv4 Address: " + responseString);
                }

                curl_easy_cleanup(curl);
            }

            curl_global_cleanup();
        };

        // Skeleton settings menu for the top status bar. Run with no
        // arguments to see current values; pass <option> <value> to change one.
        commands["settings"] = [this](const std::vector<std::string>& args) {
            auto onOff = [](bool v) { return v ? "on" : "off"; };

            if (args.empty()) {
                std::lock_guard<std::mutex> lock(statusBarMutex);
                Console::SetColor(Console::Color::Cyan);
                Console::PrintLine("Status bar settings:");
                Console::PrintLine("  location    <on|off>        currently: " + std::string(onOff(statusBarSettings.showLocation)));
                Console::PrintLine("  weather     <on|off>        currently: " + std::string(onOff(statusBarSettings.showWeather)));
                Console::PrintLine("  time        <on|off>        currently: " + std::string(onOff(statusBarSettings.showTime)));
                Console::PrintLine("  timeformat  <short|long>    currently: " +
                                    std::string(statusBarSettings.timeFormat == TimeFormat::Long ? "long" : "short") +
                                    "   (short: \"12:42 PM\", long: \"Thu, Jul 30, 12:42 PM\")");
                Console::PrintLine("  city        <name>          currently: " +
                                    (configuredCity.empty() ? std::string("auto-detect (by IP -- unreliable off your real network)") : configuredCity));
                Console::PrintLine("  refresh                     re-fetch location & weather now");
                Console::PrintLine("Usage: settings <option> <value...>");
                return;
            }

            const std::string& option = args[0];

            if (option == "city") {
                if (args.size() < 2) {
                    Console::SetColor(Console::Color::Red);
                    Console::PrintLine("Usage: settings city <name>   (e.g. settings city Astoria,New York)");
                    return;
                }
                std::string city = args[1];
                for (size_t i = 2; i < args.size(); ++i) city += " " + args[i];

                {
                    std::lock_guard<std::mutex> lock(statusBarMutex);
                    configuredCity = city;
                }

                Console::SetColor(Console::Color::Yellow);
                Console::PrintLine("Fetching weather for '" + city + "'...");
                refreshStatusBarData();
                renderStatusBar();
                Console::SetColor(Console::Color::Green);
                Console::PrintLine("Updated.");
                return;
            }

            if (option == "refresh") {
                Console::SetColor(Console::Color::Yellow);
                Console::PrintLine("Refreshing location & weather...");
                refreshStatusBarData();
                renderStatusBar();
                Console::SetColor(Console::Color::Green);
                Console::PrintLine("Done.");
                return;
            }

            if (args.size() < 2) {
                Console::SetColor(Console::Color::Red);
                Console::PrintLine("Usage: settings <option> <value>  (run 'settings' with no args for the menu)");
                return;
            }

            const std::string& value = args[1];

            {
                std::lock_guard<std::mutex> lock(statusBarMutex);
                if (option == "location") {
                    if (value == "on") statusBarSettings.showLocation = true;
                    else if (value == "off") statusBarSettings.showLocation = false;
                    else { Console::SetColor(Console::Color::Red); Console::PrintLine("Error: expected 'on' or 'off'."); return; }
                } else if (option == "weather") {
                    if (value == "on") statusBarSettings.showWeather = true;
                    else if (value == "off") statusBarSettings.showWeather = false;
                    else { Console::SetColor(Console::Color::Red); Console::PrintLine("Error: expected 'on' or 'off'."); return; }
                } else if (option == "time") {
                    if (value == "on") statusBarSettings.showTime = true;
                    else if (value == "off") statusBarSettings.showTime = false;
                    else { Console::SetColor(Console::Color::Red); Console::PrintLine("Error: expected 'on' or 'off'."); return; }
                } else if (option == "timeformat") {
                    if (value == "short") statusBarSettings.timeFormat = TimeFormat::Short;
                    else if (value == "long") statusBarSettings.timeFormat = TimeFormat::Long;
                    else { Console::SetColor(Console::Color::Red); Console::PrintLine("Error: expected 'short' or 'long'."); return; }
                } else {
                    Console::SetColor(Console::Color::Red);
                    Console::PrintLine("Error: unknown setting '" + option + "'.");
                    return;
                }
            }

            renderStatusBar();
            Console::SetColor(Console::Color::Green);
            Console::PrintLine("Updated.");
        };

        // Controls what gets persisted to ~/.clios_config.json and when.
        // High scores and settings are each persisted by default; this is
        // where that's made fully configurable per category, plus manual
        // save/load/clear on top of the automatic on-exit save.
        commands["persist"] = [this](const std::vector<std::string>& args) {
            auto onOff = [](bool v) { return v ? "on" : "off"; };

            if (args.empty()) {
                Console::SetColor(Console::Color::Cyan);
                Console::PrintLine("Persistence settings (file: " + configFilePath() + "):");
                Console::PrintLine("  settings     <on|off>   currently: " + std::string(onOff(persistenceSettings.persistSettings)) +
                                    "   (status bar toggles, time format, city)");
                Console::PrintLine("  highscores   <on|off>   currently: " + std::string(onOff(persistenceSettings.persistHighScores)) +
                                    "   (e.g. snake's high score)");
                Console::PrintLine("  autosave     <on|off>   currently: " + std::string(onOff(persistenceSettings.autoSaveOnExit)) +
                                    "   (save automatically on exit)");
                Console::PrintLine("  save                    write current state to disk now");
                Console::PrintLine("  load                    reload state from disk now (overwrites in-memory state)");
                Console::PrintLine("  clear                   delete the saved file (reset to defaults next boot)");
                Console::PrintLine("Usage: persist <option> <value>");
                return;
            }

            const std::string& option = args[0];

            if (option == "save") {
                bool ok = saveConfig();
                Console::SetColor(ok ? Console::Color::Green : Console::Color::Red);
                Console::PrintLine(ok ? "Saved to " + configFilePath() : "Error: could not write config file.");
                return;
            }

            if (option == "load") {
                bool ok = loadConfig();
                Console::SetColor(ok ? Console::Color::Green : Console::Color::Red);
                Console::PrintLine(ok ? "Loaded from " + configFilePath() : "Error: no config file found (or couldn't read it).");
                if (ok) renderStatusBar();
                return;
            }

            if (option == "clear") {
                // Reset in-memory state too, not just delete the file --
                // otherwise, if autosave-on-exit is still on, exiting this
                // same session would immediately recreate the file from the
                // still-customized state, contradicting "reset to defaults".
                bool fileExisted = (std::remove(configFilePath().c_str()) == 0);
                persistenceSettings = PersistenceSettings{};
                configuredCity.clear();
                snakeHighScore = 0;
                {
                    std::lock_guard<std::mutex> lock(statusBarMutex);
                    statusBarSettings = StatusBarSettings{};
                }
                renderStatusBar();

                Console::SetColor(Console::Color::Yellow);
                Console::PrintLine(fileExisted ? "Cleared saved config and reset to defaults."
                                                : "No saved config file existed; reset in-memory state to defaults anyway.");
                return;
            }

            if (args.size() < 2) {
                Console::SetColor(Console::Color::Red);
                Console::PrintLine("Usage: persist <option> <value>  (run 'persist' with no args for the menu)");
                return;
            }

            const std::string& value = args[1];
            bool enabled;
            if (value == "on") enabled = true;
            else if (value == "off") enabled = false;
            else {
                Console::SetColor(Console::Color::Red);
                Console::PrintLine("Error: expected 'on' or 'off'.");
                return;
            }

            if (option == "settings") persistenceSettings.persistSettings = enabled;
            else if (option == "highscores") persistenceSettings.persistHighScores = enabled;
            else if (option == "autosave") persistenceSettings.autoSaveOnExit = enabled;
            else {
                Console::SetColor(Console::Color::Red);
                Console::PrintLine("Error: unknown option '" + option + "'.");
                return;
            }

            Console::SetColor(Console::Color::Green);
            Console::PrintLine("Updated.");
        };


        // --- Filesystem commands (backed by VFS::FileSystem) -------------------
        commands["pwd"] = [this](const std::vector<std::string>&) {
            Console::SetColor(Console::Color::White);
            Console::PrintLine(fileSystem.GetCurrentPath());
        };

        commands["ls"] = [this](const std::vector<std::string>& args) {
            std::string path = args.empty() ? "." : args[0];
            if (!fileSystem.Exists(path)) {
                Console::SetColor(Console::Color::Red);
                Console::PrintLine("ls: cannot access '" + path + "': No such file or directory");
                return;
            }
            if (!fileSystem.IsDirectory(path)) {
                Console::SetColor(Console::Color::White);
                Console::PrintLine(path);
                return;
            }

            auto entries = fileSystem.List(path);
            Console::SetColor(Console::Color::White);
            std::string line;
            for (size_t i = 0; i < entries.size(); ++i) {
                if (i > 0) line += "  ";
                line += entries[i];
            }
            Console::PrintLine(line);
        };

        commands["cd"] = [this](const std::vector<std::string>& args) {
            std::string path = args.empty() ? "/" : args[0];
            if (!fileSystem.ChangeDirectory(path)) {
                Console::SetColor(Console::Color::Red);
                Console::PrintLine("cd: no such directory: " + path);
            }
        };

        commands["mkdir"] = [this](const std::vector<std::string>& args) {
            if (args.empty()) {
                Console::SetColor(Console::Color::Red);
                Console::PrintLine("Usage: mkdir <name>");
                return;
            }
            if (!fileSystem.CreateDirectory(args[0])) {
                Console::SetColor(Console::Color::Red);
                Console::PrintLine("mkdir: cannot create directory '" + args[0] + "': already exists, or parent directory is missing");
            }
        };

        commands["touch"] = [this](const std::vector<std::string>& args) {
            if (args.empty()) {
                Console::SetColor(Console::Color::Red);
                Console::PrintLine("Usage: touch <name>");
                return;
            }
            if (fileSystem.Exists(args[0])) return; // real touch just updates mtime; we don't track that, so existing files are a no-op
            if (!fileSystem.CreateFile(args[0])) {
                Console::SetColor(Console::Color::Red);
                Console::PrintLine("touch: cannot create '" + args[0] + "': parent directory is missing");
            }
        };

        commands["rm"] = [this](const std::vector<std::string>& args) {
            if (args.empty()) {
                Console::SetColor(Console::Color::Red);
                Console::PrintLine("Usage: rm [-r] <path>");
                return;
            }

            bool recursive = false;
            std::string path;
            for (const auto& a : args) {
                if (a == "-r" || a == "-rf" || a == "-fr") recursive = true;
                else path = a;
            }

            if (path.empty() || !fileSystem.Remove(path, recursive)) {
                Console::SetColor(Console::Color::Red);
                Console::PrintLine("rm: cannot remove '" + (path.empty() ? args[0] : path) +
                                    "': doesn't exist, or is a non-empty directory (use -r)");
            }
        };

        commands["cat"] = [this](const std::vector<std::string>& args) {
            if (args.empty()) {
                Console::SetColor(Console::Color::Red);
                Console::PrintLine("Usage: cat <file>");
                return;
            }
            auto content = fileSystem.ReadFile(args[0]);
            if (!content) {
                Console::SetColor(Console::Color::Red);
                Console::PrintLine("cat: '" + args[0] + "': no such file (or it's a directory)");
                return;
            }
            Console::SetColor(Console::Color::White);
            Console::PrintLine(*content);
        };

        commands["mv"] = [this](const std::vector<std::string>& args) {
            if (args.size() < 2) {
                Console::SetColor(Console::Color::Red);
                Console::PrintLine("Usage: mv <source> <dest>");
                return;
            }
            if (!fileSystem.Move(args[0], args[1])) {
                Console::SetColor(Console::Color::Red);
                Console::PrintLine("mv: cannot move '" + args[0] + "' to '" + args[1] + "'");
            }
        };

        commands["cp"] = [this](const std::vector<std::string>& args) {
            if (args.size() < 2) {
                Console::SetColor(Console::Color::Red);
                Console::PrintLine("Usage: cp <source> <dest>");
                return;
            }
            if (!fileSystem.Copy(args[0], args[1])) {
                Console::SetColor(Console::Color::Red);
                Console::PrintLine("cp: cannot copy '" + args[0] + "' to '" + args[1] + "'");
            }
        };

        // osvim <file>: a small modal editor in the spirit of vim/neovim --
        // NORMAL/INSERT/COMMAND modes, hjkl + arrow movement, i/a/o/O to
        // enter insert, x to delete a char, dd to delete a line, and
        // :w / :q / :wq / :q! in command mode. Reads/writes through the VFS,
        // not the real disk. Not full vim (no visual mode, no regex, no
        // undo) -- a skeleton of the real thing, same spirit as `alu`.

        // Note: buggy.
        commands["osvim"] = [this](const std::vector<std::string>& args) {
            if (args.empty()) {
                Console::SetColor(Console::Color::Red);
                Console::PrintLine("Usage: osvim <file>");
                return;
            }
            const std::string path = args[0];

            if (fileSystem.IsDirectory(path)) {
                Console::SetColor(Console::Color::Red);
                Console::PrintLine("osvim: '" + path + "' is a directory");
                return;
            }

            struct RawModeGuard {
                RawModeGuard() { Console::EnableRawMode(); }
                ~RawModeGuard() { Console::DisableRawMode(); }
            } rawGuard;

            // --- Load buffer ---------------------------------------------
            std::vector<std::string> lines;
            bool isNewFile = false;
            if (auto existing = fileSystem.ReadFile(path)) {
                std::stringstream ss(*existing);
                std::string l;
                while (std::getline(ss, l, '\n')) lines.push_back(l);
                if (lines.empty()) lines.push_back("");
            } else {
                isNewFile = true;
                lines.push_back("");
            }

            enum class Mode { Normal, Insert, Command };
            Mode mode = Mode::Normal;
            int cursorRow = 0, cursorCol = 0, scrollOffset = 0;
            bool dirty = false;
            bool quit = false;
            std::string commandBuffer;
            std::string statusMessage = isNewFile ? "\"" + path + "\" [New File]" : "";

            auto clampCol = [&]() {
                int maxCol = static_cast<int>(lines[cursorRow].size());
                if (cursorCol > maxCol) cursorCol = maxCol;
                if (cursorCol < 0) cursorCol = 0;
            };

            // Shared by NORMAL and INSERT: arrow keys always just move.
            auto handleArrow = [&](char arrow) {
                if (arrow == 'A') { cursorRow = std::max(0, cursorRow - 1); clampCol(); }
                else if (arrow == 'B') { cursorRow = std::min(static_cast<int>(lines.size()) - 1, cursorRow + 1); clampCol(); }
                else if (arrow == 'C') { cursorCol = std::min(static_cast<int>(lines[cursorRow].size()), cursorCol + 1); }
                else if (arrow == 'D') { cursorCol = std::max(0, cursorCol - 1); }
            };

            // Returns true if `key` was an escape sequence (arrow key) and
            // handled it; false means `key` was a plain, standalone Escape.
            auto tryHandleArrowAfterEsc = [&]() -> bool {
                std::optional<char> bracket = Console::ReadKeyNonBlocking();
                if (!bracket) return false; // nothing followed -- plain Esc
                if (*bracket != '[') {
                    Console::PushBackKey(*bracket); // not an arrow sequence -- don't lose this keystroke
                    return false;
                }
                std::optional<char> arrow = Console::ReadKeyNonBlocking();
                if (arrow) handleArrow(*arrow);
                return true;
            };

            auto render = [&]() {
                Console::Clear();
                // Clear() reserves row 1 for the status bar (cursor starts at
                // row 2), so the budget here needs 3 rows subtracted, not 2:
                // one for that reserved top row, one for the mode line, one
                // for the command/message line below it. Getting this wrong
                // means the terminal has to scroll once a message is shown,
                // which drags row 1 out from under the status bar's fixed
                // \033[1;1H write -- exactly the "mixes with input" bug.
                int visibleLines = std::max(1, Console::TerminalHeight() - 3);

                if (cursorRow < scrollOffset) scrollOffset = cursorRow;
                if (cursorRow >= scrollOffset + visibleLines) scrollOffset = cursorRow - visibleLines + 1;

                for (int i = 0; i < visibleLines; ++i) {
                    int idx = scrollOffset + i;
                    if (idx >= static_cast<int>(lines.size())) {
                        Console::SetColor(Console::Color::Blue);
                        Console::PrintLine("~");
                        continue;
                    }

                    Console::SetColor(Console::Color::White);
                    const std::string& l = lines[idx];
                    if (idx == cursorRow) {
                        std::string before = l.substr(0, cursorCol);
                        std::string cur = (cursorCol < static_cast<int>(l.size())) ? std::string(1, l[cursorCol]) : " ";
                        std::string after = (cursorCol < static_cast<int>(l.size())) ? l.substr(cursorCol + 1) : "";
                        Console::Print(before);
                        Console::Print("\033[7m" + cur + "\033[0m"); // reverse video = cursor
                        Console::PrintLine(after);
                    } else {
                        Console::PrintLine(l);
                    }
                }

                Console::SetColor(Console::Color::Cyan);
                std::string modeStr = mode == Mode::Insert ? "INSERT" : (mode == Mode::Command ? "COMMAND" : "NORMAL");
                Console::PrintLine("-- " + modeStr + " --  " + path + (dirty ? " [+]" : "") +
                                    "   Ln " + std::to_string(cursorRow + 1) + ", Col " + std::to_string(cursorCol + 1));

                // Always emit this row (blank if nothing to show) rather than
                // omitting it -- printing a variable number of rows per frame
                // is exactly what makes the total height budget above
                // unreliable. Print() (not PrintLine) so no trailing newline
                // is emitted while sitting on the terminal's last row, which
                // would itself force a one-line scroll.
                if (mode == Mode::Command) {
                    Console::SetColor(Console::Color::Yellow);
                    Console::Print(":" + commandBuffer);
                } else {
                    Console::SetColor(Console::Color::Green);
                    Console::Print(statusMessage);
                }
            };

            auto writeToDisk = [&]() -> bool {
                std::string joined;
                for (size_t i = 0; i < lines.size(); ++i) {
                    joined += lines[i];
                    if (i + 1 < lines.size()) joined += "\n";
                }
                return fileSystem.WriteFile(path, joined);
            };

            render();

            while (!quit) {
                char key = Console::ReadKey(); // blocking: no tick loop needed, just wait for the next key

                if (mode == Mode::Normal) {
                    statusMessage.clear();
                    if (key == 'h') {
                        cursorCol = std::max(0, cursorCol - 1);
                    } else if (key == 'l') {
                        cursorCol = std::min(static_cast<int>(lines[cursorRow].size()), cursorCol + 1);
                    } else if (key == 'j') {
                        cursorRow = std::min(static_cast<int>(lines.size()) - 1, cursorRow + 1);
                        clampCol();
                    } else if (key == 'k') {
                        cursorRow = std::max(0, cursorRow - 1);
                        clampCol();
                    } else if (key == 'i') {
                        mode = Mode::Insert;
                    } else if (key == 'a') {
                        cursorCol = std::min(static_cast<int>(lines[cursorRow].size()), cursorCol + 1);
                        mode = Mode::Insert;
                    } else if (key == 'o') {
                        lines.insert(lines.begin() + cursorRow + 1, "");
                        ++cursorRow;
                        cursorCol = 0;
                        mode = Mode::Insert;
                        dirty = true;
                    } else if (key == 'O') {
                        lines.insert(lines.begin() + cursorRow, "");
                        cursorCol = 0;
                        mode = Mode::Insert;
                        dirty = true;
                    } else if (key == 'x') {
                        if (cursorCol < static_cast<int>(lines[cursorRow].size())) {
                            lines[cursorRow].erase(cursorCol, 1);
                            dirty = true;
                        }
                    } else if (key == 'd') {
                        // Only "dd" (delete line) is implemented -- any other
                        // second key is silently dropped rather than acting
                        // as its own command (a real vim would chain d+motion).
                        char next = Console::ReadKey();
                        if (next == 'd') {
                            if (lines.size() > 1) {
                                lines.erase(lines.begin() + cursorRow);
                                if (cursorRow >= static_cast<int>(lines.size())) cursorRow = static_cast<int>(lines.size()) - 1;
                            } else {
                                lines[0] = "";
                            }
                            clampCol();
                            dirty = true;
                        }
                    } else if (key == ':') {
                        mode = Mode::Command;
                        commandBuffer.clear();
                    } else if (key == 27) {
                        tryHandleArrowAfterEsc(); // plain Esc in Normal mode is just a no-op
                    }
                } else if (mode == Mode::Insert) {
                    if (key == 27) {
                        if (!tryHandleArrowAfterEsc()) {
                            mode = Mode::Normal;
                            if (cursorCol > 0) --cursorCol; // vim-like: cursor steps back on leaving insert
                        }
                    } else if (key == '\r' || key == '\n') {
                        std::string rest = lines[cursorRow].substr(cursorCol);
                        lines[cursorRow] = lines[cursorRow].substr(0, cursorCol);
                        lines.insert(lines.begin() + cursorRow + 1, rest);
                        ++cursorRow;
                        cursorCol = 0;
                        dirty = true;
                    } else if (key == '\x7f' || key == '\b') {
                        if (cursorCol > 0) {
                            lines[cursorRow].erase(cursorCol - 1, 1);
                            --cursorCol;
                            dirty = true;
                        } else if (cursorRow > 0) {
                            cursorCol = static_cast<int>(lines[cursorRow - 1].size());
                            lines[cursorRow - 1] += lines[cursorRow];
                            lines.erase(lines.begin() + cursorRow);
                            --cursorRow;
                            dirty = true;
                        }
                    } else if (static_cast<unsigned char>(key) >= 32) {
                        lines[cursorRow].insert(lines[cursorRow].begin() + cursorCol, key);
                        ++cursorCol;
                        dirty = true;
                    }
                } else { // Mode::Command
                    if (key == 27) {
                        mode = Mode::Normal;
                        commandBuffer.clear();
                    } else if (key == '\r' || key == '\n') {
                        if (commandBuffer == "w" || commandBuffer == "wq" || commandBuffer == "x") {
                            bool ok = writeToDisk();
                            statusMessage = ok ? ("\"" + path + "\" written")
                                               : "Error: could not write file (parent directory may not exist)";
                            if (ok) dirty = false;
                            if (ok && commandBuffer != "w") quit = true;
                        } else if (commandBuffer == "q") {
                            if (dirty) statusMessage = "Error: no write since last change (use :q! to override)";
                            else quit = true;
                        } else if (commandBuffer == "q!") {
                            quit = true;
                        } else if (!commandBuffer.empty()) {
                            statusMessage = "Error: unknown command '" + commandBuffer + "'";
                        }
                        mode = Mode::Normal;
                        commandBuffer.clear();
                    } else if (key == '\x7f' || key == '\b') {
                        if (!commandBuffer.empty()) commandBuffer.pop_back();
                        else mode = Mode::Normal;
                    } else if (static_cast<unsigned char>(key) >= 32) {
                        commandBuffer += key;
                    }
                }

                if (!quit) render();
            }
        };
    }

    void handleCommand(const std::string& line) {
        std::istringstream stream(line);
        std::vector<std::string> tokens;
        std::string token;
        while (stream >> token) {
            tokens.push_back(token);
        }
        if (tokens.empty()) return;

        const std::string& cmd = tokens.front();
        std::vector<std::string> args(tokens.begin() + 1, tokens.end());

        auto it = commands.find(cmd);
        if (it != commands.end()) {
            it->second(args);
        } else {
            Console::SetColor(Console::Color::Red);
            Console::PrintLine("Error: Command '" + cmd + "' not found.");
        }
    }

public:
    Kernel() : isRunning(true) {
        registerCommands();
    }

    void Boot() {
        Console::Init();

        // Raw mode for the whole session (not just snake): once a background
        // thread can redraw the status bar at any moment, normal prompt
        // typing can no longer rely on the terminal's own automatic echo --
        // that echo happens outside our output mutex and can land on the
        // wrong row if it races the status bar's cursor-jumping redraw.
        // Console::Input() echoes manually instead, through the same
        // mutex-guarded path, so the two can never interleave.
        Console::EnableRawMode();

        // Best-effort: restores whatever was saved last time (settings,
        // high scores) before anything else runs, so a fresh weather fetch
        // or a fresh game doesn't clobber state that should have carried
        // over. Silently leaves defaults in place if no file exists yet.
        loadConfig();

        refreshStatusBarData(); // best-effort; leaves the bar blank on failure
        renderStatusBar();

        // Idle ticking: redraws the status bar every second (so the clock
        // stays current) even while sitting at the prompt with nothing
        // typed. Weather/location are also re-fetched periodically here --
        // without this, they'd be frozen at whatever they were at boot (or
        // the last `settings refresh`) while only the clock kept moving,
        // which is exactly the kind of "idle-ticked but actually stale" gap
        // that makes the weather look wrong after the OS has been up a while.
        clockThread = std::thread([this]() {
            constexpr int weatherRefreshEverySeconds = 600; // 10 minutes
            int secondsSinceWeatherRefresh = 0;

            while (isRunning.load()) {
                std::this_thread::sleep_for(std::chrono::seconds(1));
                if (!isRunning.load()) break;

                if (++secondsSinceWeatherRefresh >= weatherRefreshEverySeconds) {
                    secondsSinceWeatherRefresh = 0;
                    refreshStatusBarData(); // network call; fine to block this background thread
                }

                renderStatusBar();
            }
        });

        while (isRunning) {
            Console::SetColor(Console::Color::Green); // Prompt green
            std::optional<std::string> input = Console::Input("root@cli_os:" + fileSystem.GetCurrentPath() + "$ ");
            if (!input) { // EOF (e.g. Ctrl-D) or stream failure
                isRunning = false;
                break;
            }

            Console::SetColor(Console::Color::White); // White text output
            handleCommand(*input);
            renderStatusBar();
        }

        if (clockThread.joinable()) clockThread.join();

        if (persistenceSettings.autoSaveOnExit) {
            saveConfig();
        }

        Console::DisableRawMode(); // restore the terminal to normal cooked mode on exit
    }
};
