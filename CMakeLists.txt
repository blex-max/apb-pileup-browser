cmake_minimum_required (VERSION 3.22)

project(apb
  LANGUAGES CXX
  VERSION 0.5.1
)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# per-TU .json traces for each .o
option(APB_TIME_TRACE "Emit clang -ftime-trace files" OFF)
if(APB_TIME_TRACE)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    add_compile_options(-ftime-trace)
  else()
    message(WARNING "APB_TIME_TRACE requires clang; ignoring")
  endif()
endif()

# user paths to htslib if needed
set(HTSLIB_INCLUDE_DIR "" CACHE PATH "Path to directory that contains htslib/hts.h")
set(HTSLIB_LIBRARY "" CACHE FILEPATH "Absolute path to libhts.{so,dylib,a}")

find_package(PkgConfig REQUIRED)
# >=3.38: reads.tags relies on the built-in json_valid() (JSON support was
# folded into core sqlite3 in 3.38; before that it required the JSON1
# extension to be compiled in separately).
pkg_check_modules(DEPS REQUIRED IMPORTED_TARGET sqlite3>=3.38)

add_library(doctest INTERFACE)
target_include_directories(doctest SYSTEM INTERFACE "${CMAKE_SOURCE_DIR}/vendor/doctest")

add_library(termbox2 INTERFACE)
target_include_directories(termbox2 SYSTEM INTERFACE "${CMAKE_SOURCE_DIR}/vendor/termbox2")

add_library(fmt-header-only INTERFACE)
add_library(fmt::fmt-header-only ALIAS fmt-header-only)
target_include_directories(fmt-header-only SYSTEM INTERFACE "${CMAKE_SOURCE_DIR}/vendor/fmt/include")
target_compile_definitions(fmt-header-only INTERFACE FMT_HEADER_ONLY=1)

set(HTSLIB_TARGET "")
if(HTSLIB_INCLUDE_DIR AND HTSLIB_LIBRARY)
  message(STATUS "Using user-specified htslib install. Must be >=1.17, but this is not enforced by the installer.")
  add_library(htslib UNKNOWN IMPORTED GLOBAL)
  add_library(htslib::htslib ALIAS htslib)
  set_target_properties(htslib PROPERTIES
    IMPORTED_LOCATION "${HTSLIB_LIBRARY}"
    INTERFACE_INCLUDE_DIRECTORIES "${HTSLIB_INCLUDE_DIR}"
  )
  set(HTSLIB_TARGET htslib::htslib)
endif()

if(NOT HTSLIB_TARGET)
  message(STATUS "Looking for htslib via PkgConfig")
  # assuming the pkg-config module is called "htslib"
  pkg_check_modules(HTSLIB QUIET IMPORTED_TARGET htslib>=1.17)
  if(HTSLIB_FOUND)
    message(STATUS "Located htslib>=1.17 install via pkg-config.")
    set(HTSLIB_TARGET PkgConfig::HTSLIB)
  endif()
endif()

if(NOT HTSLIB_TARGET)
  set(HTSLIB_VERSION "1.25")
  set(HTSLIB_INSTALL_DIR "${CMAKE_BINARY_DIR}/htslib-install")
  message(STATUS "No system htslib >=1.17 found; fetching and building "
    "htslib ${HTSLIB_VERSION} from github.com/samtools/htslib")

  include(FetchContent)
  include(ExternalProject)
  FetchContent_Declare(
    htslib
    URL "https://github.com/samtools/htslib/releases/download/${HTSLIB_VERSION}/htslib-${HTSLIB_VERSION}.tar.bz2"
    URL_HASH SHA256=158c271e4e2986bb2dd11283b640edc10c56695b293df77a109ce99480303730
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  )
  FetchContent_MakeAvailable(htslib)

  ExternalProject_Add(
    htslib-build
    SOURCE_DIR "${htslib_SOURCE_DIR}"
    INSTALL_DIR "${HTSLIB_INSTALL_DIR}"
    CONFIGURE_COMMAND "<SOURCE_DIR>/configure" "--prefix=<INSTALL_DIR>"
    BUILD_COMMAND make -j
    INSTALL_COMMAND make install
  )

  add_library(htslib SHARED IMPORTED GLOBAL)
  add_library(htslib::htslib ALIAS htslib)
  set_target_properties(htslib PROPERTIES
    IMPORTED_LOCATION "${HTSLIB_INSTALL_DIR}/lib/libhts.so"
    INTERFACE_INCLUDE_DIRECTORIES "${HTSLIB_INSTALL_DIR}/include"
  )
  add_dependencies(htslib htslib-build)
  file(MAKE_DIRECTORY "${HTSLIB_INSTALL_DIR}/include")
  set(CMAKE_BUILD_RPATH "${HTSLIB_INSTALL_DIR}/lib")
  set(HTSLIB_TARGET htslib::htslib)
endif()

set(APB_COMPILE_DEFINITIONS
  APB_VERSION="${PROJECT_VERSION}"
  TB_OPT_EGC
)

add_executable(apb
  src/app/main.cpp
  src/app/ingest.cpp
  src/generic/db_io.cpp
  src/generic/demo.cpp
  src/generic/describe.cpp
  src/model/hts2apb.cpp
  src/tui/cmd.cpp
  src/tui/event.cpp
  src/tui/input.cpp
  src/tui/manual.cpp
  src/tui/query.cpp
  src/tui/run.cpp
  src/tui/state.cpp
  src/tui/tb2_impl.cpp
  src/tui/widgets.cpp
  src/shared/log.cpp
)
target_compile_definitions(apb PRIVATE ${APB_COMPILE_DEFINITIONS} DOCTEST_CONFIG_DISABLE)
target_compile_options(apb
  PRIVATE
  -Wall
  -Wextra
  -Wno-sign-compare
  -Wpedantic
  -Wshadow
  -Wconversion
  -Wsign-conversion
  -Wfloat-equal
  -Wnull-dereference
  -Wformat=2
  -Werror=return-type
)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  target_compile_options(apb PRIVATE -Wno-c99-designator)
endif()
target_include_directories(apb
  PRIVATE
  src
)
target_link_libraries(apb
  PRIVATE
  termbox2
  fmt::fmt-header-only
  ${HTSLIB_TARGET}
  PkgConfig::DEPS
)

# Tests are co-located with the code they test and compiled out of apb.
# Any source containing tests must be listed here.
option(APB_BUILD_TESTS "Build and run apb-tests" ON)
if(APB_BUILD_TESTS)
  add_executable(apb-tests
    tests/test.cpp
    tests/fixtures.cpp
    src/generic/db_io.cpp
    src/generic/describe.cpp
    src/model/hts2apb.cpp
    src/tui/cmd.cpp
    src/tui/query.cpp
    src/tui/state.cpp
    src/tui/tb2_impl.cpp
    src/tui/widgets.cpp
    src/tui/input.cpp
    src/shared/log.cpp
  )
  add_dependencies(apb-tests apb)
  target_compile_definitions(apb-tests PRIVATE ${APB_COMPILE_DEFINITIONS})
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    target_compile_options(apb-tests PRIVATE -Wno-c99-designator)
  endif()
  target_include_directories(apb-tests PRIVATE src tests)
  target_link_libraries(apb-tests
    PRIVATE
    doctest
    termbox2
    fmt::fmt-header-only
    ${HTSLIB_TARGET}
    PkgConfig::DEPS
  )

  add_custom_command(
    TARGET apb-tests
    POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E echo "---- running apb-tests ----"
    COMMAND apb-tests
    COMMENT "Running apb-tests"
    VERBATIM
  )
endif()
