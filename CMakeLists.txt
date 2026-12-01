cmake_minimum_required(VERSION 3.29)
project(EnderSkull VERSION 0.9.0 LANGUAGES C CXX)

if(NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8 OR CMAKE_SYSTEM_PROCESSOR MATCHES "[Aa][Rr][Mm]")
    message(FATAL_ERROR "This EnderSkull build targets Windows x64.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_LINKER_TYPE LLD)
set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreadedDLL)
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
target_compile_definitions(enderskull_core PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(enderskull_core PRIVATE
    enderskull_sqlite nlohmann_json::nlohmann_json bcrypt crypt32 ole32 windowscodecs winhttp
)

endstone_add_plugin(enderskull src/plugin.cpp src/frame_display.cpp src/stand_display.cpp)
target_link_libraries(enderskull PRIVATE enderskull_core)

foreach(target enderskull_core enderskull)
    target_compile_options(${target} PRIVATE /W4 /utf-8)
    target_compile_definitions(${target} PRIVATE _ITERATOR_DEBUG_LEVEL=0)
endforeach()

include(CTest)
if(BUILD_TESTING)
    add_executable(enderskull_tests tests/main.cpp)
    target_link_libraries(enderskull_tests PRIVATE enderskull_core enderskull_sqlite nlohmann_json::nlohmann_json)
    target_compile_options(enderskull_tests PRIVATE /W4 /utf-8)
    target_compile_definitions(enderskull_tests PRIVATE
        _ITERATOR_DEBUG_LEVEL=0 ENDERSKULL_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
    )
    foreach(case messages orientation texture packets store view chunks java java_queue bedrock_lookup bedrock_model avatar_wire avatar_capture head_mask placed_persona wear equipment)
        add_test(NAME enderskull.${case} COMMAND enderskull_tests ${case})
    endforeach()
    foreach(case frame_pose frame_wire)
        add_executable(enderskull_${case}_tests tests/${case}.cpp)
        target_link_libraries(enderskull_${case}_tests PRIVATE enderskull_core)
        target_compile_options(enderskull_${case}_tests PRIVATE /W4 /utf-8)
        target_compile_definitions(enderskull_${case}_tests PRIVATE _ITERATOR_DEBUG_LEVEL=0)
        add_test(NAME enderskull.${case} COMMAND enderskull_${case}_tests)
    endforeach()
endif()

option(ENDERSKULL_BUILD_LOOK_LAB "Build the isolated Persona head-rotation plugin" OFF)
if(ENDERSKULL_BUILD_LOOK_LAB)
    endstone_add_plugin(enderskull_look_lab tools/look_lab.cpp)
    target_link_libraries(enderskull_look_lab PRIVATE enderskull_core)
    target_compile_definitions(enderskull_look_lab PRIVATE _ITERATOR_DEBUG_LEVEL=0)
    target_compile_options(enderskull_look_lab PRIVATE /W4 /utf-8)
endif()

option(ENDERSKULL_BUILD_STAND_LAB "Build the isolated armor-stand calibration plugin" OFF)
if(BUILD_TESTING)
    add_executable(enderskull_stand_tests tests/stand_probe.cpp)
    target_link_libraries(enderskull_stand_tests PRIVATE enderskull_core)
    target_compile_definitions(enderskull_stand_tests PRIVATE _ITERATOR_DEBUG_LEVEL=0)
    target_compile_options(enderskull_stand_tests PRIVATE /W4 /utf-8)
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
    target_compile_definitions(enderskull_stand_lab PRIVATE _ITERATOR_DEBUG_LEVEL=0)
    target_compile_options(enderskull_stand_lab PRIVATE /W4 /utf-8)
endif()
