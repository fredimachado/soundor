# The host's third-party dependencies.
#
# Each is fetched at configure time from an exact upstream commit or release,
# verified by SHA-256, and compiled into a private static target. The archives
# are kept in the user cache (SOUNDOR_CACHE, else ~/.cache/soundor,
# ~/Library/Caches/Soundor or %LOCALAPPDATA%\Soundor\cache), so a new build
# directory does not download them again.
#
# | Dependency                   | Version         | License  | Used for                          |
# | ---------------------------- | --------------- | -------- | --------------------------------- |
# | VST3 SDK pluginterfaces      | 3.8.1 build 84  | MIT      | VST3 interfaces (host, fixtures)  |
# | VST3 SDK public.sdk          | 3.8.1 build 84  | MIT      | hosting helpers (host), plugin base classes (fixtures) |
# | VST3 SDK base                | 3.8.1 build 84  | MIT      | plugin base classes (fixtures only) |
# | SDL                          | 3.4.18          | zlib     | the host window, live audio, file dialogs |
# | miniaudio                    | 0.11.26         | MIT-0    | WAV, MP3 and FLAC decoding         |
# | Dear ImGui                   | 1.92.9b         | MIT      | the host interface                |
# | Inter                        | 4.1             | OFL-1.1  | the host interface's font         |
#
# SDL is the one built by its own CMake project (as a static library, with only
# the subsystems the host uses): its platform configuration is not worth
# reproducing. ImGui and Inter are compiled and embedded by the host's CMake.
#
# The tag v3.8.1_build_84 of each repository: VST3 SDK 3.8 is the first
# release under the MIT license. Offline: -DFETCHCONTENT_SOURCE_DIR_SOUNDOR_VST3_<PART>=<checkout>.

include_guard(GLOBAL)
include(FetchContent)

set(SOUNDOR_VST3_SDK_VERSION "3.8.1")
set(SOUNDOR_VST3_PLUGINTERFACES_REVISION "4f547e8e102b47de4a8b8aaf343c73b700786372")
set(SOUNDOR_VST3_PLUGINTERFACES_SHA256 "ee70777eebb8450fc04fae2a6dd452f723d12bfb8222af443b8c1f8a9259089a")
set(SOUNDOR_VST3_PUBLIC_SDK_REVISION "586dc5e6c8012c3e4b01c79389375cbe96bdb1da")
set(SOUNDOR_VST3_PUBLIC_SDK_SHA256 "71319491b771068b8e2c5374c22830a339677e9d54c4cd33af4a0aa210e4c838")
set(SOUNDOR_VST3_BASE_REVISION "fcf9da0bd27a16f7f03773a3a39822f28f5c8477")
set(SOUNDOR_VST3_BASE_SHA256 "3753d45a79b5e324c2843d74a18c8f1117fe0b1118fa9312658aecf6360ec603")

function(soundor_vst3_host_cache_root out)
  if(DEFINED ENV{SOUNDOR_CACHE} AND NOT "$ENV{SOUNDOR_CACHE}" STREQUAL "")
    set(root "$ENV{SOUNDOR_CACHE}")
  elseif(WIN32)
    set(root "$ENV{LOCALAPPDATA}/Soundor/cache")
  elseif(APPLE)
    set(root "$ENV{HOME}/Library/Caches/Soundor")
  elseif(DEFINED ENV{XDG_CACHE_HOME} AND NOT "$ENV{XDG_CACHE_HOME}" STREQUAL "")
    set(root "$ENV{XDG_CACHE_HOME}/soundor")
  else()
    set(root "$ENV{HOME}/.cache/soundor")
  endif()
  file(TO_CMAKE_PATH "${root}" root)
  set(${out} "${root}" PARENT_SCOPE)
endfunction()

# The SDK's sources include each other as "pluginterfaces/...",
# "public.sdk/source/..." and "base/source/...": the parts are laid out
# side by side under one root, as the SDK's umbrella repository does.
set(SOUNDOR_VST3_SDK_DIR "${CMAKE_BINARY_DIR}/_deps/vst3sdk")
soundor_vst3_host_cache_root(soundor_cache)
set(soundor_downloads "${soundor_cache}/vst3-host/downloads")

function(soundor_vst3_sdk_part name repository directory revision sha256)
  FetchContent_Declare(
    ${name}
    URL "https://github.com/steinbergmedia/${repository}/archive/${revision}.tar.gz"
    URL_HASH "SHA256=${sha256}"
    DOWNLOAD_NAME "${repository}-${revision}.tar.gz"
    DOWNLOAD_DIR "${soundor_downloads}"
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SOURCE_DIR "${SOUNDOR_VST3_SDK_DIR}/${directory}"
    # Populate only: the host defines its own SDK targets.
    SOURCE_SUBDIR "soundor-populate-only")
  FetchContent_MakeAvailable(${name})
endfunction()

soundor_vst3_sdk_part(soundor_vst3_pluginterfaces vst3_pluginterfaces pluginterfaces
  ${SOUNDOR_VST3_PLUGINTERFACES_REVISION} ${SOUNDOR_VST3_PLUGINTERFACES_SHA256})
soundor_vst3_sdk_part(soundor_vst3_public_sdk vst3_public_sdk public.sdk
  ${SOUNDOR_VST3_PUBLIC_SDK_REVISION} ${SOUNDOR_VST3_PUBLIC_SDK_SHA256})
if(SOUNDOR_VST3_HOST_BUILD_TESTS)
  soundor_vst3_sdk_part(soundor_vst3_base vst3_base base
    ${SOUNDOR_VST3_BASE_REVISION} ${SOUNDOR_VST3_BASE_SHA256})
endif()

# The notice every distributed host executable carries.
configure_file("${SOUNDOR_VST3_SDK_DIR}/pluginterfaces/LICENSE.txt"
  "${CMAKE_BINARY_DIR}/licenses/vst3sdk/LICENSE.txt" COPYONLY)

# ── Host interface and audio dependencies ──────────────────────────────────

set(SOUNDOR_SDL_VERSION "3.4.18")
set(SOUNDOR_SDL_SHA256 "9c75cf16330322c217dedd2e0609f1124f1b54b8633e763467b4684d0f4334a3")
set(SOUNDOR_MINIAUDIO_VERSION "0.11.26")
set(SOUNDOR_MINIAUDIO_SHA256 "838ba55a21c9142adf7b76bdc4351e5cd8b7ae128f46b25ec25f94ae9969c600")
set(SOUNDOR_IMGUI_VERSION "1.92.9b")
set(SOUNDOR_IMGUI_SHA256 "21d8a0a565e85dce943e375db00812c2f3f0ab21f3f0f7964e364a63422d7f99")
set(SOUNDOR_INTER_VERSION "4.1")
set(SOUNDOR_INTER_SHA256 "9883fdd4a49d4fb66bd8177ba6625ef9a64aa45899767dde3d36aa425756b11e")

function(soundor_vst3_host_archive name url sha256 download_name out)
  FetchContent_Declare(
    ${name}
    URL "${url}"
    URL_HASH "SHA256=${sha256}"
    DOWNLOAD_NAME "${download_name}"
    DOWNLOAD_DIR "${soundor_downloads}"
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    # Populate only: SDL is configured below; the other targets are ours.
    SOURCE_SUBDIR "soundor-populate-only")
  FetchContent_MakeAvailable(${name})
  set(${out} "${${name}_SOURCE_DIR}" PARENT_SCOPE)
endfunction()

soundor_vst3_host_archive(soundor_sdl
  "https://github.com/libsdl-org/SDL/releases/download/release-${SOUNDOR_SDL_VERSION}/SDL3-${SOUNDOR_SDL_VERSION}.tar.gz"
  ${SOUNDOR_SDL_SHA256} "SDL3-${SOUNDOR_SDL_VERSION}.tar.gz" SOUNDOR_SDL_DIR)
soundor_vst3_host_archive(soundor_miniaudio
  "https://github.com/mackron/miniaudio/archive/refs/tags/${SOUNDOR_MINIAUDIO_VERSION}.tar.gz"
  ${SOUNDOR_MINIAUDIO_SHA256} "miniaudio-${SOUNDOR_MINIAUDIO_VERSION}.tar.gz" SOUNDOR_MINIAUDIO_DIR)
soundor_vst3_host_archive(soundor_imgui
  "https://github.com/ocornut/imgui/archive/refs/tags/v${SOUNDOR_IMGUI_VERSION}.tar.gz"
  ${SOUNDOR_IMGUI_SHA256} "imgui-${SOUNDOR_IMGUI_VERSION}.tar.gz" SOUNDOR_IMGUI_DIR)
soundor_vst3_host_archive(soundor_inter
  "https://github.com/rsms/inter/releases/download/v${SOUNDOR_INTER_VERSION}/Inter-${SOUNDOR_INTER_VERSION}.zip"
  ${SOUNDOR_INTER_SHA256} "Inter-${SOUNDOR_INTER_VERSION}.zip" SOUNDOR_INTER_DIR)

# SDL: a static library with the subsystems the host interface uses (video,
# rendering, events, audio, dialogs). On Linux, X11 only (VST3 editors are
# X11 windows), and every system library is loaded at run time, so headless
# mode needs none of them.
function(soundor_vst3_host_sdl)
  set(BUILD_SHARED_LIBS OFF)
  set(CMAKE_C_CLANG_TIDY "")
  set(CMAKE_CXX_CLANG_TIDY "")
  foreach(option IN ITEMS SDL_STATIC SDL_AUDIO SDL_VIDEO SDL_RENDER SDL_DEPS_SHARED SDL_DISABLE_INSTALL
                          SDL_X11_XSYNC)
    set(${option} ON CACHE BOOL "" FORCE)
  endforeach()
  foreach(option IN ITEMS SDL_SHARED SDL_TEST_LIBRARY SDL_TESTS SDL_EXAMPLES SDL_INSTALL SDL_GPU SDL_CAMERA
                          SDL_HAPTIC SDL_HIDAPI SDL_POWER SDL_SENSOR SDL_TRAY SDL_VULKAN SDL_RENDER_VULKAN
                          SDL_RENDER_GPU SDL_WAYLAND SDL_KMSDRM SDL_OFFSCREEN SDL_DUMMYCAMERA SDL_LIBUDEV
                          SDL_IBUS SDL_JACK SDL_SNDIO SDL_OSS SDL_DISKAUDIO SDL_OPENVR SDL_RPI SDL_ROCKCHIP
                          SDL_VIVANTE SDL_LIBURING SDL_FRIBIDI SDL_LIBTHAI SDL_CLANG_TIDY SDL_RPATH
                          SDL_X11_XSCRNSAVER SDL_X11_XSHAPE SDL_X11_XDBE SDL_X11_XTEST)
    set(${option} OFF CACHE BOOL "" FORCE)
  endforeach()
  add_subdirectory("${SOUNDOR_SDL_DIR}" "${CMAKE_BINARY_DIR}/_deps/sdl-build" EXCLUDE_FROM_ALL SYSTEM)
endfunction()
soundor_vst3_host_sdl()

# Decode only; SDL still handles channel and sample-rate conversion and I/O.
add_library(soundor_miniaudio STATIC "${SOUNDOR_MINIAUDIO_DIR}/miniaudio.c")
target_include_directories(soundor_miniaudio SYSTEM PUBLIC "${SOUNDOR_MINIAUDIO_DIR}")
target_compile_definitions(soundor_miniaudio PUBLIC MA_NO_DEVICE_IO MA_NO_ENGINE MA_NO_NODE_GRAPH
  MA_NO_RESOURCE_MANAGER MA_NO_ENCODING MA_NO_GENERATION MA_NO_THREADING)
set_target_properties(soundor_miniaudio PROPERTIES C_VISIBILITY_PRESET hidden)

add_library(soundor_imgui STATIC
  "${SOUNDOR_IMGUI_DIR}/imgui.cpp"
  "${SOUNDOR_IMGUI_DIR}/imgui_draw.cpp"
  "${SOUNDOR_IMGUI_DIR}/imgui_tables.cpp"
  "${SOUNDOR_IMGUI_DIR}/imgui_widgets.cpp"
  "${SOUNDOR_IMGUI_DIR}/backends/imgui_impl_sdl3.cpp"
  "${SOUNDOR_IMGUI_DIR}/backends/imgui_impl_sdlrenderer3.cpp")
target_include_directories(soundor_imgui SYSTEM PUBLIC "${SOUNDOR_IMGUI_DIR}" "${SOUNDOR_IMGUI_DIR}/backends")
# No demo window, no default font file, no shell or clipboard helpers the
# host does not use.
target_compile_definitions(soundor_imgui PUBLIC IMGUI_DISABLE_DEMO_WINDOWS IMGUI_DISABLE_DEBUG_TOOLS
                                                IMGUI_DISABLE_OBSOLETE_FUNCTIONS)
target_link_libraries(soundor_imgui PUBLIC SDL3::SDL3-static)
if(MSVC)
  target_compile_options(soundor_imgui PRIVATE /W0)
else()
  target_compile_options(soundor_imgui PRIVATE -w)
endif()

# Inter's regular and semibold faces, embedded as byte arrays by a small
# build-time tool (CMake's string functions are too slow for fonts).
add_executable(soundor_vst3_host_embed "${CMAKE_CURRENT_LIST_DIR}/../native/tools/Embed.cpp")
set(SOUNDOR_VST3_HOST_FONTS_SOURCE "${CMAKE_BINARY_DIR}/generated/HostFonts.cpp")
add_custom_command(
  OUTPUT "${SOUNDOR_VST3_HOST_FONTS_SOURCE}"
  COMMAND soundor_vst3_host_embed "${SOUNDOR_VST3_HOST_FONTS_SOURCE}" soundor::vst3host::fonts
          regular "${SOUNDOR_INTER_DIR}/extras/ttf/Inter-Regular.ttf"
          semibold "${SOUNDOR_INTER_DIR}/extras/ttf/Inter-SemiBold.ttf"
  DEPENDS soundor_vst3_host_embed
          "${SOUNDOR_INTER_DIR}/extras/ttf/Inter-Regular.ttf"
          "${SOUNDOR_INTER_DIR}/extras/ttf/Inter-SemiBold.ttf"
  COMMENT "Embedding the host interface's fonts"
  VERBATIM)

configure_file("${SOUNDOR_SDL_DIR}/LICENSE.txt" "${CMAKE_BINARY_DIR}/licenses/sdl/LICENSE.txt" COPYONLY)
configure_file("${SOUNDOR_MINIAUDIO_DIR}/LICENSE" "${CMAKE_BINARY_DIR}/licenses/miniaudio/LICENSE.txt" COPYONLY)
configure_file("${SOUNDOR_IMGUI_DIR}/LICENSE.txt" "${CMAKE_BINARY_DIR}/licenses/imgui/LICENSE.txt" COPYONLY)
configure_file("${SOUNDOR_INTER_DIR}/LICENSE.txt" "${CMAKE_BINARY_DIR}/licenses/inter/LICENSE.txt" COPYONLY)

# The native players use the same pinned PortAudio sources. Only the
# opt-in Windows ASIO build needs Steinberg's driver SDK or ASIO patches.
if(SOUNDOR_VST3_HOST_ASIO OR SOUNDOR_NATIVE_PLAYER)
  set(SOUNDOR_PORTAUDIO_REVISION "628552cae0e9fefc3d035cc86ad93fa7574928cf")
  set(SOUNDOR_PORTAUDIO_SHA256 "b1e9c9e1e1dd34095cb32947390ea93a02eb982c39c8a84f8e1c83d1ffd9ede3")
  soundor_vst3_host_archive(soundor_portaudio
    "https://github.com/PortAudio/portaudio/archive/${SOUNDOR_PORTAUDIO_REVISION}.tar.gz"
    ${SOUNDOR_PORTAUDIO_SHA256} "portaudio-${SOUNDOR_PORTAUDIO_REVISION}.tar.gz" SOUNDOR_PORTAUDIO_DIR)
endif()

if(SOUNDOR_NATIVE_PLAYER)
  set(PA_BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
  set(PA_USE_JACK OFF CACHE BOOL "" FORCE)
  set(PA_USE_PULSEAUDIO OFF CACHE BOOL "" FORCE)
  set(PA_USE_OSS OFF CACHE BOOL "" FORCE)
  if(NOT APPLE)
    find_package(ALSA REQUIRED)
    set(PA_USE_ALSA ON CACHE BOOL "" FORCE)
  endif()
  add_subdirectory("${SOUNDOR_PORTAUDIO_DIR}" "${CMAKE_BINARY_DIR}/_deps/portaudio-build" EXCLUDE_FROM_ALL SYSTEM)
  configure_file("${SOUNDOR_PORTAUDIO_DIR}/LICENSE.txt" "${CMAKE_BINARY_DIR}/licenses/PortAudio.txt" COPYONLY)
endif()

if(WIN32 AND SOUNDOR_VST3_HOST_ASIO)
  set(SOUNDOR_ASIO_SDK_VERSION "2.3.5_2026-12-10")
  set(SOUNDOR_ASIO_SDK_SHA256 "ef5c3d2d6ce0ee83adfd90dad9fc1c77a7e0e82e46218312ff610919503d8da6")
  soundor_vst3_host_archive(soundor_asio_sdk
    "https://download.steinberg.net/sdk_downloads/ASIO-SDK_${SOUNDOR_ASIO_SDK_VERSION}.zip"
    ${SOUNDOR_ASIO_SDK_SHA256} "ASIO-SDK_${SOUNDOR_ASIO_SDK_VERSION}.zip" SOUNDOR_ASIO_SDK_DIR)

  if(EXISTS "${SOUNDOR_ASIO_SDK_DIR}/common/asio.h")
    set(SOUNDOR_ASIO_ROOT "${SOUNDOR_ASIO_SDK_DIR}")
  elseif(EXISTS "${SOUNDOR_ASIO_SDK_DIR}/ASIOSDK/common/asio.h")
    set(SOUNDOR_ASIO_ROOT "${SOUNDOR_ASIO_SDK_DIR}/ASIOSDK")
  else()
    message(FATAL_ERROR "ASIO SDK headers were not found under ${SOUNDOR_ASIO_SDK_DIR}")
  endif()

  # Compile Steinberg ASIO SDK host helpers once as a private static library
  # without UNICODE (asiolist.cpp calls ANSI registry APIs).
  add_library(soundor_asio_sdk STATIC
    "${SOUNDOR_ASIO_ROOT}/common/asio.cpp"
    "${SOUNDOR_ASIO_ROOT}/host/asiodrivers.cpp"
    "${SOUNDOR_ASIO_ROOT}/host/pc/asiolist.cpp")
  target_include_directories(soundor_asio_sdk SYSTEM PUBLIC
    "${SOUNDOR_ASIO_ROOT}"
    "${SOUNDOR_ASIO_ROOT}/common"
    "${SOUNDOR_ASIO_ROOT}/host"
    "${SOUNDOR_ASIO_ROOT}/host/pc")
  target_link_libraries(soundor_asio_sdk PUBLIC ole32 uuid)
  if(MSVC)
    target_compile_options(soundor_asio_sdk PRIVATE /W0)
  else()
    target_compile_options(soundor_asio_sdk PRIVATE -w)
  endif()

  # Expose ASIO::host before configuring PortAudio so PortAudio skips its
  # unverified FindASIO download and links our SHA-256-verified target.
  add_library(ASIO::host INTERFACE IMPORTED)
  target_link_libraries(ASIO::host INTERFACE soundor_asio_sdk)

  # Generate a private adapted pa_asio.cpp in CMAKE_BINARY_DIR without modifying
  # SOUNDOR_PORTAUDIO_DIR (safe for external source overrides and repeatable
  # across reconfigures). Fails closed if any expected upstream anchor changes.
  function(soundor_pa_replace_required var old new label)
    set(expected_count 1)
    if(ARGC GREATER 4)
      set(expected_count "${ARGV4}")
    endif()
    set(src "${${var}}")
    set(found_count 0)
    set(search "${src}")
    string(LENGTH "${old}" old_len)
    while(TRUE)
      string(FIND "${search}" "${old}" pos)
      if(pos EQUAL -1)
        break()
      endif()
      math(EXPR found_count "${found_count} + 1")
      math(EXPR next_pos "${pos} + ${old_len}")
      string(SUBSTRING "${search}" "${next_pos}" -1 search)
    endwhile()
    if(NOT found_count EQUAL expected_count)
      message(FATAL_ERROR
        "PortAudio pa_asio.cpp adaptation failed (${label}): expected ${expected_count} match(es), found ${found_count}")
    endif()
    string(REPLACE "${old}" "${new}" updated "${src}")
    set(${var} "${updated}" PARENT_SCOPE)
  endfunction()

  set(SOUNDOR_UPSTREAM_PA_ASIO_FILE "${SOUNDOR_PORTAUDIO_DIR}/src/hostapi/asio/pa_asio.cpp")
  set(SOUNDOR_PATCHED_PA_ASIO_FILE "${CMAKE_BINARY_DIR}/generated/portaudio/pa_asio.cpp")
  file(READ "${SOUNDOR_UPSTREAM_PA_ASIO_FILE}" soundor_pa_asio_src)
  string(REPLACE "\r\n" "\n" soundor_pa_asio_updated "${soundor_pa_asio_src}")

  # 1. ASIO SDK 2.3.5 ASIOInt32 signatures (upstream PortAudio PR #1210).
  soundor_pa_replace_required(soundor_pa_asio_updated
    [=[static void bufferSwitch(long index, ASIOBool processNow);]=]
    [=[static void bufferSwitch(ASIOInt32 index, ASIOBool processNow);]=]
    "ASIOInt32 bufferSwitch decl")
  soundor_pa_replace_required(soundor_pa_asio_updated
    [=[static ASIOTime *bufferSwitchTimeInfo(ASIOTime *timeInfo, long index, ASIOBool processNow);]=]
    [=[static ASIOTime *bufferSwitchTimeInfo(ASIOTime *timeInfo, ASIOInt32 index, ASIOBool processNow);]=]
    "ASIOInt32 bufferSwitchTimeInfo decl")
  soundor_pa_replace_required(soundor_pa_asio_updated
    [=[static long asioMessages(long selector, long value, void* message, double* opt);]=]
    [=[static ASIOInt32 asioMessages(ASIOInt32 selector, ASIOInt32 value, void* message, double* opt);]=]
    "ASIOInt32 asioMessages decl")
  soundor_pa_replace_required(soundor_pa_asio_updated
[=[    long inputChannelCount, outputChannelCount;
    long bufferMinSize, bufferMaxSize, bufferPreferredSize, bufferGranularity;]=]
[=[    ASIOInt32 inputChannelCount, outputChannelCount;
    ASIOInt32 bufferMinSize, bufferMaxSize, bufferPreferredSize, bufferGranularity;]=]
    "ASIOInt32 PaAsioDriverInfo")
  soundor_pa_replace_required(soundor_pa_asio_updated
    [=[    long asioInputLatencyFrames, asioOutputLatencyFrames;]=]
    [=[    ASIOInt32 asioInputLatencyFrames, asioOutputLatencyFrames;]=]
    "ASIOInt32 PaAsioStream latencies")
  soundor_pa_replace_required(soundor_pa_asio_updated
    [=[    long numSources=32;]=]
    [=[    ASIOInt32 numSources=32;]=]
    "ASIOInt32 numSources")
  soundor_pa_replace_required(soundor_pa_asio_updated
    [=[static void bufferSwitch(long index, ASIOBool directProcess)]=]
    [=[static void bufferSwitch(ASIOInt32 index, ASIOBool directProcess)]=]
    "ASIOInt32 bufferSwitch def")
  soundor_pa_replace_required(soundor_pa_asio_updated
    [=[static ASIOTime *bufferSwitchTimeInfo( ASIOTime *timeInfo, long index, ASIOBool directProcess )]=]
    [=[static ASIOTime *bufferSwitchTimeInfo( ASIOTime *timeInfo, ASIOInt32 index, ASIOBool directProcess )]=]
    "ASIOInt32 bufferSwitchTimeInfo def")
  soundor_pa_replace_required(soundor_pa_asio_updated
    [=[static long asioMessages(long selector, long value, void* message, double* opt)]=]
    [=[static ASIOInt32 asioMessages(ASIOInt32 selector, ASIOInt32 value, void* message, double* opt)]=]
    "ASIOInt32 asioMessages def")

  # 2. Private lock-free state accessors for invalidation generation, uncertain
  #    disposal preservation, latency validity, expected rate bits, and actual
  #    driver buffer frames, plus immutable per-stream open generation and
  #    shared final publication gate.
  soundor_pa_replace_required(soundor_pa_asio_updated
    [=[    unsigned long framesPerHostCallback;]=]
[=[    unsigned long framesPerHostCallback;
    unsigned long soundorOpenGeneration;]=]
    "PaAsioStream soundorOpenGeneration field")

  soundor_pa_replace_required(soundor_pa_asio_updated
    [=[static PaAsioStream *theAsioStream = 0; /* due to ASIO sdk limitations there can be only one stream */]=]
[=[#include "AsioPublication.h"

static PaAsioStream *theAsioStream = 0; /* due to ASIO sdk limitations there can be only one stream */
static volatile LONG soundorAsioGeneration_ = 0;
static volatile LONG soundorAsioPreserved_ = 0;
static volatile LONG soundorAsioLatencyValid_ = 0;
static volatile LONG soundorAsioDriverFrames_ = 0;
static volatile LONG64 soundorAsioExpectedRateBits_ = 0;

static LONG64 soundorDoubleToBits(double value)
{
    LONG64 bits = 0;
    memcpy(&bits, &value, sizeof(bits));
    return bits;
}

static double soundorBitsToDouble(LONG64 bits)
{
    double value = 0.0;
    memcpy(&value, &bits, sizeof(value));
    return value;
}

extern "C" unsigned long SoundorAsioGeneration()
{
    return static_cast<unsigned long>(InterlockedCompareExchange(&soundorAsioGeneration_, 0, 0));
}

extern "C" bool SoundorAsioPreserved()
{
    return InterlockedCompareExchange(&soundorAsioPreserved_, 0, 0) != 0;
}

extern "C" bool SoundorAsioLatencyValid()
{
    return InterlockedCompareExchange(&soundorAsioLatencyValid_, 0, 0) != 0;
}

extern "C" unsigned long SoundorAsioDriverFrames()
{
    return static_cast<unsigned long>(InterlockedCompareExchange(&soundorAsioDriverFrames_, 0, 0));
}]=]
    "Soundor ASIO private state accessors")

  # 3. Never mutate the ASIO driver's sample rate: reject any current-rate
  #    mismatch before calling ASIOSetSampleRate (closes query/open race).
  soundor_pa_replace_required(soundor_pa_asio_updated
[=[    if (oldRate != sampleRate){
        /* Set sample rate */

        PA_DEBUG(("before ASIOSetSampleRate(%f)\n",sampleRate));

        /*
            If you have problems with some drivers when externally clocked,
            try switching on the following line and commenting out the one after it.
            See IsUsingExternalClockSource() for more info.
        */
        //if( IsUsingExternalClockSource() ){
        if( false ){
            asioError = ASIOSetSampleRate( 0 );
        }else{
            asioError = ASIOSetSampleRate( sampleRate );
        }
        if( asioError != ASE_OK )
        {
            result = paInvalidSampleRate;
            PA_DEBUG(("ERROR: ASIOSetSampleRate: %s\n", PaAsio_GetAsioErrorText(asioError) ));
            goto error;
        }
        PA_DEBUG(("after ASIOSetSampleRate(%f)\n",sampleRate));
    }]=]
[=[    if (oldRate != sampleRate){
        result = paInvalidSampleRate;
        PA_DEBUG(("ERROR: refusing sample rate change to %f; driver rate is %f\n", sampleRate, oldRate));
        goto error;
    }]=]
    "non-mutating ValidateAndSetSampleRate")

  # 4. Capture immutable open generation and publish expected rate bits before
  #    ASIOCreateBuffers (lifetime-independent for sampleRateChanged), check
  #    ASIOGetLatencies, and publish driver frames.
  soundor_pa_replace_required(soundor_pa_asio_updated
    [=[    asioError = ASIOCreateBuffers( stream->asioBufferInfos,]=]
[=[    stream->soundorOpenGeneration = SoundorAsioGeneration();
    InterlockedExchange64(&soundorAsioExpectedRateBits_, soundorDoubleToBits(sampleRate));
    asioError = ASIOCreateBuffers( stream->asioBufferInfos,]=]
    "publish expected sample rate before ASIOCreateBuffers")

  soundor_pa_replace_required(soundor_pa_asio_updated
    [=[    ASIOGetLatencies( &stream->asioInputLatencyFrames, &stream->asioOutputLatencyFrames );]=]
[=[    stream->asioInputLatencyFrames = 0;
    stream->asioOutputLatencyFrames = 0;
    if( ASIOGetLatencies( &stream->asioInputLatencyFrames, &stream->asioOutputLatencyFrames ) == ASE_OK
        && stream->asioInputLatencyFrames >= 0 && stream->asioOutputLatencyFrames >= 0 )
    {
        InterlockedExchange(&soundorAsioLatencyValid_, 1);
    }
    else
    {
        stream->asioInputLatencyFrames = 0;
        stream->asioOutputLatencyFrames = 0;
        InterlockedExchange(&soundorAsioLatencyValid_, 0);
    }]=]
    "checked ASIOGetLatencies")

  soundor_pa_replace_required(soundor_pa_asio_updated
    [=[    stream->framesPerHostCallback = framesPerHostBuffer;]=]
[=[    stream->framesPerHostCallback = framesPerHostBuffer;
    InterlockedExchange(&soundorAsioDriverFrames_, static_cast<LONG>(framesPerHostBuffer));]=]
    "publish actual framesPerHostCallback")

  # 5. Checked ASIODisposeBuffers before freeing stream memory in OpenStream
  #    error path and CloseStream; latch SoundorAsioPreserved on disposal error.
  soundor_pa_replace_required(soundor_pa_asio_updated
[=[error:
    PA_DEBUG(("goto errored\n"));
    if( stream )]=]
[=[error:
    PA_DEBUG(("goto errored\n"));
    if( asioBuffersCreated )
    {
        ASIOError disposeError = ASIODisposeBuffers();
        if( disposeError != ASE_OK )
        {
            InterlockedExchange(&soundorAsioPreserved_, 1);
            PA_ASIO_SET_LAST_ASIO_ERROR( disposeError );
            return result != paNoError ? result : paUnanticipatedHostError;
        }
        asioBuffersCreated = 0;
    }
    InterlockedExchange64(&soundorAsioExpectedRateBits_, 0);
    if( stream )]=]
    "OpenStream checked disposal before free")

  soundor_pa_replace_required(soundor_pa_asio_updated
[=[static PaError CloseStream( PaStream* s )
{
    PaError result = paNoError;
    PaAsioStream *stream = (PaAsioStream*)s;

    /*
        IMPLEMENT ME:
            - additional stream closing + cleanup
    */

    PaUtil_TerminateBufferProcessor( &stream->bufferProcessor );
    PaUtil_TerminateStreamRepresentation( &stream->streamRepresentation );

    stream->asioHostApi->openAsioDeviceIndex = paNoDevice;

    CloseHandle( stream->completedBuffersPlayedEvent );

    /* Using blocking i/o interface... */
    if( stream->blockingState )
    {
        PaUtil_TerminateBufferProcessor( &stream->blockingState->bufferProcessor );

        if( stream->inputChannelCount ) {
            PaUtil_FreeMemory( stream->blockingState->readRingBufferData );
            PaUtil_FreeMemory( stream->blockingState->readStreamBuffer  );
            CloseHandle( stream->blockingState->readFramesReadyEvent );
        }
        if( stream->outputChannelCount ) {
            PaUtil_FreeMemory( stream->blockingState->writeRingBufferData );
            PaUtil_FreeMemory( stream->blockingState->writeStreamBuffer );
            CloseHandle( stream->blockingState->writeBuffersReadyEvent );
        }

        PaUtil_FreeMemory( stream->blockingState );
    }

    PaUtil_FreeMemory( stream->asioBufferInfos );
    PaUtil_FreeMemory( stream->asioChannelInfos );
    PaUtil_FreeMemory( stream->bufferPtrs );
    PaUtil_FreeMemory( stream );

    ASIODisposeBuffers();
    UnloadAsioDriver();

    theAsioStream = 0;

    return result;
}]=]
[=[static PaError CloseStream( PaStream* s )
{
    PaError result = paNoError;
    PaAsioStream *stream = (PaAsioStream*)s;

    ASIOError disposeError = ASIODisposeBuffers();
    if( disposeError != ASE_OK )
    {
        InterlockedExchange(&soundorAsioPreserved_, 1);
        PA_ASIO_SET_LAST_ASIO_ERROR( disposeError );
        return paUnanticipatedHostError;
    }

    UnloadAsioDriver();
    theAsioStream = 0;
    InterlockedExchange64(&soundorAsioExpectedRateBits_, 0);
    InterlockedExchange(&soundorAsioDriverFrames_, 0);
    InterlockedExchange(&soundorAsioLatencyValid_, 0);

    PaUtil_TerminateBufferProcessor( &stream->bufferProcessor );
    PaUtil_TerminateStreamRepresentation( &stream->streamRepresentation );

    stream->asioHostApi->openAsioDeviceIndex = paNoDevice;

    CloseHandle( stream->completedBuffersPlayedEvent );

    /* Using blocking i/o interface... */
    if( stream->blockingState )
    {
        PaUtil_TerminateBufferProcessor( &stream->blockingState->bufferProcessor );

        if( stream->inputChannelCount ) {
            PaUtil_FreeMemory( stream->blockingState->readRingBufferData );
            PaUtil_FreeMemory( stream->blockingState->readStreamBuffer  );
            CloseHandle( stream->blockingState->readFramesReadyEvent );
        }
        if( stream->outputChannelCount ) {
            PaUtil_FreeMemory( stream->blockingState->writeRingBufferData );
            PaUtil_FreeMemory( stream->blockingState->writeStreamBuffer );
            CloseHandle( stream->blockingState->writeBuffersReadyEvent );
        }

        PaUtil_FreeMemory( stream->blockingState );
    }

    PaUtil_FreeMemory( stream->asioBufferInfos );
    PaUtil_FreeMemory( stream->asioChannelInfos );
    PaUtil_FreeMemory( stream->bufferPtrs );
    PaUtil_FreeMemory( stream );

    return result;
}]=]
    "CloseStream checked disposal before free")

  # 6b. Re-check lock-free generation at final output publication on the fully
  #     converted driver buffer immediately before optional ASIOOutputReady(),
  #     clearing all output channels on mismatch even when PortAudio's buffer
  #     processor emitted previously queued samples without a fresh callback.
  soundor_pa_replace_required(soundor_pa_asio_updated
[=[                PaUtil_EndCpuLoadMeasurement( &theAsioStream->cpuLoadMeasurer, framesProcessed );

                // Finally if the driver supports the ASIOOutputReady() optimization,
                // do it here, all data are in place
                if( theAsioStream->postOutput )
                    ASIOOutputReady();]=]
[=[                PaUtil_EndCpuLoadMeasurement( &theAsioStream->cpuLoadMeasurer, framesProcessed );

                // Final lock-free publication gate on the converted driver buffer,
                // immediately before optional ASIOOutputReady and regardless of postOutput.
                soundor::vst3host::finalizeDriverOutputPublication(
                    theAsioStream->soundorOpenGeneration,
                    &SoundorAsioGeneration,
                    theAsioStream->postOutput,
                    [&]() noexcept { ZeroOutputBuffers( theAsioStream, index ); },
                    []() noexcept { ASIOOutputReady(); });]=]
    "final driver output publication gate")

  # 6. Increment invalidation generation on genuine/invalid sampleRateChanged
  #    using lifetime-independent expected rate bits (never touching non-atomic
  #    theAsioStream), plus kAsioBufferSizeChange, kAsioResetRequest, and
  #    kAsioLatenciesChanged.
  soundor_pa_replace_required(soundor_pa_asio_updated
[=[    (void) sRate; /* unused parameter */
    PA_DEBUG( ("sampleRateChanged : %d \n", sRate));]=]
[=[    const LONG64 expectedBits = InterlockedCompareExchange64(&soundorAsioExpectedRateBits_, 0, 0);
    double expectedRate = 0.0;
    if( expectedBits != 0 )
        expectedRate = soundorBitsToDouble(expectedBits);
    if( expectedBits == 0 || !(sRate > 0.0) || !(sRate == expectedRate) )
        InterlockedIncrement(&soundorAsioGeneration_);
    PA_DEBUG( ("sampleRateChanged : %f \n", (double)sRate));]=]
    "sampleRateChanged invalidation")

  soundor_pa_replace_required(soundor_pa_asio_updated
[=[        case kAsioSelectorSupported:
            if(value == kAsioResetRequest
            || value == kAsioEngineVersion
            || value == kAsioResyncRequest
            || value == kAsioLatenciesChanged]=]
[=[        case kAsioSelectorSupported:
            if(value == kAsioResetRequest
            || value == kAsioBufferSizeChange
            || value == kAsioEngineVersion
            || value == kAsioResyncRequest
            || value == kAsioLatenciesChanged]=]
    "kAsioBufferSizeChange selector support")

  soundor_pa_replace_required(soundor_pa_asio_updated
[=[        case kAsioBufferSizeChange:
            //printf("kAsioBufferSizeChange \n");
            break;

        case kAsioResetRequest:
            // defer the task and perform the reset of the driver during the next "safe" situation
            // You cannot reset the driver right now, as this code is called from the driver.
            // Reset the driver is done by completely destruct is. I.e. ASIOStop(), ASIODisposeBuffers(), Destruction
            // Afterwards you initialize the driver again.

            /*FIXME: commented the next line out

                see: "PA/ASIO ignores some driver notifications it probably shouldn't"
                http://www.portaudio.com/trac/ticket/108
            */
            //asioDriverInfo.stopped;  // In this sample the processing will just stop
            ret = 1L;
            break;]=]
[=[        case kAsioBufferSizeChange:
            InterlockedIncrement(&soundorAsioGeneration_);
            ret = 1L;
            break;

        case kAsioResetRequest:
            InterlockedIncrement(&soundorAsioGeneration_);
            ret = 1L;
            break;]=]
    "kAsioBufferSizeChange and kAsioResetRequest invalidation")

  soundor_pa_replace_required(soundor_pa_asio_updated
[=[        case kAsioLatenciesChanged:
            // This will inform the host application that the drivers were latencies changed.
            // Beware, it this does not mean that the buffer sizes have changed!
            // You might need to update internal delay data.
            ret = 1L;
            //printf("kAsioLatenciesChanged \n");
            break;]=]
[=[        case kAsioLatenciesChanged:
            InterlockedIncrement(&soundorAsioGeneration_);
            ret = 1L;
            break;]=]
    "kAsioLatenciesChanged invalidation")

  # 7. Verify live driver rate immediately before ASIOStart and leave failed
  #    ASIOStart abortable (do not mark isStopped = 1 so pa_front.c runs abort).
  soundor_pa_replace_required(soundor_pa_asio_updated
[=[        /* initialize these variables before the callback has a chance to be invoked */
        stream->isStopped = 0;
        stream->isActive = 1;
        stream->streamFinishedCallbackCalled = false;

        asioError = ASIOStart();
        if( asioError != ASE_OK )
        {
            stream->isStopped = 1;
            stream->isActive = 0;

            result = paUnanticipatedHostError;
            PA_ASIO_SET_LAST_ASIO_ERROR( asioError );
        }]=]
[=[        ASIOSampleRate liveRate = 0.0;
        ASIOError rateError = ASIOGetSampleRate( &liveRate );
        if( rateError != ASE_OK || !(liveRate > 0.0) || liveRate != stream->streamRepresentation.streamInfo.sampleRate )
        {
            result = paInvalidSampleRate;
            PA_ASIO_SET_LAST_ASIO_ERROR( rateError );
            return result;
        }

        /* initialize these variables before the callback has a chance to be invoked */
        stream->isStopped = 0;
        stream->isActive = 1;
        stream->streamFinishedCallbackCalled = false;

        asioError = ASIOStart();
        if( asioError != ASE_OK )
        {
            /* Leave stream->isStopped = 0 so Pa_AbortStream() is not bypassed
               if the driver began callbacks despite returning an error. */
            stream->isActive = 0;

            result = paUnanticipatedHostError;
            PA_ASIO_SET_LAST_ASIO_ERROR( asioError );
        }]=]
    "StartStream pre-start rate check and abortable failed start")

  # 8. Propagate paTimedOut when EnsureCallbackHasCompleted times out with an
  #    in-flight callback on both StopStream and AbortStream (exact count = 2).
  soundor_pa_replace_required(soundor_pa_asio_updated
[=[static void EnsureCallbackHasCompleted( PaAsioStream *stream )
{
    // make sure that the callback is not still in-flight after ASIOStop()
    // returns. This has been observed to happen on the Hoontech DSP24 for
    // example.
    int count = 2000;  // only wait for 2 seconds, rather than hanging.
    while( stream->reenterCount != -1 && count > 0 )
    {
        Sleep(1);
        --count;
    }
}]=]
[=[static PaError EnsureCallbackHasCompleted( PaAsioStream *stream )
{
    // make sure that the callback is not still in-flight after ASIOStop()
    // returns. This has been observed to happen on the Hoontech DSP24 for
    // example.
    int count = 2000;  // only wait for 2 seconds, rather than hanging.
    while( stream->reenterCount != -1 && count > 0 )
    {
        Sleep(1);
        --count;
    }
    return stream->reenterCount == -1 ? paNoError : paTimedOut;
}]=]
    "EnsureCallbackHasCompleted return status")

  soundor_pa_replace_required(soundor_pa_asio_updated
[=[    asioError = ASIOStop();
    if( asioError == ASE_OK )
    {
        EnsureCallbackHasCompleted( stream );
    }]=]
[=[    asioError = ASIOStop();
    if( asioError == ASE_OK )
    {
        PaError callbackResult = EnsureCallbackHasCompleted( stream );
        if( callbackResult != paNoError )
            result = callbackResult;
    }]=]
    "StopStream and AbortStream callback completion timeout propagation" 2)

  # Fail-closed verification on the generated source.
  string(FIND "${soundor_pa_asio_updated}" "ASIOSetSampleRate(" soundor_pa_set_sr_pos)
  if(NOT soundor_pa_set_sr_pos EQUAL -1)
    message(FATAL_ERROR "PortAudio pa_asio.cpp adaptation failed: ASIOSetSampleRate() call remained")
  endif()
  string(FIND "${soundor_pa_asio_updated}" "        EnsureCallbackHasCompleted( stream );" soundor_pa_unchecked_wait)
  if(NOT soundor_pa_unchecked_wait EQUAL -1)
    message(FATAL_ERROR "PortAudio pa_asio.cpp adaptation failed: unchecked EnsureCallbackHasCompleted() call remained")
  endif()

  file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/generated/portaudio")
  set(soundor_write_pa_asio TRUE)
  if(EXISTS "${SOUNDOR_PATCHED_PA_ASIO_FILE}")
    file(READ "${SOUNDOR_PATCHED_PA_ASIO_FILE}" soundor_existing_pa_asio)
    if("${soundor_existing_pa_asio}" STREQUAL "${soundor_pa_asio_updated}")
      set(soundor_write_pa_asio FALSE)
    endif()
  endif()
  if(soundor_write_pa_asio)
    file(WRITE "${SOUNDOR_PATCHED_PA_ASIO_FILE}" "${soundor_pa_asio_updated}")
  endif()

  function(soundor_vst3_host_portaudio)
    set(BUILD_SHARED_LIBS OFF)
    set(CMAKE_C_CLANG_TIDY "")
    set(CMAKE_CXX_CLANG_TIDY "")
    set(PA_BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
    set(PA_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(PA_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(PA_ENABLE_DEBUG_OUTPUT OFF CACHE BOOL "" FORCE)
    set(PA_USE_ASIO ON CACHE BOOL "" FORCE)
    set(PA_USE_DS OFF CACHE BOOL "" FORCE)
    set(PA_USE_WMME OFF CACHE BOOL "" FORCE)
    set(PA_USE_WASAPI OFF CACHE BOOL "" FORCE)
    set(PA_USE_WDMKS OFF CACHE BOOL "" FORCE)
    set(PA_USE_WDMKS_DEVICE_INFO OFF CACHE BOOL "" FORCE)
    set(PA_USE_JACK OFF CACHE BOOL "" FORCE)
    set(PA_USE_SKELETON OFF CACHE BOOL "" FORCE)
    add_subdirectory("${SOUNDOR_PORTAUDIO_DIR}" "${CMAKE_BINARY_DIR}/_deps/portaudio-build" EXCLUDE_FROM_ALL SYSTEM)

    # Swap upstream pa_asio.cpp for our generated adapted copy inside build/.
    get_target_property(pa_sources portaudio SOURCES)
    set(pa_sources_updated "")
    set(pa_replaced FALSE)
    foreach(src IN LISTS pa_sources)
      if(src STREQUAL "src/hostapi/asio/pa_asio.cpp" OR src MATCHES "src/hostapi/asio/pa_asio\\.cpp$")
        list(APPEND pa_sources_updated "${SOUNDOR_PATCHED_PA_ASIO_FILE}")
        set(pa_replaced TRUE)
      else()
        list(APPEND pa_sources_updated "${src}")
      endif()
    endforeach()
    if(NOT pa_replaced)
      message(FATAL_ERROR "PortAudio target did not contain src/hostapi/asio/pa_asio.cpp; refusing unadapted build")
    endif()
    set_target_properties(portaudio PROPERTIES SOURCES "${pa_sources_updated}")
    target_include_directories(portaudio PRIVATE "${SOUNDOR_PORTAUDIO_DIR}/src/hostapi/asio"
                                                 "${CMAKE_CURRENT_SOURCE_DIR}/native/src")

    if(MSVC)
      target_compile_options(portaudio PRIVATE /W0)
    else()
      target_compile_options(portaudio PRIVATE -w)
    endif()
  endfunction()
  soundor_vst3_host_portaudio()

  configure_file("${SOUNDOR_PORTAUDIO_DIR}/LICENSE.txt" "${CMAKE_BINARY_DIR}/licenses/portaudio/LICENSE.txt" COPYONLY)
  configure_file("${SOUNDOR_ASIO_ROOT}/LICENSE.txt" "${CMAKE_BINARY_DIR}/licenses/asiosdk/LICENSE.txt" COPYONLY)
endif()
