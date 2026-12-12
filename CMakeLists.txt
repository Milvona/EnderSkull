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

option(ENDERSKULL_BUILD_PLUGIN "Build the Endstone plugin" ON)
option(ENDERSKULL_BUILD_LOOK_LAB "Build the isolated Persona head-rotation plugin" OFF)
option(ENDERSKULL_BUILD_STAND_LAB "Build the isolated armor-stand calibration plugin" OFF)
option(ENDERSKULL_BUILD_BENCHMARKS "Build SDK-independent Release microbenchmarks" OFF)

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
if(ENDERSKULL_BUILD_PLUGIN OR ENDERSKULL_BUILD_LOOK_LAB OR ENDERSKULL_BUILD_STAND_LAB)
    FetchContent_MakeAvailable(endstone)
endif()
FetchContent_MakeAvailable(sqlite nlohmann_json)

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
    src/appearance/Appearance.cpp
    src/appearance/BedrockModel.cpp
    src/commands/LookupBatch.cpp
    src/display/AnimatedSkins.cpp
    src/display/StandMotion.cpp
    src/display/StandView.cpp
    src/lookup/BedrockLookup.cpp
    src/lookup/JavaSkin.cpp
    src/platform/Crypto.cpp
    src/platform/RemoteIo.cpp
    src/protocol/FrameWire.cpp
    src/protocol/Packets.cpp
    src/protocol/StandTrace.cpp
    src/storage/Store.cpp
    src/world/Head.cpp
)
target_include_directories(enderskull_core PUBLIC src "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_link_libraries(enderskull_core PRIVATE enderskull_sqlite nlohmann_json::nlohmann_json)
if(WIN32)
    target_sources(enderskull_core PRIVATE src/platform/RemoteIoWindows.cpp)
    target_compile_definitions(enderskull_core PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
                               PUBLIC _ITERATOR_DEBUG_LEVEL=0)
    target_link_libraries(enderskull_core PRIVATE bcrypt ole32 windowscodecs winhttp)
else()
    target_sources(enderskull_core PRIVATE src/platform/RemoteIoLinux.cpp)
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

enderskull_warnings(enderskull_core)
if(ENDERSKULL_BUILD_PLUGIN)
    endstone_add_plugin(enderskull
        src/server/Avatar.cpp
        src/server/Commands.cpp
        src/server/FrameDisplay.cpp
        src/server/PlacedDisplay.cpp
        src/server/Plugin.cpp
        src/server/SceneBlocks.cpp
        src/server/ServerAccess.cpp
        src/server/StandDisplay.cpp
        src/server/WearAudience.cpp
        src/server/WearDisplay.cpp
    )
    target_link_libraries(enderskull PRIVATE enderskull_core)
    enderskull_warnings(enderskull)
    if(WIN32)
        option(ENDERSKULL_WINDOWS_PCH "Share Endstone's headers across the plugin's Clang-CL compilation units" ON)
        if(ENDERSKULL_WINDOWS_PCH)
            target_precompile_headers(enderskull PRIVATE <endstone/endstone.hpp>)
        endif()
    endif()
endif()

function(enderskull_core_executable target source)
    add_executable(${target} ${source})
    target_link_libraries(${target} PRIVATE enderskull_core)
    enderskull_warnings(${target})
endfunction()

include(CTest)
if(BUILD_TESTING)
    enderskull_core_executable(enderskull_tests tests/Tests.cpp)
    target_link_libraries(enderskull_tests PRIVATE enderskull_sqlite nlohmann_json::nlohmann_json)
    target_compile_definitions(enderskull_tests PRIVATE
        ENDERSKULL_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
    )
    foreach(case messages orientation texture packets store view chunks java java_queue remote_io bedrock_lookup bedrock_model avatar_wire avatar_capture head_mask placed_persona wear equipment)
        add_test(NAME enderskull.${case} COMMAND enderskull_tests ${case})
    endforeach()

    enderskull_core_executable(enderskull_frame_pose_tests tests/FramePoseTests.cpp)
    enderskull_core_executable(enderskull_frame_wire_tests tests/FrameWireTests.cpp)
    add_test(NAME enderskull.frame_pose COMMAND enderskull_frame_pose_tests)
    add_test(NAME enderskull.frame_wire COMMAND enderskull_frame_wire_tests)

    enderskull_core_executable(enderskull_stand_tests tests/StandTests.cpp)
    add_test(NAME enderskull.stand_wire COMMAND enderskull_stand_tests wire)
    add_test(NAME enderskull.stand_lifecycle COMMAND enderskull_stand_tests lifecycle)
    add_test(NAME enderskull.stand_overlay COMMAND enderskull_stand_tests overlay)
    add_test(NAME enderskull.stand_schedule COMMAND enderskull_stand_tests schedule)
    add_test(NAME enderskull.stand_motion_reference COMMAND enderskull_stand_tests motion)
    add_test(NAME enderskull.stand_calibration COMMAND enderskull_stand_tests fit)
    add_test(NAME enderskull.stand_2225_golden COMMAND enderskull_stand_tests golden
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")

    enderskull_core_executable(enderskull_refresh_tests tests/RefreshTests.cpp)
    foreach(case frame_selection lookup_batch spawn_batch spawn_rollback)
        add_test(NAME enderskull.${case} COMMAND enderskull_refresh_tests ${case})
    endforeach()

    enderskull_core_executable(enderskull_world_tests tests/WorldTests.cpp)
    foreach(case block_round head_batch animated_cache cleanup)
        add_test(NAME enderskull.${case} COMMAND enderskull_world_tests ${case})
    endforeach()
endif()

if(ENDERSKULL_BUILD_BENCHMARKS)
    if(NOT CMAKE_BUILD_TYPE STREQUAL "Release")
        message(FATAL_ERROR "Run EnderSkull microbenchmarks in Release.")
    endif()
    enderskull_core_executable(enderskull_bench tests/Benchmarks.cpp)
endif()

if(ENDERSKULL_BUILD_LOOK_LAB)
    endstone_add_plugin(enderskull_look_lab tools/LookLab.cpp)
    target_link_libraries(enderskull_look_lab PRIVATE enderskull_core)
    enderskull_warnings(enderskull_look_lab)
endif()
if(ENDERSKULL_BUILD_STAND_LAB)
    endstone_add_plugin(enderskull_stand_lab tools/StandLab.cpp)
    target_link_libraries(enderskull_stand_lab PRIVATE enderskull_core)
    enderskull_warnings(enderskull_stand_lab)
endif()
