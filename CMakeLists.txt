cmake_minimum_required(VERSION 3.15)
project(CLI_OS VERSION 1.0 LANGUAGES CXX)

# Enforce Modern C++20 for Clang 17
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Add strict compilation flags to catch bugs early (Professional Touch)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    add_compile_options(-Wall -Wextra -Wpedantic -O2)
endif()

# Tell CMake to find all source files inside your src directory
file(GLOB_RECURSE SOURCES "src/*.cpp" "src/*.h")

# Define the final executable name and tie it to the source files
add_executable(clios ${SOURCES})

# Tell the compiler where your header files are located
target_include_directories(clios PRIVATE src)

# Third-party libraries used by commands like 'joke' (HTTP fetch + JSON parsing).
# Installed via Homebrew: `brew install cpr` / `brew install nlohmann-json`.
find_package(cpr REQUIRED)
find_package(nlohmann_json REQUIRED)
target_link_libraries(clios PRIVATE cpr::cpr nlohmann_json::nlohmann_json)
