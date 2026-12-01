cmake_minimum_required(VERSION 3.13)

if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  if(DEFINED ENV{VITASDK})
    set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "toolchain file")
  else()
    message(FATAL_ERROR "Please define VITASDK to point to your SDK path!")
  endif()
endif()

project(airvita C)
include("$ENV{VITASDK}/share/vita.cmake" REQUIRED)

set(VITA_APP_NAME "AirVita")
set(VITA_TITLEID  "AIRV00001")   # must match AIRVITA_TITLE_ID in vita-ns-controller/trace.c
set(VITA_VERSION  "01.02")

# vita-ns-controller checkout (provides the kernel plugin and its user stub)
set(VITA_NS_CONTROLLER_DIR "${CMAKE_SOURCE_DIR}/../vita-ns-controller" CACHE PATH
    "Path to the vita-ns-controller source tree")
set(VITA_NS_STUB "${VITA_NS_CONTROLLER_DIR}/build/libscebt_probe_stub.a" CACHE FILEPATH
    "Kernel plugin user stub (build vita-ns-controller first)")
if(NOT EXISTS "${VITA_NS_STUB}")
  message(FATAL_ERROR "Missing ${VITA_NS_STUB}: build vita-ns-controller first "
                      "(cmake -S ../vita-ns-controller -B ../vita-ns-controller/build && "
                      "cmake --build ../vita-ns-controller/build)")
endif()
# Weak imports: AirVita still starts when the Bluetooth plugin is not
# installed (controller over Wi-Fi with the AirVita Pad adapter, pad=wifi).
get_filename_component(VITA_NS_STUB_DIR "${VITA_NS_STUB}" DIRECTORY)
if(EXISTS "${VITA_NS_STUB_DIR}/libscebt_probe_stub_weak.a")
  set(VITA_NS_LINK_STUB "${VITA_NS_STUB_DIR}/libscebt_probe_stub_weak.a")
else()
  set(VITA_NS_LINK_STUB "${VITA_NS_STUB}")
endif()

# ---------------------------------------------------------------------------
# UxPlay AirPlay library (patched copy in uxplay_lib/) + libplist replacement
# ---------------------------------------------------------------------------
file(GLOB UXPLAY_SOURCES
  ${CMAKE_SOURCE_DIR}/uxplay_lib/*.c
  ${CMAKE_SOURCE_DIR}/uxplay_lib/playfair/*.c
  ${CMAKE_SOURCE_DIR}/uxplay_lib/fairplay_v2/*.c
  ${CMAKE_SOURCE_DIR}/uxplay_lib/llhttp/*.c
  ${CMAKE_SOURCE_DIR}/uxplay_lib/mdnsd/*.c
)

add_library(airplay STATIC ${UXPLAY_SOURCES} compat/plist.c)
target_include_directories(airplay BEFORE PRIVATE
  ${CMAKE_SOURCE_DIR}/compat
  ${CMAKE_SOURCE_DIR}/uxplay_lib
  ${CMAKE_SOURCE_DIR}/uxplay_lib/playfair
  ${CMAKE_SOURCE_DIR}/uxplay_lib/fairplay_v2
  ${CMAKE_SOURCE_DIR}/uxplay_lib/llhttp
  ${CMAKE_SOURCE_DIR}/uxplay_lib/mdnsd
)
target_compile_definitions(airplay PRIVATE
  NOHOLD PLIST_210 PLIST_230 OPENSSL_API_COMPAT=0x10101000L _GNU_SOURCE
)
target_compile_options(airplay PRIVATE
  -O2 -std=gnu11 -include ${CMAKE_SOURCE_DIR}/compat/vita_compat.h
  -Wno-unused-function -Wno-deprecated-declarations
)

# ---------------------------------------------------------------------------
# Sound: ffmpeg's AAC-ELD / ALAC decoders (vdpm lame mpg123 ffmpeg)
# ---------------------------------------------------------------------------
option(AIRVITA_AUDIO "Play the Mac sound on the Vita (needs ffmpeg from vdpm)" ON)
set(AIRVITA_AUDIO_LIBS "")
set(AIRVITA_HAVE_FFMPEG OFF)
if(AIRVITA_AUDIO)
  find_path(AVCODEC_INCLUDE_DIR libavcodec/avcodec.h)
  find_library(AVCODEC_LIBRARY avcodec)
  find_library(AVUTIL_LIBRARY avutil)
  if(AVCODEC_INCLUDE_DIR AND AVCODEC_LIBRARY AND AVUTIL_LIBRARY)
    set(AIRVITA_HAVE_FFMPEG ON)
    # libavcodec's opus decoder needs libswresample: link order avcodec, swresample, avutil
    find_library(SWRESAMPLE_LIBRARY swresample)
    set(AIRVITA_AUDIO_LIBS ${AVCODEC_LIBRARY})
    if(SWRESAMPLE_LIBRARY)
      list(APPEND AIRVITA_AUDIO_LIBS ${SWRESAMPLE_LIBRARY})
    else()
      message(WARNING "AirVita sound: libswresample.a not found, the link will probably fail")
    endif()
    list(APPEND AIRVITA_AUDIO_LIBS ${AVUTIL_LIBRARY})
    # vdpm's libavcodec is built with libmp3lame (and mpg123 as an extra lib)
    find_library(MP3LAME_LIBRARY mp3lame)
    find_library(MPG123_LIBRARY mpg123)
    if(MP3LAME_LIBRARY)
      list(APPEND AIRVITA_AUDIO_LIBS ${MP3LAME_LIBRARY})
    endif()
    if(MPG123_LIBRARY)
      list(APPEND AIRVITA_AUDIO_LIBS ${MPG123_LIBRARY})
    endif()
    message(STATUS "AirVita sound: ffmpeg found (${AVCODEC_LIBRARY})")
  else()
    message(WARNING "AirVita sound: ffmpeg not found, building WITHOUT sound. "
                    "Install it with: vdpm lame mpg123 ffmpeg")
  endif()
endif()

# ---------------------------------------------------------------------------
# Built-in Moonlight client ("Jouer à distance", Sunshine on the Mac):
# moonlight-common-c + libgamestream in third_party/ (vdpm curl expat)
# ---------------------------------------------------------------------------
option(AIRVITA_MOONLIGHT "Built-in Moonlight client (needs curl and expat from vdpm; curl brings openssl-1.1.1)" ON)
set(AIRVITA_HAVE_MOONLIGHT OFF)
set(AIRVITA_MOONLIGHT_LIBS "")
if(AIRVITA_MOONLIGHT)
  find_path(CURL_INCLUDE_DIR curl/curl.h)
  find_library(CURL_LIBRARY curl)
  find_library(EXPAT_LIBRARY expat)
  find_library(SSL_LIBRARY ssl)
  find_library(CRYPTO_LIBRARY crypto)
  if(CURL_INCLUDE_DIR AND CURL_LIBRARY AND EXPAT_LIBRARY AND SSL_LIBRARY AND CRYPTO_LIBRARY)
    set(AIRVITA_HAVE_MOONLIGHT ON)

    # moonlight-common-c (RTSP, video/audio streams, ENet control, input)
    set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
    add_subdirectory(third_party/moonlight-common-c)
    target_compile_options(moonlight-common-c PRIVATE -Wno-error)
    target_compile_options(enet PRIVATE -Wno-error
      -include ${CMAKE_SOURCE_DIR}/third_party/enet_vita_compat.h)

    # libgamestream (serverinfo, pairing, app list, launch)
    add_library(gamestream STATIC
      third_party/libgamestream/client.c
      third_party/libgamestream/http.c
      third_party/libgamestream/mkcert.c
      third_party/libgamestream/xml.c
    )
    target_include_directories(gamestream PRIVATE
      ${CMAKE_SOURCE_DIR}/third_party/libgamestream
      ${CMAKE_SOURCE_DIR}/third_party/moonlight-common-c/src
      ${CURL_INCLUDE_DIR}
    )
    target_compile_options(gamestream PRIVATE -O2 -std=gnu11 -Wno-deprecated-declarations
      -include ${CMAKE_SOURCE_DIR}/third_party/libgamestream/vita_compat.h)

    # curl from vdpm may also want these
    find_library(ZSTD_LIBRARY zstd)
    find_library(NGHTTP2_LIBRARY nghttp2)
    set(AIRVITA_MOONLIGHT_LIBS gamestream moonlight-common-c enet ${CURL_LIBRARY})
    if(NGHTTP2_LIBRARY)
      list(APPEND AIRVITA_MOONLIGHT_LIBS ${NGHTTP2_LIBRARY})
    endif()
    list(APPEND AIRVITA_MOONLIGHT_LIBS ${SSL_LIBRARY} ${CRYPTO_LIBRARY} ${EXPAT_LIBRARY})
    if(ZSTD_LIBRARY)
      list(APPEND AIRVITA_MOONLIGHT_LIBS ${ZSTD_LIBRARY})
    endif()
    message(STATUS "AirVita Moonlight: built in (${CURL_LIBRARY})")
  else()
    message(WARNING "AirVita Moonlight: curl/openssl/expat not found, building WITHOUT the "
                    "built-in Moonlight client. Install them with: vdpm curl expat")
  endif()
endif()

# ---------------------------------------------------------------------------
# Application
# ---------------------------------------------------------------------------
add_executable(${PROJECT_NAME}
  src/main.c
  src/video_vita.c
  src/vita_net.c
  src/log.c
  src/h264_sps.c
  src/audio_vita.c
  src/mac_remote.c
  src/pad_wifi.c
  src/ui.c
  src/moonlight.c
  src/i18n.c
)
target_include_directories(${PROJECT_NAME} BEFORE PRIVATE
  ${CMAKE_SOURCE_DIR}/src
  ${CMAKE_SOURCE_DIR}/compat
  ${CMAKE_SOURCE_DIR}/uxplay_lib
  ${VITA_NS_CONTROLLER_DIR}/protocol
)
target_compile_options(${PROJECT_NAME} PRIVATE -O2 -std=gnu11 -Wall)
# room for vita-elf-create's module tables before the data segment (see sce_gap.ld)
target_link_options(${PROJECT_NAME} PRIVATE -Wl,-T,${CMAKE_SOURCE_DIR}/sce_gap.ld)
set_target_properties(${PROJECT_NAME} PROPERTIES LINK_DEPENDS ${CMAKE_SOURCE_DIR}/sce_gap.ld)
if(AIRVITA_HAVE_MOONLIGHT)
  target_compile_definitions(${PROJECT_NAME} PRIVATE AIRVITA_HAVE_MOONLIGHT)
  target_include_directories(${PROJECT_NAME} PRIVATE
    ${CMAKE_SOURCE_DIR}/third_party/moonlight-common-c/src
    ${CMAKE_SOURCE_DIR}/third_party/libgamestream)
endif()
if(AIRVITA_HAVE_FFMPEG)
  target_compile_definitions(${PROJECT_NAME} PRIVATE AIRVITA_HAVE_FFMPEG)
  target_include_directories(${PROJECT_NAME} PRIVATE ${AVCODEC_INCLUDE_DIR})
endif()

target_link_libraries(${PROJECT_NAME}
  airplay
  vita2d
  png
  ${VITA_NS_LINK_STUB}
  ${AIRVITA_MOONLIGHT_LIBS}
  ${AIRVITA_AUDIO_LIBS}
  crypto
  pthread
  m
  z
  SceLibKernel_stub
  SceKernelThreadMgr_stub
  SceSysmodule_stub
  SceDisplay_stub
  SceGxm_stub
  SceCtrl_stub
  SceTouch_stub
  ScePower_stub
  SceAppMgr_stub
  SceAppUtil_stub
  SceCommonDialog_stub
  ScePgf_stub
  ScePvf_stub
  SceNet_stub
  SceNetCtl_stub
  SceVideodec_stub
  SceAudio_stub
  SceRtc_stub
  SceIofilemgr_stub
)

vita_create_self(eboot.bin ${PROJECT_NAME} UNSAFE)
vita_create_vpk(${PROJECT_NAME}.vpk ${VITA_TITLEID} eboot.bin
  VERSION ${VITA_VERSION}
  NAME ${VITA_APP_NAME}
  FILE sce_sys/icon0.png sce_sys/icon0.png
  FILE sce_sys/livearea/contents/bg.png sce_sys/livearea/contents/bg.png
  FILE sce_sys/livearea/contents/startup.png sce_sys/livearea/contents/startup.png
  FILE sce_sys/livearea/contents/template.xml sce_sys/livearea/contents/template.xml
)
