cmake_minimum_required(VERSION 3.22)
project(PeriRing VERSION 2.0.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)

option(PR_USE_MOCK_CORE "Build PeriRing UI against mock_core.cpp before backend integration" OFF)
option(PR_BUILD_TESTS "Build periring_tests unit test suite" ON)

# Common Windows compile definitions
add_compile_definitions(
    UNICODE
    _UNICODE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    WINVER=0x0A00
    _WIN32_WINNT=0x0A00
)

if(MSVC)
    add_compile_options(/W4 /utf-8 /EHsc /permissive-)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
else()
    add_compile_options(-Wall -Wextra -Wno-unused-parameter -finput-charset=UTF-8 -fexec-charset=UTF-8)
    if(CMAKE_BUILD_TYPE STREQUAL "Release" OR CMAKE_BUILD_TYPE STREQUAL "MinSizeRel")
        add_compile_options(-Os -ffunction-sections -fdata-sections)
    endif()
endif()

# Helper to apply zero-external-DLL static linking on MinGW
function(pr_apply_static_link target_name)
    if(MINGW)
        target_link_options(${target_name} PRIVATE
            -static
            -static-libgcc
            -static-libstdc++
            -Wl,--gc-sections
            $<$<OR:$<CONFIG:Release>,$<CONFIG:MinSizeRel>>:-s>
        )
    elseif(MSVC)
        target_link_options(${target_name} PRIVATE
            $<$<OR:$<CONFIG:Release>,$<CONFIG:MinSizeRel>>:/OPT:REF /OPT:ICF>
        )
    endif()
endfunction()

# ---------------------------------------------------------------------------
# Backend library: periring_core
# ---------------------------------------------------------------------------
if(PR_USE_MOCK_CORE)
    set(PR_CORE_SOURCES
        src/core/mock_core.cpp
    )
else()
    file(GLOB_RECURSE PR_CORE_SOURCES CONFIGURE_DEPENDS
        src/core/*.c
        src/core/*.cpp
        src/protocols/*.c
        src/protocols/*.cpp
        src/storage/*.c
        src/storage/*.cpp
    )
    list(FILTER PR_CORE_SOURCES EXCLUDE REGEX ".*/mock_core\\.cpp$")
endif()

add_library(periring_core STATIC ${PR_CORE_SOURCES})
target_include_directories(periring_core
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_link_libraries(periring_core PUBLIC
    kernel32
    user32
    advapi32
    shell32
    ole32
    hid
    setupapi
    cfgmgr32
    bthprops
    bluetoothapis
    $<$<BOOL:${MSVC}>:xinput>
    $<$<NOT:$<BOOL:${MSVC}>>:xinput1_4>
    winhttp
    bcrypt
)

# ---------------------------------------------------------------------------
# Frontend executable: PeriRing.exe
# ---------------------------------------------------------------------------
file(GLOB_RECURSE PR_UI_SOURCES CONFIGURE_DEPENDS
    src/ui/*.cpp
    src/i18n/*.cpp
)

add_executable(PeriRing WIN32
    src/main.cpp
    ${PR_UI_SOURCES}
    resources/periring.rc
    $<$<BOOL:${MSVC}>:resources/app.manifest>
)

target_include_directories(PeriRing PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_link_libraries(PeriRing PRIVATE
    periring_core
    d2d1
    dwrite
    dwmapi
    gdi32
    windowscodecs
    wtsapi32
    comctl32
    uxtheme
    shlwapi
    uuid
)

pr_apply_static_link(PeriRing)
if(MINGW)
    target_link_options(PeriRing PRIVATE -municode)
endif()

# ---------------------------------------------------------------------------
# Backend unit test runner: periring_tests.exe
# ---------------------------------------------------------------------------
if(PR_BUILD_TESTS AND NOT PR_USE_MOCK_CORE)
    file(GLOB_RECURSE PR_TEST_SOURCES CONFIGURE_DEPENDS
        tests/*.c
        tests/*.cpp
    )
    if(PR_TEST_SOURCES)
        enable_testing()
        add_executable(periring_tests
            ${PR_TEST_SOURCES}
            src/ui/ipc_server.cpp
            src/i18n/i18n.cpp
        )
        target_include_directories(periring_tests PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/include
            ${CMAKE_CURRENT_SOURCE_DIR}/src
        )
        target_link_libraries(periring_tests PRIVATE periring_core)
        pr_apply_static_link(periring_tests)
        add_test(NAME periring_core_tests COMMAND periring_tests)
    endif()
endif()
