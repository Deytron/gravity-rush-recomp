# runtime/media — audio out, ATRAC9/AAC decode, MP4 demux, H.264 decode, JPEG, fonts.
# Static lib rt_media (alias gr_media) exporting rt_exports_media[]; third-party code is compiled into it.
#   third_party/libatrac9  MIT      (Thealexbarney/LibAtrac9)
#   (AAC: ../media_aac_new = FAAD2 2.11.4 GPL-2.0+; old third_party/fdk-aac unused)
#   third_party/openh264   BSD-2    (H.264 decoder, no assembly)
#   third_party/stb        public domain / MIT (stb_image JPEG, stb_truetype)
set(TP ${CMAKE_CURRENT_SOURCE_DIR}/third_party)

file(GLOB AT9_SRC ${TP}/libatrac9/*.c)

file(GLOB H264_COMMON ${TP}/openh264/common/src/*.cpp)
file(GLOB H264_DEC ${TP}/openh264/decoder/core/src/*.cpp ${TP}/openh264/decoder/plus/src/*.cpp)

add_library(rt_media STATIC
  media_all.c h264_shim.cpp
  ${AT9_SRC} ${H264_COMMON} ${H264_DEC})

target_include_directories(rt_media PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/..
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${TP}/openh264/api ${TP}/openh264/api/wels ${TP}/openh264/common/inc ${TP}/openh264/decoder/core/inc ${TP}/openh264/decoder/plus/inc)

target_compile_options(rt_media PRIVATE -O2 -w)
# AAC: FAAD2 (GPL-2.0+) via the FDK-API adapter; third_party/fdk-aac stays on disk but is NOT compiled or linked.
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../media_aac_new media_aac)
target_link_libraries(rt_media PRIVATE rt_media_aac)
find_package(Threads REQUIRED)
target_link_libraries(rt_media PUBLIC Threads::Threads m)
if(NOT TARGET gr_media)
  add_library(gr_media ALIAS rt_media)
endif()
