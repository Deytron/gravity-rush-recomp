# runtime/media_aac_new — GPL-2.0-or-later drop-in replacement for FDK-AAC (backed by FAAD2 2.11.4).
#
# Can be included from runtime/media/CMakeLists.txt via add_subdirectory(../media_aac_new media_aac)
# or its sources/includes can be merged directly into rt_media.
#
# Expects FAAD2 2.11.4 at GR_FAAD2_DIR (default: <port>/third_party/faad2), fetched by tools/fetch_aac.ps1.
cmake_minimum_required(VERSION 3.20)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  project(rt_media_aac LANGUAGES C)
endif()

if(NOT DEFINED GR_FAAD2_DIR)
  get_filename_component(GR_FAAD2_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/faad2" ABSOLUTE)
endif()

if(NOT EXISTS "${GR_FAAD2_DIR}/libfaad/decoder.c")
  message(FATAL_ERROR
    "FAAD2 2.11.4 not found at '${GR_FAAD2_DIR}'.\n"
    "Run: powershell -ExecutionPolicy Bypass -File tools/fetch_aac.ps1")
endif()

file(GLOB FAAD2_SRC "${GR_FAAD2_DIR}/libfaad/*.c")

add_library(rt_media_aac STATIC
  "${CMAKE_CURRENT_SOURCE_DIR}/aac_faad2_adapter.c"
  ${FAAD2_SRC}
)

# Expose our drop-in aacdecoder_lib.h to consumers (e.g. rt_media)
target_include_directories(rt_media_aac
  PUBLIC  "${CMAKE_CURRENT_SOURCE_DIR}"
  PRIVATE "${GR_FAAD2_DIR}/include" "${GR_FAAD2_DIR}/libfaad"
)

# Minimal portable C99 defines matching upstream FAAD2 2.11.4 CMakeLists.txt
# (APPLY_DRC intentionally omitted to match FDK-AAC's default DRC-off behavior).
target_compile_definitions(rt_media_aac PRIVATE
  HAVE_INTTYPES_H=1
  HAVE_MEMCPY=1
  HAVE_STRING_H=1
  HAVE_STRINGS_H=1
  HAVE_SYS_STAT_H=1
  HAVE_SYS_TYPES_H=1
  HAVE_LRINTF=1
  PACKAGE_VERSION="2.11.4"
)

target_compile_options(rt_media_aac PRIVATE -O2 -w)
if(CMAKE_C_COMPILER_ID MATCHES "GNU")
  target_compile_options(rt_media_aac PRIVATE -ffloat-store)
endif()

target_link_libraries(rt_media_aac PUBLIC m)
