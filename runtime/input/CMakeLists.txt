# runtime/input — SceCtrl / SceTouch / SceMotion. Static lib rt_input (alias gr_input) exporting rt_exports_input[].
add_library(rt_input STATIC input.c)
target_include_directories(rt_input PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_compile_options(rt_input PRIVATE -O2)
target_link_libraries(rt_input PUBLIC m)
if(NOT TARGET gr_input)
  add_library(gr_input ALIAS rt_input)
endif()
