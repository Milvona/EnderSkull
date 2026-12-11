cmake_minimum_required(VERSION 3.28)
project(EnderSkull VERSION 0.9.0 LANGUAGES C CXX)

string(TOLOWER "${CMAKE_SYSTEM_PROCESSOR}" target_cpu)
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8 OR NOT target_cpu MATCHES "^(amd64|x86_64|x64)$")
    message(FATAL_ERROR "EnderSkull requires an x86-64 target.")
endif()
if(WIN32)
    cmake_minimum_required(VERSION 3.29)
    set(CMAKE_LINKER_TYPE LLD)
    set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreadedDLL)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang" OR CMAKE_CXX_COMPILER_VERSION VERSION_LESS 18)
        message(FATAL_ERROR "EnderSkull requires Clang 18+ with libc++ on Linux.")
    endif()
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
    find_package(CURL 7.85 REQUIRED)
    find_package(OpenSSL REQUIRED COMPONENTS Crypto)
    find_package(PNG 1.6 REQUIRED)
    find_package(Threads REQUIRED)
else()
    message(FATAL_ERROR "EnderSkull supports Windows and Linux, not ${CMAKE_SYSTEM_NAME}.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_TLS_VERIFY ON)

include(FetchContent)

# Endstone v0.11.15 (BDS 26.60) and its header dependency.
FetchContent_Declare(
    expected-lite SYSTEM
    URL https://codeload.github.com/martinmoene/expected-lite/tar.gz/refs/tags/v0.8.0
    URL_HASH SHA256=27649f30bd9d4fe7b193ab3eb6f78c64d0f585c24c085f340b4722b3d0b5e701
)
FetchContent_Declare(
    endstone SYSTEM
    URL https://codeload.github.com/EndstoneMC/endstone/tar.gz/b4aaa87d2c5305e7d340168f824ac2e2ea722e44
    URL_HASH SHA256=3407612ecf76fd9f50699847e63b2fc546b05ca17b87638e18a163cd69bef13e
)
FetchContent_Declare(
    sqlite
    URL https://sqlite.org/2026/sqlite-amalgamation-3540100.zip
    URL_HASH SHA256=0a9c8e34352dad46006aa82836d5383bff9dc6bc9ce5a60553c05aa30e6ad1f9
)
FetchContent_Declare(
    nlohmann_json SYSTEM EXCLUDE_FROM_ALL
    URL https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz
    URL_HASH SHA256=42f6e95cad6ec532fd372391373363b62a14af6d771056dbfc86160e6dfff7aa
)
FetchContent_MakeAvailable(endstone sqlite nlohmann_json)

add_library(enderskull_sqlite STATIC "${sqlite_SOURCE_DIR}/sqlite3.c")
target_include_directories(enderskull_sqlite SYSTEM PUBLIC "${sqlite_SOURCE_DIR}")
target_compile_definitions(enderskull_sqlite PRIVATE SQLITE_THREADSAFE=0 SQLITE_OMIT_LOAD_EXTENSION=1 SQLITE_DQS=0)

set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS pack/head-mask.json)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/pack/head-mask.json" HEAD_MASK_CONFIG)
string(JSON HEAD_MASK_ID GET "${HEAD_MASK_CONFIG}" id)
string(JSON HEAD_MASK_VERSION GET "${HEAD_MASK_CONFIG}" version)
string(JSON HEAD_MASK_MARKER GET "${HEAD_MASK_CONFIG}" marker)
string(JSON PLACED_HEAD_MARKER GET "${HEAD_MASK_CONFIG}" placed_marker)
configure_file(pack/head_mask_config.h.in generated/head_mask_config.h @ONLY)

add_library(enderskull_core STATIC
    src/appearance.cpp
    src/bedrock_lookup.cpp
    src/bedrock_model.cpp
    src/frame_wire.cpp
    src/head.cpp
    src/java_skin.cpp
    src/packets.cpp
    src/remote_io.cpp
    src/stand_motion.cpp
    src/stand_probe.cpp
    src/store.cpp
)
target_include_directories(enderskull_core PUBLIC src "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_link_libraries(enderskull_core PRIVATE enderskull_sqlite nlohmann_json::nlohmann_json)
if(WIN32)
    target_sources(enderskull_core PRIVATE src/remote_io_windows.cpp)
    target_compile_definitions(enderskull_core PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
                               PUBLIC _ITERATOR_DEBUG_LEVEL=0)
    target_link_libraries(enderskull_core PRIVATE bcrypt ole32 windowscodecs winhttp)
else()
    target_sources(enderskull_core PRIVATE src/remote_io_linux.cpp)
    # Match Endstone's C++ ABI in both the plugin and its static core/test dependencies.
    # libc++ 18 still gates std::jthread and std::stop_token behind its experimental flag.
    target_compile_options(enderskull_core PUBLIC -stdlib=libc++ -fexperimental-library)
    target_link_options(enderskull_core INTERFACE -stdlib=libc++ -fexperimental-library)
    target_link_libraries(enderskull_core PRIVATE CURL::libcurl OpenSSL::Crypto PNG::PNG Threads::Threads)
endif()

function(enderskull_warnings target)
    if(WIN32)
        target_compile_options(${target} PRIVATE /W4 /utf-8)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endfunction()

endstone_add_plugin(enderskull src/plugin.cpp src/frame_display.cpp src/stand_display.cpp)
target_link_libraries(enderskull PRIVATE enderskull_core)
enderskull_warnings(enderskull_core)
enderskull_warnings(enderskull)
if(WIN32)
    option(ENDERSKULL_WINDOWS_PCH "Share Endstone's headers across the plugin's Clang-CL compilation units" ON)
    if(ENDERSKULL_WINDOWS_PCH)
        target_precompile_headers(enderskull PRIVATE <endstone/endstone.hpp>)
    endif()
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(enderskull_tests tests/main.cpp)
    target_link_libraries(enderskull_tests PRIVATE enderskull_core enderskull_sqlite nlohmann_json::nlohmann_json)
    enderskull_warnings(enderskull_tests)
    target_compile_definitions(enderskull_tests PRIVATE
        ENDERSKULL_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
    )
    foreach(case messages orientation texture packets store view chunks java java_queue remote_io bedrock_lookup bedrock_model avatar_wire avatar_capture head_mask placed_persona wear equipment)
        add_test(NAME enderskull.${case} COMMAND enderskull_tests ${case})
    endforeach()
    foreach(case frame_pose frame_wire)
        add_executable(enderskull_${case}_tests tests/${case}.cpp)
        target_link_libraries(enderskull_${case}_tests PRIVATE enderskull_core)
        enderskull_warnings(enderskull_${case}_tests)
        add_test(NAME enderskull.${case} COMMAND enderskull_${case}_tests)
    endforeach()
endif()

option(ENDERSKULL_BUILD_LOOK_LAB "Build the isolated Persona head-rotation plugin" OFF)
if(ENDERSKULL_BUILD_LOOK_LAB)
    endstone_add_plugin(enderskull_look_lab tools/look_lab.cpp)
    target_link_libraries(enderskull_look_lab PRIVATE enderskull_core)
    enderskull_warnings(enderskull_look_lab)
endif()

option(ENDERSKULL_BUILD_STAND_LAB "Build the isolated armor-stand calibration plugin" OFF)
if(BUILD_TESTING)
    add_executable(enderskull_stand_tests tests/stand_probe.cpp)
    target_link_libraries(enderskull_stand_tests PRIVATE enderskull_core)
    enderskull_warnings(enderskull_stand_tests)
    add_test(NAME enderskull.stand_wire COMMAND enderskull_stand_tests wire)
    add_test(NAME enderskull.stand_lifecycle COMMAND enderskull_stand_tests lifecycle)
    add_test(NAME enderskull.stand_overlay COMMAND enderskull_stand_tests overlay)
    add_test(NAME enderskull.stand_motion_reference COMMAND enderskull_stand_tests motion)
    add_test(NAME enderskull.stand_calibration COMMAND enderskull_stand_tests fit)
    add_test(NAME enderskull.stand_2225_golden COMMAND enderskull_stand_tests golden
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
endif()
if(ENDERSKULL_BUILD_STAND_LAB)
    endstone_add_plugin(enderskull_stand_lab tools/stand_lab.cpp)
    target_link_libraries(enderskull_stand_lab PRIVATE enderskull_core)
    enderskull_warnings(enderskull_stand_lab)
endif()
