cmake_minimum_required(VERSION 3.20)
project(Vrac LANGUAGES C CXX)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_C_STANDARD 99)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")   # no runtime to install

# The decoder must repeat the encoder's floating-point arithmetic exactly.
if(MSVC)
  add_compile_options(/fp:precise /utf-8)
  add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
else()
  add_compile_options(-ffp-contract=off)
endif()

add_executable(vrac engine/vrac.c)
if(WIN32)
  if(MINGW)
    target_link_options(vrac PRIVATE -municode -static)
  endif()
  add_library(vrac_engine STATIC engine/vrac.c)
  target_compile_definitions(vrac_engine PRIVATE VRAC_NO_MAIN)

  # third-party decoders, unmodified
  set(P ${CMAKE_SOURCE_DIR}/third_party)
  file(GLOB_RECURSE DECODERS ${P}/opus/*.c ${P}/ogg/src/*.c ${P}/opusfile/src/*.c)
  add_library(decoders STATIC ${DECODERS} ${P}/stb/stb_vorbis.c)
  target_include_directories(decoders PUBLIC ${P}/opus/include ${P}/ogg/include ${P}/opusfile/include
                             PRIVATE ${P}/opus ${P}/opus/celt ${P}/opus/silk ${P}/opus/silk/float)
  target_compile_definitions(decoders PRIVATE OPUS_BUILD USE_ALLOCA PACKAGE_VERSION="1.5.2")
  if(MSVC)
    target_compile_options(decoders PRIVATE /W0)
  else()
    target_compile_options(decoders PRIVATE -w)
  endif()

  add_executable(VracStudio WIN32 app/main.cpp app/ui.cpp app/listen.cpp app/import.cpp app/app.rc)
  target_link_libraries(VracStudio PRIVATE vrac_engine decoders mfuuid comctl32 gdiplus dwmapi uxtheme ole32 uuid shell32 winmm advapi32)
  if(MSVC)
    target_link_options(VracStudio PRIVATE /MANIFEST:NO)                  # app.rc embeds our own
  else()
    target_link_options(VracStudio PRIVATE -municode -static)
  endif()
else()
  target_link_libraries(vrac PRIVATE m)
endif()
