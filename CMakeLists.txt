cmake_minimum_required(VERSION 3.16)

project (modem VERSION 1.2.1)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED True)

include(CTest)
include(FindPkgConfig)

file(MAKE_DIRECTORY ${PROJECT_BINARY_DIR}/lib/include)

include_directories(
    "${PROJECT_BINARY_DIR}"
    ${PROJECT_SOURCE_DIR}/include
    ${PROJECT_SOURCE_DIR}/src

    SYSTEM
    ${PROJECT_SOURCE_DIR}/lib/srsran
    ${PROJECT_SOURCE_DIR}/lib/srsran/lib/include
    ${PROJECT_BINARY_DIR}/lib/srsran/lib/include
    ${PROJECT_BINARY_DIR}/lib/include
    ${PROJECT_SOURCE_DIR}/lib/include
    ${LIB_LIMESUITE_INCLUDE_DIRS}
    )

if(APPLE)
  # Homebrew / locally installed libraries (LimeSuiteNG, SoapySDR, ...)
  foreach(_prefix /opt/homebrew /usr/local)
    if(EXISTS ${_prefix}/include)
      include_directories(SYSTEM ${_prefix}/include)
      link_directories(${_prefix}/lib)
    endif()
  endforeach()
  # The modem only uses SoapySDR directly; srsRAN's own RF backends are not needed
  set(ENABLE_UHD OFF CACHE BOOL "Enable UHD")
  set(ENABLE_BLADERF OFF CACHE BOOL "Enable BladeRF")
  set(ENABLE_SOAPYSDR OFF CACHE BOOL "Enable SoapySDR")
  set(ENABLE_SKIQ OFF CACHE BOOL "Enable Sidekiq SDK")
  set(ENABLE_ZEROMQ OFF CACHE BOOL "Enable ZeroMQ")
  set(ENABLE_GUI OFF CACHE BOOL "Enable GUI")
  set(ENABLE_HARDSIM OFF CACHE BOOL "Enable support for SIM cards")
  set(ENABLE_WERROR OFF CACHE BOOL "Treat warnings as errors")

  # srsRAN needs the mbedtls 3.x API (Homebrew's "mbedtls" formula is 4.x)
  foreach(_mbed /opt/homebrew/opt/mbedtls@3 /usr/local/opt/mbedtls@3)
    if(EXISTS ${_mbed}/include/mbedtls/aes.h AND NOT MBEDTLS_INCLUDE_DIRS)
      set(MBEDTLS_INCLUDE_DIRS ${_mbed}/include CACHE PATH "mbedtls include dir")
      set(MBEDTLS_LIBRARIES ${_mbed}/lib/libmbedcrypto.dylib CACHE FILEPATH "mbedtls library")
      set(MBEDTLS_STATIC_LIBRARIES ${_mbed}/lib/libmbedcrypto.a CACHE FILEPATH "mbedtls static library")
    endif()
  endforeach()

  # Apply macOS portability patch to the srsRAN submodule (idempotent)
  set(_srs_patch ${PROJECT_SOURCE_DIR}/supporting_files/macos/srsran-macos.patch)
  execute_process(COMMAND git apply --reverse --check ${_srs_patch}
                  WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}/lib/srsran
                  RESULT_VARIABLE _srs_patched OUTPUT_QUIET ERROR_QUIET)
  if(NOT _srs_patched EQUAL 0)
    message(STATUS "Applying macOS patch to srsRAN")
    execute_process(COMMAND git apply ${_srs_patch}
                    WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}/lib/srsran
                    RESULT_VARIABLE _srs_apply)
    if(NOT _srs_apply EQUAL 0)
      message(FATAL_ERROR "Could not apply ${_srs_patch} to lib/srsran")
    endif()
  endif()
endif()

set(ENABLE_SRSUE OFF CACHE BOOL "Build srsUE application")
set(ENABLE_SRSENB OFF CACHE BOOL "Build srsENB application")
set(ENABLE_SRSEPC OFF CACHE BOOL "Build srsEPC application")
add_subdirectory(lib/srsran)

find_package(cpprestsdk REQUIRED)
include_directories(
  SYSTEM
    ${SPDLOG_INCLUDEDIR}
    )

configure_file("include/Version.h.in" "Version.h")

link_directories(
    ${LIB_LIMESUITE_LIBRARIES}
    ${PROJECT_BINARY_DIR}/lib/srsran/lib/src/phy/
    )


option(ENABLE_CLANG_TIDY "Run clang-tidy during build" ON)
if(ENABLE_CLANG_TIDY)
set(CMAKE_CXX_CLANG_TIDY clang-tidy --format-style=google --checks=clang-diagnostic-*,clang-analyzer-*,-*,bugprone*,modernize*,performance*)
endif()

add_executable(modem src/main.cpp src/SdrReader.cpp src/Phy.cpp
  src/CasFrameProcessor.cpp src/MbsfnFrameProcessor.cpp src/Rrc.cpp
  src/Gw.cpp src/RestHandler.cpp src/MeasurementFileWriter.cpp src/MultichannelRingbuffer.cpp)

target_link_libraries( modem
    LINK_PUBLIC
    srsran_phy
    srsran_mac
    srsran_rlc
    srsran_pdcp
    srslog
    rrc_asn1
    config++
    cpprestsdk::cpprest
    gps
    ssl
    crypto
    SoapySDR
)

if(APPLE)
  find_library(ARGP_LIBRARY argp REQUIRED)
  target_link_libraries(modem LINK_PUBLIC ${ARGP_LIBRARY})
endif()


install(TARGETS modem)
if(APPLE)
  install(FILES supporting_files/5gmag-rt-macos.conf DESTINATION etc RENAME 5gmag-rt.conf)
else()
install(FILES supporting_files/5gmag-rt-modem.service DESTINATION /usr/lib/systemd/system)
install(FILES supporting_files/5gmag-rt.conf DESTINATION /etc)
install(FILES supporting_files/5gmag-rt DESTINATION /etc/default)
install(FILES supporting_files/pre_modem.sh DESTINATION /usr/share/5gmag-rt
  PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ GROUP_EXECUTE WORLD_READ WORLD_EXECUTE
  )
install(FILES supporting_files/modem_measurements DESTINATION /etc/logrotate.d)
endif()

SET(CPACK_GENERATOR "DEB")
SET(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
SET(CPACK_DEBIAN_PACKAGE_MAINTAINER "5G-MAG Reference Tools <reference-tools@5g-mag.com>")
SET(CPACK_DEBIAN_PACKAGE_CONTROL_EXTRA "${CMAKE_SOURCE_DIR}/debian/conffiles;${CMAKE_SOURCE_DIR}/debian/postinst;")

INCLUDE(CPack)
