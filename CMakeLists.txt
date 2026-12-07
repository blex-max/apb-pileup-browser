cmake_minimum_required (VERSION 3.22)

project(apb
  LANGUAGES C CXX
  VERSION 0.6.0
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
find_package(Threads REQUIRED)

add_library(doctest INTERFACE)
target_include_directories(doctest SYSTEM INTERFACE "${CMAKE_SOURCE_DIR}/vendor/doctest")

add_library(termbox2 INTERFACE)
target_include_directories(termbox2 SYSTEM INTERFACE "${CMAKE_SOURCE_DIR}/vendor/termbox2")

add_library(fmt-header-only INTERFACE)
add_library(fmt::fmt-header-only ALIAS fmt-header-only)
target_include_directories(fmt-header-only SYSTEM INTERFACE "${CMAKE_SOURCE_DIR}/vendor/fmt/include")
target_compile_definitions(fmt-header-only INTERFACE FMT_HEADER_ONLY=1)

add_library(sqlite3 STATIC vendor/sqlite/sqlite3.c vendor/sqlite/qrf.c)
target_include_directories(sqlite3 SYSTEM PUBLIC "${CMAKE_SOURCE_DIR}/vendor/sqlite")
target_link_libraries(sqlite3 PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
target_compile_definitions(sqlite3 PRIVATE
  SQLITE_DQS=0 # no "double-quoted" string literal fallback
  SQLITE_DEFAULT_FOREIGN_KEYS=1
  SQLITE_THREADSAFE=0 # sqlite is only used from one thread
  SQLITE_ENABLE_MATH_FUNCTIONS
  SQLITE_OMIT_LOAD_EXTENSION # apbext is registered statically
  SQLITE_OMIT_DEPRECATED
  SQLITE_OMIT_SHARED_CACHE
  SQLITE_OMIT_DECLTYPE
  SQLITE_LIKE_DOESNT_MATCH_BLOBS
  SQLITE_USE_ALLOCA
)
if(UNIX AND NOT APPLE)
  target_link_libraries(sqlite3 PRIVATE m)
endif()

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
  message(FATAL_ERROR
    "Could not find htslib directly or via pkg-config. "
    "Set both HTSLIB_INCLUDE_DIR and HTSLIB_LIBRARY to use user install."
  )
endif()

set(APB_COMPILE_DEFINITIONS
  APB_VERSION="${PROJECT_VERSION}"
  TB_OPT_EGC
)

add_executable(apb
  src/tui/log.cpp
  src/utility/abort_fatal.cpp
  src/apb_db/apb_db_core.cpp
  src/tui/describe.cpp
  src/apb_db/apb_db_transform_hts.cpp
  src/tui/tb2_impl.cpp
  src/tui/sqlite_col.cpp
  src/tui/parse_select.cpp
  src/tui/cmd.cpp
  src/tui/event.cpp
  src/tui/input.cpp
  src/tui/manual.cpp
  src/tui/query.cpp
  src/tui/run.cpp
  src/tui/state.cpp
  src/tui/widgets.cpp
  src/tui/ingest.cpp
  src/main.cpp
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
  -Wno-c99-designator
)
target_include_directories(apb
  PRIVATE
  src
)
target_link_libraries(apb
  PRIVATE
  termbox2
  fmt::fmt-header-only
  ${HTSLIB_TARGET}
  sqlite3
  apbext_static
)

# sqlite3 loadable extension; lib name must match its sqlite3_<name>_init
add_library(apbext SHARED
  src/apb_sqlite_ext/apb_ext.c
  src/apb_sqlite_ext/apb_ext_core.c
)
set_target_properties(apbext PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON)
# headers only: API arrives via the init pointer, so don't link sqlite3
target_include_directories(apbext PRIVATE "${CMAKE_SOURCE_DIR}/vendor/sqlite")
target_link_libraries(apbext PRIVATE ${HTSLIB_TARGET})

add_library(apbext_static STATIC
  src/apb_sqlite_ext/apb_ext.c
  src/apb_sqlite_ext/apb_ext_core.c
)
set_target_properties(apbext_static PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON)
target_compile_definitions(apbext_static PRIVATE SQLITE_CORE)
target_link_libraries(apbext_static PRIVATE sqlite3 ${HTSLIB_TARGET})

# Tests are co-located with the code they test and compiled out of apb.
# Any source containing tests must be listed here.
option(APB_BUILD_TESTS "Build and run apb-tests" ON)
if(APB_BUILD_TESTS)
  add_executable(apb-tests
    tests/test.cpp
    tests/fixtures.cpp
    src/apb_sqlite_ext/apb_ext_core.c
    src/apb_sqlite_ext/apb_ext_core_test.cpp
    src/tui/describe.cpp
    src/apb_db/apb_db_transform_hts.cpp
    src/apb_db/apb_db_core.cpp
    src/tui/sqlite_col.cpp
    src/tui/parse_select.cpp
    src/tui/cmd.cpp
    src/tui/query.cpp
    src/tui/state.cpp
    src/tui/tb2_impl.cpp
    src/tui/widgets.cpp
    src/tui/input.cpp
    src/tui/log.cpp
    src/utility/abort_fatal.cpp
  )
  target_compile_definitions(apb-tests PRIVATE ${APB_COMPILE_DEFINITIONS})
  target_compile_options(apb-tests PRIVATE -Wno-c99-designator)
  target_include_directories(apb-tests PRIVATE src tests)
  target_link_libraries(apb-tests
    PRIVATE
    doctest
    termbox2
    fmt::fmt-header-only
    ${HTSLIB_TARGET}
    sqlite3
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
