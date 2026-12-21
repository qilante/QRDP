cmake_minimum_required(VERSION 3.16)

project(
  qilanterdp
  VERSION 0.1.0
  DESCRIPTION "QilanteRDP - native RDP server for KDE Plasma Wayland"
  LANGUAGES CXX)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE "Release" CACHE STRING "Build type" FORCE)
endif()

find_package(PkgConfig REQUIRED)
find_package(OpenSSL 1.1.1 REQUIRED)

pkg_check_modules(FreeRDP REQUIRED IMPORTED_TARGET GLOBAL freerdp3)
pkg_check_modules(FreeRDP_SERVER REQUIRED IMPORTED_TARGET GLOBAL freerdp-server3)
pkg_check_modules(WinPR REQUIRED IMPORTED_TARGET GLOBAL winpr3)
pkg_check_modules(XTest REQUIRED IMPORTED_TARGET xtst x11 xfixes)
pkg_check_modules(Capture REQUIRED IMPORTED_TARGET gstreamer-app-1.0 gstreamer-video-1.0 gio-unix-2.0>=2.66 libpipewire-0.3)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

message(STATUS "FreeRDP ${FreeRDP_VERSION} / server ${FreeRDP_SERVER_VERSION} / WinPR ${WinPR_VERSION}")

add_executable(qilanterdp
  src/main.cpp
  src/config.cpp
  src/auth.cpp
  src/testpattern.cpp
  src/server.cpp
  src/video.cpp
  src/capture.cpp
  src/virtualinput.cpp
  src/clipboard.cpp
  src/sound.cpp
)

target_compile_features(qilanterdp PRIVATE cxx_std_20)

target_compile_options(qilanterdp PRIVATE
  -Wall
  -Wextra
  ${FreeRDP_CFLAGS_OTHER}
  ${FreeRDP_SERVER_CFLAGS_OTHER}
  ${WinPR_CFLAGS_OTHER}
)

target_link_libraries(qilanterdp PRIVATE
  PkgConfig::FreeRDP
  PkgConfig::FreeRDP_SERVER
  PkgConfig::WinPR
  PkgConfig::Capture
  PkgConfig::XTest
  OpenSSL::SSL
)

# Some FreeRDP builds include the channel headers but omit the RDPGFX server.
include(CheckCXXSourceCompiles)
set(CMAKE_REQUIRED_LIBRARIES PkgConfig::FreeRDP_SERVER PkgConfig::FreeRDP PkgConfig::WinPR)
check_cxx_source_compiles("
#include <freerdp/server/rdpgfx.h>
int main() { rdpgfx_server_context_free(nullptr); }
" QILANTE_HAS_RDPGFX)
check_cxx_source_compiles("
#include <freerdp/server/disp.h>
#include <freerdp/channels/wtsvc.h>
int main() {
  DispServerContext c{};
  c.ChannelIdAssigned = nullptr;
  WTSVirtualChannelManagerSetDVCCreationCallback(nullptr, nullptr, nullptr);
  disp_server_context_free(nullptr);
}
" QILANTE_HAS_DISP)
unset(CMAKE_REQUIRED_LIBRARIES)
if(QILANTE_HAS_DISP AND QILANTE_HAS_RDPGFX)
  target_compile_definitions(qilanterdp PRIVATE QILANTE_DISP)
endif()
if(QILANTE_HAS_RDPGFX)
  target_compile_definitions(qilanterdp PRIVATE QILANTE_RDPGFX)
endif()

target_include_directories(qilanterdp PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")

include(GNUInstallDirs)
install(TARGETS qilanterdp RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
install(PROGRAMS scripts/generate-self-signed-cert.sh DESTINATION "${CMAKE_INSTALL_BINDIR}")

include(CTest)
if(BUILD_TESTING)
  add_executable(loopback-client tests/client.cpp src/testpattern.cpp)
  target_include_directories(loopback-client PRIVATE src)
  target_link_libraries(loopback-client PRIVATE PkgConfig::FreeRDP PkgConfig::WinPR OpenSSL::SSL)
  add_test(NAME loopback COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/loopback.sh"
    $<TARGET_FILE:qilanterdp> $<TARGET_FILE:loopback-client>)
  set_tests_properties(loopback PROPERTIES TIMEOUT 20)

  add_executable(sound-test tests/sound_test.cpp src/sound.cpp)
  target_include_directories(sound-test PRIVATE src)
  target_compile_definitions(sound-test PRIVATE QILANTE_SOUND_TEST)
  target_compile_options(sound-test PRIVATE -UNDEBUG)
  target_link_libraries(sound-test PkgConfig::FreeRDP PkgConfig::WinPR PkgConfig::Capture)
  add_test(NAME sound COMMAND sound-test)
  add_executable(clipboard-test tests/clipboard_test.cpp src/clipboard.cpp)
  target_include_directories(clipboard-test PRIVATE src)
  target_link_libraries(clipboard-test PRIVATE PkgConfig::FreeRDP PkgConfig::WinPR)
  target_compile_options(clipboard-test PRIVATE -UNDEBUG)
  add_test(NAME clipboard COMMAND clipboard-test)
  set_tests_properties(clipboard PROPERTIES TIMEOUT 10)
endif()

find_path(PLASMA_PROTOCOLS zkde-screencast-unstable-v1.xml PATH_SUFFIXES plasma-wayland-protocols PATHS /usr/share)
if(PLASMA_PROTOCOLS)
  pkg_check_modules(Pam IMPORTED_TARGET pam>=1.4)
  if(Pam_FOUND)
    pkg_check_modules(Prompt REQUIRED IMPORTED_TARGET cairo xkbcommon)
    target_link_libraries(qilanterdp PRIVATE PkgConfig::Prompt)
    target_sources(qilanterdp PRIVATE src/session.cpp)
    target_compile_definitions(qilanterdp PRIVATE QILANTE_PAM)
    target_link_libraries(qilanterdp PRIVATE PkgConfig::Pam)
  endif()
  enable_language(C)
  find_program(WAYLAND_SCANNER wayland-scanner REQUIRED)
  pkg_check_modules(Wayland REQUIRED IMPORTED_TARGET wayland-client xkbcommon)
  foreach(proto fake-input zkde-screencast-unstable-v1)
    set(xml "${PLASMA_PROTOCOLS}/${proto}.xml")
    add_custom_command(OUTPUT "${proto}.h" "${proto}.c"
      COMMAND ${WAYLAND_SCANNER} client-header "${xml}" "${proto}.h"
      COMMAND ${WAYLAND_SCANNER} private-code "${xml}" "${proto}.c"
      DEPENDS "${xml}")
    target_sources(qilanterdp PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/${proto}.c" "${CMAKE_CURRENT_BINARY_DIR}/${proto}.h")
  endforeach()
  find_file(XDG_OUTPUT_XML xdg-output-unstable-v1.xml PATH_SUFFIXES wayland-protocols/unstable/xdg-output PATHS /usr/share)
  if(XDG_OUTPUT_XML)
    add_custom_command(OUTPUT "xdg-output-unstable-v1.h" "xdg-output-unstable-v1.c"
      COMMAND ${WAYLAND_SCANNER} client-header "${XDG_OUTPUT_XML}" "xdg-output-unstable-v1.h"
      COMMAND ${WAYLAND_SCANNER} private-code "${XDG_OUTPUT_XML}" "xdg-output-unstable-v1.c"
      DEPENDS "${XDG_OUTPUT_XML}")
    target_sources(qilanterdp PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/xdg-output-unstable-v1.c" "${CMAKE_CURRENT_BINARY_DIR}/xdg-output-unstable-v1.h")
    target_compile_definitions(qilanterdp PRIVATE QILANTE_XDG_OUTPUT)
  endif()
  target_include_directories(qilanterdp PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
  target_compile_definitions(qilanterdp PRIVATE QILANTE_PLASMA)
  target_sources(qilanterdp PRIVATE src/plasma.cpp)
  target_link_libraries(qilanterdp PRIVATE PkgConfig::Wayland)
endif()
