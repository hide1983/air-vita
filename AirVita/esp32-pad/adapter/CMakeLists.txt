# AirVita Pad - adapter firmware (ESP-IDF 5.3, ESP32-S3)
cmake_minimum_required(VERSION 3.16)
set(COMPONENTS main)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# The USB network card reports its link speed to the Mac. TinyUSB reports the
# raw full-speed USB rate (12 Mbit/s): macOS then sees a slow link and AirPlay
# picks a cautious video bitrate. Report 1 Gbit/s, like the
# usual USB gigabit adapters (100 Mbit/s still gave a lower bitrate than the box); TCP still adapts to what really goes through.
idf_build_set_property(COMPILE_DEFINITIONS "CFG_TUD_NET_LINK_BITRATE=1000000000" APPEND)
project(airvita_pad)
