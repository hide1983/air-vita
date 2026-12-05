# AirVita remote pad: user plugin loaded in Moonlight (taiHEN, *XYZZ00002).
# Sends the Vita buttons to the AirVita Pad adapter (ESP32-S3) plugged into
# the Mac, on the local network or over the Internet.
#
#   cmake -S . -B build && cmake --build build   ->  build/airvita_remote_pad.suprx
cmake_minimum_required(VERSION 3.16)

if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  if(DEFINED ENV{VITASDK})
    set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "toolchain file")
  else()
    message(FATAL_ERROR "Please define VITASDK to point to your SDK path!")
  endif()
endif()

project(airvita_remote_pad C)
include("${VITASDK}/share/vita.cmake" REQUIRED)

set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -Wall -O2 -std=gnu11")

add_executable(airvita_remote_pad main.c ../common/avsec.c)
# no libc in the plugin: keep gcc from turning loops into memset/memcpy calls
set_source_files_properties(../common/avsec.c PROPERTIES COMPILE_OPTIONS "-fno-tree-loop-distribute-patterns")
target_include_directories(airvita_remote_pad PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../src      # touch_map.h
  ${CMAKE_CURRENT_SOURCE_DIR}/../common)  # avsec.h
target_link_options(airvita_remote_pad PRIVATE -nostdlib)
target_link_libraries(airvita_remote_pad
  gcc
  SceLibKernel_stub
  SceKernelThreadMgr_stub
  SceIofilemgr_stub
  SceCtrl_stub
  SceTouch_stub
  SceNet_stub
  SceRtc_stub
)

vita_create_self(airvita_remote_pad.suprx airvita_remote_pad CONFIG exports.yml UNSAFE)
