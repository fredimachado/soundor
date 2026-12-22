# The self-test (framing, JSON, binary architectures) and the fixture plugins
# the Node integration tests load (tests/native). Built with
# SOUNDOR_VST3_HOST_BUILD_TESTS; never shipped.

add_executable(soundor_vst3_host_selftest
  selftest/SelfTest.cpp
  ../src/Bundle.cpp
  ../src/Ipc.cpp
  ../src/Json.cpp)
target_include_directories(soundor_vst3_host_selftest PRIVATE ../src)
target_link_libraries(soundor_vst3_host_selftest PRIVATE Threads::Threads)
soundor_vst3_host_warnings(soundor_vst3_host_selftest)
add_test(NAME soundor_vst3_host_selftest COMMAND soundor_vst3_host_selftest)

add_executable(soundor_vst3_host_asio_test
  asio/AsioTests.cpp
  ../src/AsioCore.cpp
  ../src/AudioSettings.cpp
  ../src/SessionStorage.cpp
  ../src/Json.cpp)
target_include_directories(soundor_vst3_host_asio_test PRIVATE ../src)
target_link_libraries(soundor_vst3_host_asio_test PRIVATE Threads::Threads)
if(WIN32 AND SOUNDOR_VST3_HOST_ASIO)
  target_sources(soundor_vst3_host_asio_test PRIVATE
    ../src/AsioSettingsDialog.cpp
    ../src/AsioToolbar.cpp ../src/EditorWindowWindows.cpp ../src/EventLoopWindows.cpp)
  target_link_libraries(soundor_vst3_host_asio_test PRIVATE comctl32 user32 gdi32)
  target_compile_definitions(soundor_vst3_host_asio_test PRIVATE
    SOUNDOR_VST3_HOST_HAS_ASIO=1 UNICODE _UNICODE NOMINMAX
    SOUNDOR_PATCHED_PA_ASIO_FILE="${SOUNDOR_PATCHED_PA_ASIO_FILE}"
    SOUNDOR_UPSTREAM_PA_ASIO_FILE="${SOUNDOR_UPSTREAM_PA_ASIO_FILE}")
endif()
soundor_vst3_host_warnings(soundor_vst3_host_asio_test)
add_test(NAME soundor_vst3_host_asio_test COMMAND soundor_vst3_host_asio_test)

if(WIN32)
  find_program(SOUNDOR_PWSH pwsh)
  if(SOUNDOR_PWSH)
    add_test(
      NAME soundor_vst3_host_launcher_test
      COMMAND "${SOUNDOR_PWSH}" -NoProfile -File "${CMAKE_CURRENT_SOURCE_DIR}/asio/LauncherTest.ps1"
              -LauncherPath "${CMAKE_SOURCE_DIR}/Play-Asio.ps1")
  endif()
endif()

# ── SoundorHostFixtures.vst3 ─────────────────────────────────────────────────

set(sdk "${SOUNDOR_VST3_SDK_DIR}")
set(SOUNDOR_VST3_HOST_FIXTURES_DIR "${CMAKE_BINARY_DIR}/fixtures" CACHE INTERNAL "")
set(bundle "${SOUNDOR_VST3_HOST_FIXTURES_DIR}/SoundorHostFixtures.vst3")

add_library(soundor_vst3_sdk_plugin STATIC
  "${sdk}/pluginterfaces/base/conststringtable.cpp"
  "${sdk}/pluginterfaces/base/coreiids.cpp"
  "${sdk}/pluginterfaces/base/funknown.cpp"
  "${sdk}/pluginterfaces/base/ustring.cpp"
  "${sdk}/base/source/baseiids.cpp"
  "${sdk}/base/source/fbuffer.cpp"
  "${sdk}/base/source/fdebug.cpp"
  "${sdk}/base/source/fobject.cpp"
  "${sdk}/base/source/fstreamer.cpp"
  "${sdk}/base/source/fstring.cpp"
  "${sdk}/base/source/timer.cpp"
  "${sdk}/base/source/updatehandler.cpp"
  "${sdk}/base/thread/source/fcondition.cpp"
  "${sdk}/base/thread/source/flock.cpp"
  "${sdk}/public.sdk/source/common/commoniids.cpp"
  "${sdk}/public.sdk/source/common/commonstringconvert.cpp"
  "${sdk}/public.sdk/source/common/pluginview.cpp"
  "${sdk}/public.sdk/source/main/pluginfactory.cpp"
  "${sdk}/public.sdk/source/vst/vstaudioeffect.cpp"
  "${sdk}/public.sdk/source/vst/vstbus.cpp"
  "${sdk}/public.sdk/source/vst/vstcomponent.cpp"
  "${sdk}/public.sdk/source/vst/vstcomponentbase.cpp"
  "${sdk}/public.sdk/source/vst/vstinitiids.cpp"
  "${sdk}/public.sdk/source/vst/vstparameters.cpp"
  # Includes vsteditcontroller.cpp.
  "${sdk}/public.sdk/source/vst/vstsinglecomponenteffect.cpp")
target_include_directories(soundor_vst3_sdk_plugin SYSTEM PUBLIC "${sdk}")
target_compile_definitions(soundor_vst3_sdk_plugin PUBLIC $<IF:$<CONFIG:Debug>,DEVELOPMENT=1,RELEASE=1>)
target_link_libraries(soundor_vst3_sdk_plugin PUBLIC Threads::Threads)
if(WIN32)
  target_compile_definitions(soundor_vst3_sdk_plugin PUBLIC UNICODE _UNICODE NOMINMAX)
elseif(APPLE)
  target_link_libraries(soundor_vst3_sdk_plugin PUBLIC "-framework CoreFoundation" "-framework Foundation")
endif()
if(MSVC)
  target_compile_options(soundor_vst3_sdk_plugin PRIVATE /W0)
else()
  target_compile_options(soundor_vst3_sdk_plugin PRIVATE -w)
endif()

add_library(SoundorHostFixtures MODULE fixtures/Fixtures.cpp fixtures/FixtureSynth.cpp)
target_link_libraries(SoundorHostFixtures PRIVATE soundor_vst3_sdk_plugin)
if(WIN32)
  target_sources(SoundorHostFixtures PRIVATE fixtures/FixtureNativeWindows.cpp "${sdk}/public.sdk/source/main/dllmain.cpp")
  target_link_libraries(SoundorHostFixtures PRIVATE user32 gdi32)
  if(CMAKE_SYSTEM_PROCESSOR MATCHES "ARM64|arm64|aarch64")
    set(architecture arm64-win)
  else()
    set(architecture x86_64-win)
  endif()
  set_target_properties(SoundorHostFixtures PROPERTIES PREFIX "" SUFFIX ".vst3")
  soundor_vst3_host_output(SoundorHostFixtures LIBRARY "${bundle}/Contents/${architecture}")
  soundor_vst3_host_output(SoundorHostFixtures RUNTIME "${bundle}/Contents/${architecture}")
elseif(APPLE)
  target_sources(SoundorHostFixtures PRIVATE fixtures/FixtureNativeMac.mm "${sdk}/public.sdk/source/main/macmain.cpp")
  target_link_libraries(SoundorHostFixtures PRIVATE "-framework Cocoa" "-framework QuartzCore")
  set_target_properties(SoundorHostFixtures PROPERTIES
    BUNDLE TRUE
    BUNDLE_EXTENSION vst3
    MACOSX_BUNDLE_GUI_IDENTIFIER dev.soundor.vst3-host.fixtures
    MACOSX_BUNDLE_BUNDLE_NAME SoundorHostFixtures)
  soundor_vst3_host_output(SoundorHostFixtures LIBRARY "${SOUNDOR_VST3_HOST_FIXTURES_DIR}")
else()
  find_package(X11 REQUIRED)
  target_sources(SoundorHostFixtures PRIVATE fixtures/FixtureNativeX11.cpp "${sdk}/public.sdk/source/main/linuxmain.cpp")
  target_link_libraries(SoundorHostFixtures PRIVATE X11::X11)
  # Every symbol resolved at link time, except under sanitizers, whose
  # runtime the host executable provides.
  if(NOT SOUNDOR_VST3_HOST_SANITIZERS)
    target_link_options(SoundorHostFixtures PRIVATE -Wl,--no-undefined)
  endif()
  set_target_properties(SoundorHostFixtures PROPERTIES PREFIX "" SUFFIX ".so")
  soundor_vst3_host_output(SoundorHostFixtures LIBRARY "${bundle}/Contents/${CMAKE_SYSTEM_PROCESSOR}-linux")
endif()
soundor_vst3_host_warnings(SoundorHostFixtures)
# The SDK's module entry points are compiled into the bundle, but are not ours to lint.
get_target_property(fixture_sources SoundorHostFixtures SOURCES)
list(FILTER fixture_sources INCLUDE REGEX "public\\.sdk")
set_source_files_properties(${fixture_sources} PROPERTIES SKIP_LINTING ON COMPILE_OPTIONS "$<IF:$<CXX_COMPILER_ID:MSVC>,/W0,-w>")

if((WIN32 AND SOUNDOR_VST3_HOST_ASIO) OR SOUNDOR_NATIVE_PLAYER)
  add_executable(soundor_vst3_host_picker_test asio/AudioPickerTests.cpp)
  target_include_directories(soundor_vst3_host_picker_test PRIVATE ../src)
  target_link_libraries(soundor_vst3_host_picker_test PRIVATE soundor_imgui)
  if(APPLE)
    target_sources(soundor_vst3_host_picker_test PRIVATE asio/MacPointerTests.mm ../src/MacHostPointer.mm)
    target_link_libraries(soundor_vst3_host_picker_test PRIVATE "-framework Cocoa")
  endif()
  soundor_vst3_host_warnings(soundor_vst3_host_picker_test)
  add_test(NAME soundor_vst3_host_picker_test COMMAND soundor_vst3_host_picker_test)

  add_executable(soundor_vst3_host_live_test
    asio/LiveProcessTests.cpp
    ../src/LiveProcess.cpp
    ../src/Plugin.cpp
    ../src/Bundle.cpp
    ../src/HostContext.cpp
    ../src/Ipc.cpp
    ../src/Json.cpp)
  target_include_directories(soundor_vst3_host_live_test PRIVATE ../src)
  target_link_libraries(soundor_vst3_host_live_test PRIVATE soundor_vst3_sdk_hosting)
  if(WIN32)
    target_sources(soundor_vst3_host_live_test PRIVATE ../src/EventLoopWindows.cpp)
    target_link_libraries(soundor_vst3_host_live_test PRIVATE user32 gdi32)
  elseif(APPLE)
    target_sources(soundor_vst3_host_live_test PRIVATE ../src/EventLoopMac.mm)
    target_link_libraries(soundor_vst3_host_live_test PRIVATE "-framework Cocoa")
  else()
    target_sources(soundor_vst3_host_live_test PRIVATE ../src/EventLoopLinux.cpp ../src/NativeAudio.cpp ../src/AlsaStream.cpp
      ../src/AudioSettings.cpp ../src/SessionStorage.cpp)
    target_compile_definitions(soundor_vst3_host_live_test PRIVATE SOUNDOR_STANDALONE_FRAMES=128 SOUNDOR_STANDALONE_TOOLBAR=1)
    target_link_libraries(soundor_vst3_host_live_test PRIVATE ALSA::ALSA Threads::Threads soundor_imgui SDL3::SDL3-static)
    # Only this CTest process loads the virtual PCM. No installation or system ALSA changes.
    add_library(soundor_test_pcm MODULE fixtures/TestPcm.c)
    set_target_properties(soundor_test_pcm PROPERTIES C_VISIBILITY_PRESET default)
    target_compile_definitions(soundor_test_pcm PRIVATE PIC)
    target_link_libraries(soundor_test_pcm PRIVATE ALSA::ALSA)
    add_dependencies(soundor_vst3_host_live_test soundor_test_pcm)
    file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/test-pcm.conf"
      CONTENT "pcm_type.soundor_test { lib \"$<TARGET_FILE:soundor_test_pcm>\" }\npcm.soundor_test { type soundor_test hint { show on description \"Virtual duplex\" } }\npcm.soundor_usb { type soundor_test hint { show on description \"USB Interface\" } }\n")
    add_test(NAME soundor_vst3_host_alsa_test COMMAND soundor_vst3_host_live_test "${bundle}"
      "${CMAKE_CURRENT_BINARY_DIR}/routing.json")
    set_tests_properties(soundor_vst3_host_alsa_test PROPERTIES
      ENVIRONMENT "ALSA_CONFIG_PATH=${CMAKE_CURRENT_BINARY_DIR}/test-pcm.conf" TIMEOUT 15)
  endif()
  soundor_vst3_host_warnings(soundor_vst3_host_live_test)
  add_dependencies(soundor_vst3_host_live_test SoundorHostFixtures)
  add_test(NAME soundor_vst3_host_live_test COMMAND soundor_vst3_host_live_test "${bundle}")
endif()

if(UNIX AND NOT APPLE)
  add_executable(soundor_vst3_host_window_test window/X11Window.cpp)
  target_link_libraries(soundor_vst3_host_window_test PRIVATE X11::X11 X11::Xtst X11::Xext)
  soundor_vst3_host_output(soundor_vst3_host_window_test RUNTIME "${CMAKE_BINARY_DIR}/bin")
  soundor_vst3_host_warnings(soundor_vst3_host_window_test)
endif()
