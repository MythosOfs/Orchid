# SPDX-FileCopyrightText: Copyright 2026 Orchid Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

cmake_minimum_required(VERSION 3.22)
project(find_ffmpeg_component C)

list(PREPEND CMAKE_MODULE_PATH "${ORCHID_FIND_MODULE_DIR}")

find_package(FFmpeg REQUIRED COMPONENTS avutil)
if (NOT FFmpeg_LIBRARIES STREQUAL FFmpeg_LIBRARY_avutil)
    message(FATAL_ERROR "First request (avutil) aggregated: ${FFmpeg_LIBRARIES}")
endif()

find_package(FFmpeg REQUIRED COMPONENTS avcodec)
if (NOT FFmpeg_LIBRARIES STREQUAL FFmpeg_LIBRARY_avcodec)
    message(FATAL_ERROR "Second request (avcodec) aggregated: ${FFmpeg_LIBRARIES}")
endif()

if (FFMPEG_DIR)
    cmake_path(IS_PREFIX FFMPEG_DIR "${FFmpeg_LIBRARY_avcodec}" NORMALIZE avcodec_in_prefix)
    if (NOT avcodec_in_prefix)
        message(FATAL_ERROR "avcodec ${FFmpeg_LIBRARY_avcodec} is not under FFMPEG_DIR ${FFMPEG_DIR}")
    endif()
endif()

add_executable(find_ffmpeg_component main.c)
target_link_libraries(find_ffmpeg_component PRIVATE FFmpeg::avcodec)
