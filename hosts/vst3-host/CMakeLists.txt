# soundor-vst3-host: the native executable of @soundor/vst3-host.
#
#   cmake --workflow --preset dev        Debug, tests, -Werror      → build/dev
#   cmake --workflow --preset release    the shipped configuration  → build/release
#
# The version comes from package.json and the protocol from protocol.json,
# so the executable and the Node client agree on both. Nothing here depends
# on JUCE, the Soundor engine or any other workspace package.
cmake_minimum_required(VERSION 3.25)

file(READ "${CMAKE_CURRENT_SOURCE_DIR}/package.json" soundor_package)
string(JSON SOUNDOR_VST3_HOST_VERSION GET "${soundor_package}" version)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/protocol.json" soundor_protocol)
string(JSON SOUNDOR_VST3_HOST_PROTOCOL GET "${soundor_protocol}" version)
string(JSON SOUNDOR_VST3_HOST_MAX_HEADER GET "${soundor_protocol}" maxHeaderBytes)
string(JSON SOUNDOR_VST3_HOST_MAX_PAYLOAD GET "${soundor_protocol}" defaultMaxPayloadBytes)
string(REGEX MATCH "^[0-9]+\\.[0-9]+\\.[0-9]+" soundor_numeric_version "${SOUNDOR_VST3_HOST_VERSION}")

# The oldest macOS the host runs on, in any build. CMake wants it before project().
if(APPLE AND NOT DEFINED CMAKE_OSX_DEPLOYMENT_TARGET AND NOT DEFINED ENV{MACOSX_DEPLOYMENT_TARGET})
  set(CMAKE_OSX_DEPLOYMENT_TARGET 12.0 CACHE STRING "The oldest macOS the host runs on")
endif()

project(SoundorVst3Host VERSION ${soundor_numeric_version} LANGUAGES C CXX)
if(APPLE)
  enable_language(OBJCXX)
endif()

option(SOUNDOR_VST3_HOST_BUILD_TESTS "Build the self-test and the fixture plugins" OFF)
option(SOUNDOR_VST3_HOST_WARNINGS_AS_ERRORS "Treat warnings in the host's own sources as errors" OFF)
option(SOUNDOR_VST3_HOST_SANITIZERS "Build with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
option(SOUNDOR_VST3_HOST_CLANG_TIDY "Check the host's own sources with clang-tidy" OFF)
option(SOUNDOR_VST3_HOST_ASIO "Enable opt-in Windows ASIO live-play mode (PortAudio + Steinberg ASIO SDK)" OFF)
option(SOUNDOR_STANDALONE_DEBUG "Package the Windows file player with the development host interface" OFF)

option(SOUNDOR_NATIVE_PLAYER "Build the CoreAudio or ALSA standalone player" OFF)
if(SOUNDOR_NATIVE_PLAYER AND NOT (APPLE OR CMAKE_SYSTEM_NAME STREQUAL "Linux"))
  message(FATAL_ERROR "The native player requires macOS or Linux.")
endif()

if(SOUNDOR_VST3_HOST_ASIO AND NOT WIN32)
  message(FATAL_ERROR "SOUNDOR_VST3_HOST_ASIO is only supported on Windows.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_OBJCXX_STANDARD 20)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)
set(CMAKE_OBJCXX_VISIBILITY_PRESET hidden)
set(CMAKE_VISIBILITY_INLINES_HIDDEN ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
# A self-contained executable: no Visual C++ redistributable needed.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

find_package(Threads REQUIRED)
include(cmake/Vst3HostDependencies.cmake)

if(SOUNDOR_VST3_HOST_SANITIZERS AND NOT MSVC)
  add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined)
  add_link_options(-fsanitize=address,undefined)
endif()

# ── The SDK's hosting helpers ───────────────────────────────────────────────

set(sdk "${SOUNDOR_VST3_SDK_DIR}")
add_library(soundor_vst3_sdk_hosting STATIC
  "${sdk}/pluginterfaces/base/conststringtable.cpp"
  "${sdk}/pluginterfaces/base/coreiids.cpp"
  "${sdk}/pluginterfaces/base/funknown.cpp"
  "${sdk}/pluginterfaces/base/ustring.cpp"
  "${sdk}/public.sdk/source/common/commoniids.cpp"
  "${sdk}/public.sdk/source/common/commonstringconvert.cpp"
  "${sdk}/public.sdk/source/common/memorystream.cpp"
  "${sdk}/public.sdk/source/vst/hosting/connectionproxy.cpp"
  "${sdk}/public.sdk/source/vst/hosting/eventlist.cpp"
  "${sdk}/public.sdk/source/vst/hosting/hostclasses.cpp"
  "${sdk}/public.sdk/source/vst/hosting/module.cpp"
  "${sdk}/public.sdk/source/vst/hosting/parameterchanges.cpp"
  "${sdk}/public.sdk/source/vst/hosting/pluginterfacesupport.cpp"
  "${sdk}/public.sdk/source/vst/utility/stringconvert.cpp"
  "${sdk}/public.sdk/source/vst/vstinitiids.cpp")
if(WIN32)
  target_sources(soundor_vst3_sdk_hosting PRIVATE
    "${sdk}/public.sdk/source/vst/hosting/module_win32.cpp"
    "${sdk}/public.sdk/source/common/threadchecker_win32.cpp")
  target_link_libraries(soundor_vst3_sdk_hosting PUBLIC ole32 shell32)
  # Written for C++17, where u8string() returns std::string.
  set_source_files_properties("${sdk}/public.sdk/source/vst/hosting/module_win32.cpp"
    PROPERTIES COMPILE_OPTIONS "$<$<CXX_COMPILER_ID:MSVC>:/Zc:char8_t->")
  target_compile_definitions(soundor_vst3_sdk_hosting PUBLIC UNICODE _UNICODE NOMINMAX)
elseif(APPLE)
  target_sources(soundor_vst3_sdk_hosting PRIVATE
    "${sdk}/public.sdk/source/vst/hosting/module_mac.mm"
    "${sdk}/public.sdk/source/common/threadchecker_mac.mm")
  target_link_libraries(soundor_vst3_sdk_hosting PUBLIC "-framework CoreFoundation" "-framework Foundation")
  # The SDK's Objective-C++ needs ARC; the host's own (EditorWindowMac.mm,
  # EventLoopMac.mm) manages references itself.
  set_source_files_properties("${sdk}/public.sdk/source/vst/hosting/module_mac.mm"
    PROPERTIES COMPILE_OPTIONS -fobjc-arc)
else()
  target_sources(soundor_vst3_sdk_hosting PRIVATE
    "${sdk}/public.sdk/source/vst/hosting/module_linux.cpp"
    "${sdk}/public.sdk/source/common/threadchecker_linux.cpp")
  target_link_libraries(soundor_vst3_sdk_hosting PUBLIC ${CMAKE_DL_LIBS})
endif()
target_include_directories(soundor_vst3_sdk_hosting SYSTEM PUBLIC "${sdk}")
target_compile_definitions(soundor_vst3_sdk_hosting PUBLIC $<IF:$<CONFIG:Debug>,DEVELOPMENT=1,RELEASE=1>)
target_link_libraries(soundor_vst3_sdk_hosting PUBLIC Threads::Threads)
# Upstream code: its warnings are not ours to fix.
if(MSVC)
  target_compile_options(soundor_vst3_sdk_hosting PRIVATE /W0)
else()
  target_compile_options(soundor_vst3_sdk_hosting PRIVATE -w)
endif()

# ── Warnings for the host's own sources ─────────────────────────────────────

function(soundor_vst3_host_warnings target)
  if(MSVC)
    # Warnings are errors with Clang and GCC (the dev, release and tidy
    # presets); MSVC's /W4 reports, but does not fail, the build.
    target_compile_options(${target} PRIVATE /W4 /permissive- /utf-8)
  else()
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wno-unused-parameter)
    if(SOUNDOR_VST3_HOST_WARNINGS_AS_ERRORS)
      target_compile_options(${target} PRIVATE -Werror)
    endif()
  endif()
  if(SOUNDOR_VST3_HOST_CLANG_TIDY)
    find_program(SOUNDOR_CLANG_TIDY_EXE NAMES clang-tidy-18 clang-tidy REQUIRED)
    set_target_properties(${target} PROPERTIES
      CXX_CLANG_TIDY "${SOUNDOR_CLANG_TIDY_EXE};--warnings-as-errors=*")
  endif()
endfunction()

# Every configuration's outputs in one place (Visual Studio adds a
# per-configuration directory otherwise).
function(soundor_vst3_host_output target kind directory)
  set_target_properties(${target} PROPERTIES ${kind}_OUTPUT_DIRECTORY "${directory}")
  foreach(config IN ITEMS Debug Release RelWithDebInfo MinSizeRel)
    string(TOUPPER ${config} upper)
    set_target_properties(${target} PROPERTIES ${kind}_OUTPUT_DIRECTORY_${upper} "${directory}")
  endforeach()
endfunction()

# ── The executable ──────────────────────────────────────────────────────────

configure_file(native/src/Version.h.in "${CMAKE_BINARY_DIR}/generated/Version.h" @ONLY)

set(soundor_interface_sources
  native/src/HostInterface.cpp
  native/src/HostWindow.cpp
  native/src/LiveAudio.cpp
  native/src/Settings.cpp
  "${SOUNDOR_VST3_HOST_FONTS_SOURCE}")
if(APPLE)
  list(APPEND soundor_interface_sources native/src/MacHostPointer.mm)
endif()
add_executable(soundor-vst3-host
  ${soundor_interface_sources}
  native/src/Bundle.cpp
  native/src/HostContext.cpp
  native/src/Ipc.cpp
  native/src/Json.cpp
  native/src/MidiInput.cpp
  native/src/Main.cpp
  native/src/Plugin.cpp
  native/src/Session.cpp)
if(WIN32)
  target_sources(soundor-vst3-host PRIVATE native/src/EventLoopWindows.cpp native/src/EditorWindowWindows.cpp
                                           native/src/EditorAreaWindows.cpp)
  target_link_libraries(soundor-vst3-host PRIVATE user32 gdi32)
  if(SOUNDOR_VST3_HOST_ASIO)
    set(asio_sources native/src/AsioCore.cpp native/src/AsioRuntime.cpp native/src/LiveProcess.cpp
                     native/src/AudioSettings.cpp native/src/SessionStorage.cpp native/src/AsioToolbar.cpp
                     native/src/AsioSettingsDialog.cpp native/src/AsioSettings.rc)
    target_sources(soundor-vst3-host PRIVATE ${asio_sources})
    target_compile_definitions(soundor-vst3-host PRIVATE SOUNDOR_VST3_HOST_HAS_ASIO=1)
    target_link_libraries(soundor-vst3-host PRIVATE portaudio ASIO::host comctl32)
  endif()

  if(SOUNDOR_VST3_HOST_ASIO OR SOUNDOR_STANDALONE_DEBUG)
    # Both players resolve a sibling bundle without the Node protocol client.
    add_executable(soundor-standalone WIN32 EXCLUDE_FROM_ALL
      native/src/StandaloneWindows.cpp native/src/StandaloneWindows.manifest
      native/src/Bundle.cpp native/src/HostContext.cpp
      native/src/Plugin.cpp native/src/Ipc.cpp native/src/Json.cpp
      native/src/EventLoopWindows.cpp)
    target_include_directories(soundor-standalone PRIVATE native/src "${CMAKE_BINARY_DIR}/generated")
    target_link_libraries(soundor-standalone PRIVATE soundor_vst3_sdk_hosting user32 gdi32)
    if(SOUNDOR_STANDALONE_DEBUG)
      target_compile_definitions(soundor-standalone PRIVATE SOUNDOR_STANDALONE_DEBUG=1)
      target_sources(soundor-standalone PRIVATE native/src/FilePlayer.cpp native/src/EditorAreaWindows.cpp
        ${soundor_interface_sources})
      target_link_libraries(soundor-standalone PRIVATE soundor_imgui soundor_miniaudio SDL3::SDL3-static)
    else()
      target_sources(soundor-standalone PRIVATE native/src/EditorWindowWindows.cpp ${asio_sources})
      target_link_libraries(soundor-standalone PRIVATE portaudio ASIO::host comctl32)
      option(SOUNDOR_STANDALONE_TOOLBAR "Show the standalone toolbar by default" ON)
      set(SOUNDOR_STANDALONE_FRAMES 128 CACHE STRING "First-run ASIO buffer size")
      target_compile_definitions(soundor-standalone PRIVATE
        SOUNDOR_STANDALONE_TOOLBAR=$<BOOL:${SOUNDOR_STANDALONE_TOOLBAR}>
        SOUNDOR_STANDALONE_FRAMES=${SOUNDOR_STANDALONE_FRAMES})
    endif()
    soundor_vst3_host_warnings(soundor-standalone)
    soundor_vst3_host_output(soundor-standalone RUNTIME "${CMAKE_BINARY_DIR}/bin")
    set(SOUNDOR_STANDALONE_ICON "" CACHE FILEPATH "Optional Windows application icon (.ico)")
    if(SOUNDOR_STANDALONE_ICON)
      configure_file("${SOUNDOR_STANDALONE_ICON}" "${CMAKE_BINARY_DIR}/generated/application.ico" COPYONLY)
      set_source_files_properties(native/src/StandaloneIcon.rc PROPERTIES
        OBJECT_DEPENDS "${CMAKE_BINARY_DIR}/generated/application.ico")
      target_sources(soundor-standalone PRIVATE native/src/StandaloneIcon.rc)
      target_compile_definitions(soundor-standalone PRIVATE SOUNDOR_STANDALONE_ICON=1)
    endif()
    if(NOT SOUNDOR_STANDALONE_DEBUG)
      configure_file("${SOUNDOR_PORTAUDIO_DIR}/LICENSE.txt" "standalone-licenses/PortAudio.txt" COPYONLY)
      configure_file("${SOUNDOR_ASIO_ROOT}/LICENSE.txt" "standalone-licenses/ASIO.txt" COPYONLY)
      configure_file("${SOUNDOR_ASIO_ROOT}/common/LICENSE.txt" "standalone-licenses/ASIO-common.txt" COPYONLY)
      configure_file("${sdk}/pluginterfaces/LICENSE.txt" "standalone-licenses/VST3.txt" COPYONLY)
    endif()
  endif()
elseif(APPLE)
  target_sources(soundor-vst3-host PRIVATE native/src/EventLoopMac.mm native/src/EditorWindowMac.mm
                                           native/src/EditorAreaMac.mm)
  target_link_libraries(soundor-vst3-host PRIVATE "-framework Cocoa")
else()
  find_package(ALSA REQUIRED)
  target_link_libraries(soundor-vst3-host PRIVATE ALSA::ALSA)
  # Xlib's headers only: the library is loaded in UI mode (X11Library.cpp).
  find_path(SOUNDOR_X11_INCLUDE_DIR X11/Xlib.h REQUIRED)
  target_include_directories(soundor-vst3-host SYSTEM PRIVATE "${SOUNDOR_X11_INCLUDE_DIR}")
  target_sources(soundor-vst3-host PRIVATE native/src/EventLoopLinux.cpp native/src/EditorAreaX11.cpp
                                           native/src/X11Library.cpp)
  # The C++ runtime inside the executable, in every build: it runs on
  # distributions with an older libstdc++ than the build machine's. A failed
  # check is not kept, so installing the library is enough.
  include(CheckCXXSourceCompiles)
  set(CMAKE_REQUIRED_LINK_OPTIONS -static-libstdc++ -static-libgcc)
  check_cxx_source_compiles("#include <string>
int main(int argc, char** argv) { return static_cast<int>(std::string(argv[0]).size()) + argc; }" SOUNDOR_VST3_HOST_STATIC_CXX_RUNTIME)
  unset(CMAKE_REQUIRED_LINK_OPTIONS)
  if(NOT SOUNDOR_VST3_HOST_STATIC_CXX_RUNTIME)
    unset(SOUNDOR_VST3_HOST_STATIC_CXX_RUNTIME CACHE)
    message(FATAL_ERROR "Linux builds link the C++ runtime statically, and libstdc++.a wasn't found.\n"
                        "Fedora, RHEL: sudo dnf install libstdc++-static\n"
                        "Elsewhere: the package with your compiler's static C++ library.")
  endif()
  target_link_options(soundor-vst3-host PRIVATE -static-libstdc++ -static-libgcc)
endif()
target_include_directories(soundor-vst3-host PRIVATE native/src "${CMAKE_BINARY_DIR}/generated")
target_link_libraries(soundor-vst3-host PRIVATE soundor_vst3_sdk_hosting soundor_imgui soundor_miniaudio SDL3::SDL3-static)
# A large generated array: nothing to lint.
set_source_files_properties("${SOUNDOR_VST3_HOST_FONTS_SOURCE}" PROPERTIES SKIP_LINTING ON)
soundor_vst3_host_warnings(soundor-vst3-host)
soundor_vst3_host_output(soundor-vst3-host RUNTIME "${CMAKE_BINARY_DIR}/bin")

if(SOUNDOR_NATIVE_PLAYER)
  add_executable(soundor-standalone
    native/src/NativePlayer.cpp native/src/NativeAudio.cpp native/src/LiveProcess.cpp
    native/src/AudioSettings.cpp native/src/SessionStorage.cpp
    native/src/Plugin.cpp native/src/Bundle.cpp native/src/HostContext.cpp native/src/Ipc.cpp native/src/Json.cpp
    ${soundor_interface_sources})
  target_include_directories(soundor-standalone PRIVATE native/src "${CMAKE_BINARY_DIR}/generated")
  target_link_libraries(soundor-standalone PRIVATE soundor_vst3_sdk_hosting soundor_imgui
    soundor_miniaudio SDL3::SDL3-static)
  set(SOUNDOR_STANDALONE_FRAMES 128 CACHE STRING "First-run buffer size")
  option(SOUNDOR_STANDALONE_TOOLBAR "Show the monitor strip" ON)
  target_compile_definitions(soundor-standalone PRIVATE SOUNDOR_STANDALONE_FRAMES=${SOUNDOR_STANDALONE_FRAMES}
    SOUNDOR_STANDALONE_TOOLBAR=$<BOOL:${SOUNDOR_STANDALONE_TOOLBAR}>)
  if(APPLE)
    target_sources(soundor-standalone PRIVATE native/src/EventLoopMac.mm native/src/EditorAreaMac.mm
      native/src/EditorWindowMac.mm native/src/MicrophoneMac.mm)
    target_link_libraries(soundor-standalone PRIVATE portaudio "-framework Cocoa" "-framework AVFoundation")
  else()
    target_include_directories(soundor-standalone SYSTEM PRIVATE "${SOUNDOR_X11_INCLUDE_DIR}")
    target_sources(soundor-standalone PRIVATE native/src/AlsaStream.cpp native/src/EventLoopLinux.cpp native/src/EditorAreaX11.cpp native/src/X11Library.cpp)
    target_link_libraries(soundor-standalone PRIVATE ALSA::ALSA Threads::Threads)
    target_link_options(soundor-standalone PRIVATE -static-libstdc++ -static-libgcc)
  endif()
  soundor_vst3_host_warnings(soundor-standalone)
  soundor_vst3_host_output(soundor-standalone RUNTIME "${CMAKE_BINARY_DIR}/bin")
endif()

if(SOUNDOR_VST3_HOST_BUILD_TESTS)
  enable_testing()
  add_subdirectory(native/tests)
endif()
