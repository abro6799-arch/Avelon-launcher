cmake_minimum_required(VERSION 3.18)
project(mcport C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)
set(CMAKE_C_VISIBILITY_PRESET hidden)
set(CMAKE_VISIBILITY_INLINES_HIDDEN ON)

# libopenal.so: built from OpenAL Soft (needs network on first configure), or
# point OPENAL_PREBUILT_DIR at a folder holding include/ and libopenal.so for
# the ABI being built.
set(OPENAL_PREBUILT_DIR "" CACHE PATH "Prebuilt OpenAL (include/ + libopenal.so)")
set(OPENAL_SOFT_TAG "1.23.1" CACHE STRING "OpenAL Soft git tag")

if(OPENAL_PREBUILT_DIR)
  add_library(openal SHARED IMPORTED)
  set_target_properties(openal PROPERTIES
    IMPORTED_LOCATION "${OPENAL_PREBUILT_DIR}/libopenal.so"
    INTERFACE_INCLUDE_DIRECTORIES "${OPENAL_PREBUILT_DIR}/include")
  set(OPENAL_TARGET openal)
else()
  include(FetchContent)
  set(LIBTYPE SHARED CACHE STRING "" FORCE)
  set(ALSOFT_UTILS OFF CACHE BOOL "" FORCE)
  set(ALSOFT_EXAMPLES OFF CACHE BOOL "" FORCE)
  set(ALSOFT_TESTS OFF CACHE BOOL "" FORCE)
  set(ALSOFT_INSTALL OFF CACHE BOOL "" FORCE)
  set(ALSOFT_NO_CONFIG_UTIL ON CACHE BOOL "" FORCE)
  set(ALSOFT_REQUIRE_OPENSL ON CACHE BOOL "" FORCE)
  set(ALSOFT_BACKEND_OBOE OFF CACHE BOOL "" FORCE)
  FetchContent_Declare(openal_soft
    GIT_REPOSITORY https://github.com/kcat/openal-soft.git
    GIT_TAG ${OPENAL_SOFT_TAG}
    GIT_SHALLOW TRUE)
  FetchContent_MakeAvailable(openal_soft)
  set_target_properties(OpenAL PROPERTIES OUTPUT_NAME openal)
  target_include_directories(OpenAL PUBLIC "${openal_soft_SOURCE_DIR}/include")
  set(OPENAL_TARGET OpenAL)
endif()

add_library(mcport SHARED
  src/gl.cpp
  src/display.cpp
  src/audio.cpp)

target_compile_options(mcport PRIVATE -Wall -Wextra -O2 -fno-exceptions -fno-rtti)
target_link_libraries(mcport PRIVATE ${OPENAL_TARGET} EGL GLESv2 android log m dl)
# Android 15+ devices may use 16 KB pages.
target_link_options(mcport PRIVATE -Wl,-z,max-page-size=16384 -Wl,--no-undefined)
