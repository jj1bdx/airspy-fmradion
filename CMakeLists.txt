# CMake definitions for airspy-fmradion

cmake_minimum_required(VERSION 3.21)
project(airspy-fmradion)

# Enable compile_commands.json as default
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Build the executable as PIE (CMP0083 is NEW with
# cmake_minimum_required 3.21), and the libraries, including the
# submodule libraries added below, as position-independent code.
include(CheckPIESupported)
check_pie_supported(LANGUAGES CXX)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

# Remove the source directory path from __FILE__ (fmt) and from debug
# info, for binaries that are shared. Debuggers then need a source path
# substitution. This must come before add_subdirectory(), which copies
# the compile options.
option(STRIP_BUILD_PATHS "Map the source directory to . in the binary"
       OFF)
if(STRIP_BUILD_PATHS)
  add_compile_options("-ffile-prefix-map=${CMAKE_SOURCE_DIR}=.")
endif()

# Git submodules: r8brain-free-src, fmt, cmake-git-version-tracking
foreach(submodule_file
        r8brain-free-src/CDSPResampler.h fmt/CMakeLists.txt
        cmake-git-version-tracking/CMakeLists.txt)
  if(NOT EXISTS "${CMAKE_SOURCE_DIR}/${submodule_file}")
    message(FATAL_ERROR "${submodule_file} not found. "
                        "Run: git submodule update --init --recursive")
  endif()
endforeach()

# Check the submodule status: a warning at configure time, and an error
# from the check_submodules target
find_package(Git QUIET)
if(GIT_FOUND AND EXISTS "${CMAKE_SOURCE_DIR}/.git")
  set(CHECK_SUBMODULES_ARGS
      -DGIT_EXECUTABLE=${GIT_EXECUTABLE}
      -DSOURCE_DIR=${CMAKE_SOURCE_DIR} -P
      ${CMAKE_SOURCE_DIR}/cmake/CheckSubmodules.cmake)
  execute_process(COMMAND ${CMAKE_COMMAND} -DSEVERITY=WARNING
                          ${CHECK_SUBMODULES_ARGS})
  add_custom_target(
    check_submodules
    COMMAND ${CMAKE_COMMAND} ${CHECK_SUBMODULES_ARGS}
    COMMENT "Checking git submodule status"
    VERBATIM)
endif()

# Use git_watcher.cmake of cmake-git-version-tracking (git submodule)
# with our own template, cmake/git.c.in, which leaves out the author
# name, the author e-mail address, and the commit message. The submodule
# CMakeLists.txt, which fixes its own template, is not used. The library
# is built from the same git.c, with the same name, so the link line is
# unchanged.
set(PRE_CONFIGURE_FILE "${CMAKE_SOURCE_DIR}/cmake/git.c.in")
set(POST_CONFIGURE_FILE "${CMAKE_CURRENT_BINARY_DIR}/git.c")
include(cmake-git-version-tracking/git_watcher.cmake)
add_library(cmake_git_version_tracking STATIC ${POST_CONFIGURE_FILE})
target_include_directories(cmake_git_version_tracking SYSTEM
                           PUBLIC ${CMAKE_SOURCE_DIR}/include)
add_dependencies(cmake_git_version_tracking check_git)
set_property(TARGET cmake_git_version_tracking PROPERTY C_STANDARD 99)

# cmake-format: off
# Use {fmt} (git submodule)
# By default, fmt builds the static library only
# cmake-format: on
add_subdirectory(fmt)

# EXPORT_COMPILE_COMMANDS
set_target_properties(cmake_git_version_tracking
                      PROPERTIES EXPORT_COMPILE_COMMANDS OFF)

# Use pkg-config
include(FindPkgConfig)

# Find Threads package
find_package(Threads REQUIRED)

# Find Volk library.
pkg_check_modules(PKG_VOLK REQUIRED volk)
if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
  find_library(
    VOLK_LIBRARY libvolk.dylib HINTS /usr/local/lib /opt/homebrew/lib
                                     ${PKG_VOLK_LIBRARY_DIRS})
else()
  find_library(VOLK_LIBRARY libvolk.so HINTS ${PKG_VOLK_LIBRARY_DIRS})
endif()
message(STATUS "volk ${PKG_VOLK_VERSION}: ${VOLK_LIBRARY}")

# Find Airspy library.
pkg_check_modules(PKG_AIRSPY REQUIRED libairspy)
if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
  find_path(
    AIRSPY_INCLUDE_DIR airspy.h
    HINTS /usr/local/include/libairspy /opt/homebrew/include/libairspy
          ${PKG_AIRSPY_INCLUDE_DIRS})
  find_library(
    AIRSPY_LIBRARY libairspy.dylib
    HINTS /usr/local/lib /opt/homebrew/lib ${PKG_AIRSPY_LIBRARY_DIRS})
  set(AIRSPY_INCLUDE_OPTION
      "-I/usr/local/include -I/opt/homebrew/include")
else()
  find_path(AIRSPY_INCLUDE_DIR airspy.h
            HINTS ${PKG_AIRSPY_INCLUDE_DIRS})
  find_library(AIRSPY_LIBRARY libairspy.so
               HINTS ${PKG_AIRSPY_LIBRARY_DIRS})
  set(AIRSPY_INCLUDE_OPTION "")
endif()
message(
  STATUS
    "libairspy ${PKG_AIRSPY_VERSION}: ${AIRSPY_INCLUDE_DIR}, ${AIRSPY_LIBRARY}"
)

# Find Airspy HF library.
pkg_check_modules(PKG_AIRSPYHF REQUIRED libairspyhf)
if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
  find_path(
    AIRSPYHF_INCLUDE_DIR airspyhf.h
    HINTS /usr/local/include/libairspyhf
          /opt/homebrew/include/libairspyhf
          ${PKG_AIRSPYHF_INCLUDE_DIRS})
  find_library(
    AIRSPYHF_LIBRARY libairspyhf.dylib
    HINTS /usr/local/lib /opt/homebrew/lib ${PKG_AIRSPYHF_LIBRARY_DIRS})
  set(AIRSPYHF_INCLUDE_OPTION
      "-I/usr/local/include -I/opt/homebrew/include")
else()
  find_path(AIRSPYHF_INCLUDE_DIR airspyhf.h
            HINTS ${PKG_AIRSPYHF_INCLUDE_DIRS})
  find_library(AIRSPYHF_LIBRARY libairspyhf.so
               HINTS ${PKG_AIRSPYHF_LIBRARY_DIRS})
  set(AIRSPYHF_INCLUDE_OPTION "")
endif()
message(
  STATUS
    "libairspyhf ${PKG_AIRSPYHF_VERSION}: ${AIRSPYHF_INCLUDE_DIR}, ${AIRSPYHF_LIBRARY}"
)

# Find RTL-SDR library.
pkg_check_modules(PKG_RTLSDR REQUIRED librtlsdr)
find_path(RTLSDR_INCLUDE_DIR rtl-sdr.h HINTS ${PKG_RTLSDR_INCLUDE_DIRS})
if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
  find_library(RTLSDR_LIBRARY librtlsdr.dylib
               HINTS ${PKG_RTLSDR_LIBRARY_DIRS})
else()
  find_library(RTLSDR_LIBRARY librtlsdr.so
               HINTS ${PKG_RTLSDR_LIBRARY_DIRS})
endif()
message(
  STATUS
    "librtlsdr ${PKG_RTLSDR_VERSION}: ${RTLSDR_INCLUDE_DIR}, ${RTLSDR_LIBRARY}"
)

# Find libusb See
# https://github.com/texane/stlink/blob/master/cmake/modules/FindLibUSB.cmake
pkg_check_modules(PKG_LIBUSB REQUIRED libusb-1.0)
find_path(
  LIBUSB_INCLUDE_DIR libusb.h
  HINTS /usr /usr/local /opt /opt/homebrew ${PKG_LIBUSB_INCLUDE_DIRS}
  PATH_SUFFIXES libusb-1.0)
set(LIBUSB_NAME usb-1.0)
find_library(
  LIBUSB_LIBRARY ${LIBUSB_NAME}
  HINTS /usr /usr/local /opt /opt/homebrew ${PKG_LIBUSB_LIBRARY_DIRS})
message(
  STATUS
    "libusb ${PKG_LIBUSB_VERSION}: ${LIBUSB_INCLUDE_DIR}, ${LIBUSB_LIBRARY}"
)

# Find sndfile library, minimum version: 1.1 for MP3 support
pkg_check_modules(PKG_SNDFILE REQUIRED sndfile>=1.1)
find_path(SNDFILE_INCLUDE_DIR sndfile.h
          HINTS ${PKG_SNDFILE_INCLUDE_DIRS})
find_library(SNDFILE_LIBRARY sndfile HINTS ${PKG_SNDFILE_LIBRARY_DIRS})
message(
  STATUS
    "sndfile ${PKG_SNDFILE_VERSION}: ${SNDFILE_LIBRARY}, ${SNDFILE_INCLUDE_DIR}"
)

# for PortAudio
pkg_check_modules(PORTAUDIO2 REQUIRED portaudio-2.0)
if(PORTAUDIO2_FOUND)
  set(PORTAUDIO_INCLUDE_DIRS ${PORTAUDIO2_INCLUDE_DIRS})
  set(PORTAUDIO_LIBRARY_DIRS ${PORTAUDIO2_LIBRARY_DIRS})
  set(PORTAUDIO_LINK_LIBRARIES ${PORTAUDIO2_LINK_LIBRARIES})
  set(PORTAUDIO_VERSION 19)
  set(PORTAUDIO_FOUND TRUE)
  find_path(PORTAUDIO_INCLUDE_DIR portaudio.h
            HINTS /usr/local/include /opt/homebrew/include
                  ${PORTAUDIO_INCLUDE_DIRS})
  if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    find_library(
      PORTAUDIO_LIBRARY libportaudio.dylib
      HINTS /usr/local/lib /opt/homebrew/lib ${PORTAUDIO_LIBRARY_DIRS})
  else(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    find_library(
      PORTAUDIO_LIBRARY libportaudio.so
      HINTS /usr/local/lib /opt/homebrew/lib ${PORTAUDIO_LIBRARY_DIRS})
  endif(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
else(PORTAUDIO2_FOUND)
  message(FATAL_ERROR "Could not find Portaudio")
endif(PORTAUDIO2_FOUND)
message(
  STATUS
    "libportaudio ${PORTAUDIO2_VERSION}: ${PORTAUDIO_INCLUDE_DIR}, ${PORTAUDIO_LIBRARY}"
)
message(STATUS "PortAudio libs: ${PORTAUDIO_LINK_LIBRARIES}")

set(RTLSDR_INCLUDE_DIRS ${RTLSDR_INCLUDE_DIR} ${LIBUSB_INCLUDE_DIR})
set(RTLSDR_LIBRARIES ${RTLSDR_LIBRARY} ${LIBUSB_LIBRARY})
set(AIRSPY_INCLUDE_DIRS ${AIRSPY_INCLUDE_DIR} ${LIBUSB_INCLUDE_DIR})
set(AIRSPY_LIBRARIES ${AIRSPY_LIBRARY} ${LIBUSB_LIBRARY})
set(AIRSPYHF_INCLUDE_DIRS ${AIRSPYHF_INCLUDE_DIR} ${LIBUSB_INCLUDE_DIR})
set(AIRSPYHF_LIBRARIES ${AIRSPYHF_LIBRARY} ${LIBUSB_LIBRARY})

# cmake-format: off
##
# Optimization flags and options.
#
# Enable speed-based optimization
# Do not apply -ffast-math; it enables -menable-no-nans
# which cancels detection functions of multipath filter abnormality!
#
set(OPTIMIZATION_FLAGS "-O3 -ftree-vectorize ")
##
# Use conservative options when failed to run
#
#set(OPTIMIZATION_FLAGS "-O2")
##
# For vectorization analysis (in Clang only)
#
#set(OPTIMIZATION_FLAGS "-O3 -ftree-vectorize -Rpass=loop-vectorize -Rpass-missed=loop-vectorize -Rpass-analysis=loop-vectorize")
##
# For clang profiling with optimization
#
#set(OPTIMIZATION_FLAGS "-O3 -ftree-vectorize -g -fprofile-instr-generate -fcoverage-mapping")
#SET(CMAKE_EXE_LINKER_FLAGS "-fprofile-instr-generate")
##
# For Sanitizers
# with Thread Sanitizer
#
#set(OPTIMIZATION_FLAGS "-fsanitize=thread -O3 -ftree-vectorize ")
# with Address Sanitizer
#
#set(OPTIMIZATION_FLAGS "-fsanitize=address -O3 -ftree-vectorize ")
# For valgrind check
#
#set(OPTIMIZATION_FLAGS "-g")
#
##
# cmake-format: on

# Hardening flags.
#
# * -fstack-protector-strong: stack canaries for functions with arrays
#   or address-taken locals.
# * _FORTIFY_SOURCE: fortified libc calls. This needs optimization (an
#   unoptimized build, such as the valgrind one above, would only warn).
#   Remove any default definition first (some distributions predefine
#   it) to avoid a redefinition warning.
# * Position-independent executable (PIE), with
#   CMAKE_POSITION_INDEPENDENT_CODE below.
# * On Linux, the linker options -z relro and -z now (full RELRO).
# * Standard library assertions, only with -DHARDENING_STDLIB=ON (see
#   the option below).
#
# EXTRA_FLAGS comes last in the compiler flags and can override them,
# for example with -fno-stack-protector. The check below warns about
# that, and the build skill and README document it.
set(HARDENING_FLAGS "-fstack-protector-strong")
if(OPTIMIZATION_FLAGS MATCHES "-O[123s]")
  string(APPEND HARDENING_FLAGS
         " -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=2")
endif()

# Cheap checks of the standard library: libstdc++ assertions
# (operator[], front, back and similar) and the libc++ fast hardening
# mode. A library that does not know one of the macros ignores it. Off
# by default: see the measurement in the build skill.
option(HARDENING_STDLIB
       "Enable libstdc++ assertions and the libc++ fast hardening mode"
       OFF)
if(HARDENING_STDLIB)
  string(
    APPEND
    HARDENING_FLAGS
    " -D_GLIBCXX_ASSERTIONS -D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_FAST"
  )
endif()

# Full RELRO on Linux (macOS does not use ELF relocation sections).
if(UNIX AND NOT APPLE)
  string(APPEND CMAKE_EXE_LINKER_FLAGS " -Wl,-z,relro,-z,now")
endif()

# Warn when EXTRA_FLAGS removes a hardening flag (it is placed last).
foreach(
  removing_flag
  -fno-stack-protector
  -fno-pie
  -fno-PIE
  -fno-pic
  -fno-PIC
  -no-pie
  -U_FORTIFY_SOURCE
  -D_FORTIFY_SOURCE=0
  -D_FORTIFY_SOURCE=1
  -Wl,-z,norelro
  -Wl,-z,lazy)
  string(FIND "${EXTRA_FLAGS} ${EXTRA_LIBS}" "${removing_flag}"
              flag_position)
  if(NOT flag_position EQUAL -1)
    message(
      WARNING "EXTRA_FLAGS or EXTRA_LIBS contains ${removing_flag}, "
              "which removes a hardening flag")
  endif()
endforeach()

# Common compiler flags and options. CMAKE_CXX_FLAGS (for example a
# sanitizer option given on the command line) is kept and comes first.
#
set(CMAKE_CXX_FLAGS
    "${CMAKE_CXX_FLAGS} -Wall -std=c++20 -Wextra ${OPTIMIZATION_FLAGS} ${HARDENING_FLAGS} ${AIRSPY_INCLUDE_OPTION} ${AIRSPYHF_INCLUDE_OPTION} ${EXTRA_FLAGS}"
)

# For building airspy-fmradion sources

set(sfmbase_SOURCES
    sfmbase/AfSimpleAgc.cpp
    sfmbase/AirspyHFSource.cpp
    sfmbase/AirspySource.cpp
    sfmbase/AmDecode.cpp
    sfmbase/AudioResampler.cpp
    sfmbase/AudioOutput.cpp
    sfmbase/ConfigParser.cpp
    sfmbase/FileSource.cpp
    sfmbase/Filter.cpp
    sfmbase/FilterParameters.cpp
    sfmbase/FineTuner.cpp
    sfmbase/FmDecode.cpp
    sfmbase/IfResampler.cpp
    sfmbase/IfSimpleAgc.cpp
    sfmbase/MultipathFilter.cpp
    sfmbase/NbfmDecode.cpp
    sfmbase/PhaseDiscriminator.cpp
    sfmbase/PilotPhaseLock.cpp
    sfmbase/RealtimeThread.cpp
    sfmbase/RtlSdrSource.cpp
    sfmbase/SpyServerSource.cpp
    sfmbase/StatusPrinter.cpp
    sfmbase/TcpClient.cpp)

set(sfmbase_HEADERS
    include/AfSimpleAgc.h
    include/AirspyHFSource.h
    include/AirspySource.h
    include/AmDecode.h
    include/AudioResampler.h
    include/AudioOutput.h
    include/ConfigParser.h
    include/DataBuffer.h
    include/FileSource.h
    include/Filter.h
    include/FilterParameters.h
    include/FineTuner.h
    include/FmDecode.h
    include/FourthConverterIQ.h
    include/git.h
    include/IfResampler.h
    include/IfSimpleAgc.h
    include/MovingAverage.h
    include/MultipathFilter.h
    include/NbfmDecode.h
    include/PhaseDiscriminator.h
    include/PilotLockDetector.h
    include/PilotPhaseLock.h
    include/RealtimeThread.h
    include/RtlSdrSource.h
    include/Source.h
    include/SoftFM.h
    include/SpyServerProtocol.h
    include/SpyServerSource.h
    include/StatusPrinter.h
    include/TcpClient.h
    include/Utility.h)

# cmake-format: off
# r8brain-free-src is used header-only, with no R8B_* configuration
# defines, from the sfmbase sources via the include path below.
# The former r8b library target compiled fft/pffft_double.c with
# R8B_EXTFFT/R8B_FASTTIMING/R8B_PFFFT_DOUBLE as PUBLIC definitions,
# but those never propagated to sfmbase (which does not link r8b), so
# the pffft object was linked dead and main.cpp saw differently
# configured r8brain headers than sfmbase (an ODR hazard). The
# no-defines configuration also measures about half the resampler
# group delay. See doc/LATENCY_PLAN_20260713.md sections 9-10.
# cmake-format: on

# Base sources

set(sfmbase_SOURCES ${sfmbase_SOURCES} ${sfmbase_HEADERS})

# Libraries

add_library(sfmbase STATIC ${sfmbase_SOURCES})

# Executable

add_executable(airspy-fmradion main.cpp)

include_directories(
  ${CMAKE_SOURCE_DIR}/include
  ${CMAKE_SOURCE_DIR}/r8brain-free-src
  ${CMAKE_SOURCE_DIR}/fmt/include
  ${AIRSPYHF_INCLUDE_DIRS}
  ${AIRSPY_INCLUDE_DIRS}
  ${RTLSDR_INCLUDE_DIRS}
  ${PORTAUDIO_INCLUDE_DIR}
  ${EXTRA_INCLUDES})

target_link_libraries(
  airspy-fmradion
  fmt::fmt
  sfmbase
  Threads::Threads
  ${PORTAUDIO_LINK_LIBRARIES}
  ${VOLK_LIBRARY}
  ${EXTRA_LIBS}
  cmake_git_version_tracking)

target_link_libraries(
  sfmbase ${SNDFILE_LIBRARY} ${AIRSPY_LIBRARY} ${AIRSPYHF_LIBRARY}
  ${RTLSDR_LIBRARY} ${LIBUSB_LIBRARY})

# CoreAudio (device buffer size) and AudioToolbox (work interval)
if(APPLE)
  target_link_libraries(sfmbase "-framework CoreAudio"
                        "-framework AudioToolbox")
endif()

# Installation

install(TARGETS airspy-fmradion DESTINATION bin)
install(TARGETS sfmbase DESTINATION lib)

# End of CMakeLists.txt
