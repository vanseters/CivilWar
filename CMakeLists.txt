cmake_minimum_required(VERSION 3.20)
project(CivilWarGeneral VERSION 1.0.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()

option(DH_FETCH_DEPS "Download and build SDL2 and FreeType (static)" ON)

# ------------------------------------------------------------------ sources
file(GLOB DH_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp)

# The fonts (first-run screen, and the stand-ins for the Windows fonts the game uses) are compiled in.
set(DH_FONTS
  ${CMAKE_CURRENT_SOURCE_DIR}/fonts/YTSans-Regular.ttf
  ${CMAKE_CURRENT_SOURCE_DIR}/fonts/YTSans-Bold.ttf
  ${CMAKE_CURRENT_SOURCE_DIR}/fonts/YTSerif-Regular.ttf
  ${CMAKE_CURRENT_SOURCE_DIR}/fonts/YTSerif-Bold.ttf)
string(REPLACE ";" "," DH_FONT_ARG "${DH_FONTS}")
add_custom_command(
  OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/fonts_data.cpp
  COMMAND ${CMAKE_COMMAND} -DOUT=${CMAKE_CURRENT_BINARY_DIR}/fonts_data.cpp "-DINPUTS=${DH_FONT_ARG}"
          -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed.cmake
  DEPENDS ${DH_FONTS} ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed.cmake
  COMMENT "Embedding fonts")
list(APPEND DH_SOURCES ${CMAKE_CURRENT_BINARY_DIR}/fonts_data.cpp)

if(WIN32)
  if(MSVC)
    set(DH_MANIFEST res/civilwar.manifest)
  endif()
  add_executable(CivilWarGeneral WIN32 ${DH_SOURCES} res/civilwar.rc ${DH_MANIFEST})
  target_link_libraries(CivilWarGeneral PRIVATE comdlg32)
elseif(APPLE)
  # Objective-C++ file picker compiled in C++ mode with -x objective-c++ (enable_language(OBJCXX) would
  # leak C++ flags onto SDL's Objective-C sources).
  set_source_files_properties(src/filepicker_mac.mm PROPERTIES LANGUAGE CXX COMPILE_OPTIONS "-xobjective-c++")
  add_executable(CivilWarGeneral MACOSX_BUNDLE ${DH_SOURCES} src/filepicker_mac.mm)
  target_link_libraries(CivilWarGeneral PRIVATE "-framework AppKit")
  set_target_properties(CivilWarGeneral PROPERTIES
    OUTPUT_NAME "CivilWarGeneral"
    MACOSX_BUNDLE_BUNDLE_NAME "Civil War General"
    MACOSX_BUNDLE_GUI_IDENTIFIER "io.github.vanseters.civilwargeneral"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
    MACOSX_BUNDLE_INFO_PLIST ${CMAKE_CURRENT_SOURCE_DIR}/res/Info.plist.in)
else()
  add_executable(CivilWarGeneral ${DH_SOURCES})
endif()
target_include_directories(CivilWarGeneral PRIVATE src)
target_compile_definitions(CivilWarGeneral PRIVATE DH_VERSION="${PROJECT_VERSION}")

# ------------------------------------------------------------------ dependencies
include(FetchContent)
if(NOT DH_FETCH_DEPS)
  find_package(SDL2 CONFIG REQUIRED)
endif()
if(NOT TARGET SDL2::SDL2 AND NOT TARGET SDL2::SDL2-static)
  set(SDL_SHARED OFF CACHE BOOL "" FORCE)
  set(SDL_STATIC ON CACHE BOOL "" FORCE)
  set(SDL_TEST OFF CACHE BOOL "" FORCE)
  set(SDL2_DISABLE_UNINSTALL ON CACHE BOOL "" FORCE)
  FetchContent_Declare(SDL2
    GIT_REPOSITORY https://github.com/libsdl-org/SDL.git
    GIT_TAG release-2.30.9
    GIT_SHALLOW TRUE)
  FetchContent_MakeAvailable(SDL2)
endif()
if(TARGET SDL2::SDL2main)
  target_link_libraries(CivilWarGeneral PRIVATE SDL2::SDL2main)
endif()
if(TARGET SDL2::SDL2-static)
  target_link_libraries(CivilWarGeneral PRIVATE SDL2::SDL2-static)
else()
  target_link_libraries(CivilWarGeneral PRIVATE SDL2::SDL2)
endif()

if(NOT DH_FETCH_DEPS)
  find_package(Freetype REQUIRED)
  target_link_libraries(CivilWarGeneral PRIVATE Freetype::Freetype)
else()
  set(FT_DISABLE_ZLIB ON CACHE BOOL "" FORCE)
  set(FT_DISABLE_BZIP2 ON CACHE BOOL "" FORCE)
  set(FT_DISABLE_PNG ON CACHE BOOL "" FORCE)
  set(FT_DISABLE_HARFBUZZ ON CACHE BOOL "" FORCE)
  set(FT_DISABLE_BROTLI ON CACHE BOOL "" FORCE)
  set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
  FetchContent_Declare(freetype
    GIT_REPOSITORY https://github.com/freetype/freetype.git
    GIT_TAG VER-2-13-3
    GIT_SHALLOW TRUE)
  FetchContent_MakeAvailable(freetype)
  target_link_libraries(CivilWarGeneral PRIVATE freetype)
endif()

if(MSVC)
  target_compile_definitions(CivilWarGeneral PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX)
  target_compile_options(CivilWarGeneral PRIVATE /W3 /utf-8)
  set_property(TARGET CivilWarGeneral PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
  if(TARGET freetype)
    set_property(TARGET freetype PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
  endif()
else()
  target_compile_options(CivilWarGeneral PRIVATE -Wall -Wno-unused-function -Wno-misleading-indentation)
endif()
if(UNIX AND NOT APPLE)
  find_package(Threads REQUIRED)
  target_link_libraries(CivilWarGeneral PRIVATE Threads::Threads)
endif()

install(TARGETS CivilWarGeneral BUNDLE DESTINATION . RUNTIME DESTINATION .)
