# Tests cmake/modules/CrateDecksVersion.cmake, which names the packages and
# gives the Windows installer and executable their version. Run by ctest
# (CrateDecksVersion) as `cmake -DSOURCE_DIR=<source dir> -P <this file>`.
# The cases of crate_decks_version() are those of
# CrateBrandingTest.BuildVersionComesFromDecksTags (brandingtest.cpp), so the
# packages and --version agree.
cmake_minimum_required(VERSION 3.22)

if(NOT SOURCE_DIR)
  message(FATAL_ERROR "SOURCE_DIR is not set")
endif()
list(APPEND CMAKE_MODULE_PATH "${SOURCE_DIR}/cmake/modules")
include(CrateDecksVersion)

function(expect_eq what expected actual)
  if(NOT "${actual}" STREQUAL "${expected}")
    message(SEND_ERROR "${what}: expected '${expected}', got '${actual}'")
  endif()
endfunction()

# The product version is the one of src/crate/appidentity.h.
crate_decks_product_version("${SOURCE_DIR}" product_version)
if(NOT product_version MATCHES "^[0-9]+\\.[0-9]+\\.[0-9]+$")
  message(SEND_ERROR "product version '${product_version}' is not X.Y.Z")
endif()

# crate_decks_version(): like crate::buildVersion()
foreach(
  case
  "decks-v0.1.0|0.1.0"
  "decks-v0.2.0-beta|0.2.0-beta"
  "decks-v0.2.3-5-g1a2b3c4|0.2.3-5-g1a2b3c4"
  "decks-v0.2.3-5-g1a2b3c4-modified|0.2.3-5-g1a2b3c4-modified"
  "1a2b3c4d5e|0.1.0-dev+g1a2b3c4d5e"
  "1a2b3c4d5e-modified|0.1.0-dev+g1a2b3c4d5e-modified"
  "|0.1.0-unknown"
  "2.7-alpha-460-g1a2b3c4|0.1.0-unknown"
)
  string(REPLACE "|" ";" case "${case}")
  list(GET case 0 describe)
  list(GET case 1 expected)
  crate_decks_version("${describe}" "0.1.0" version)
  expect_eq("crate_decks_version(${describe})" "${expected}" "${version}")
endforeach()

# crate_decks_numeric_version(): the Windows Installer version. The version
# of the inherited code (2.7) never appears in it.
foreach(
  case
  "0.1.0|0.1.0"
  "0.1.0-dev+g1a2b3c4d5e|0.1.0"
  "0.1.0-dev+g1a2b3c4d5e-modified|0.1.0"
  "0.1.0-unknown|0.1.0"
  "0.2.3-5-g1a2b3c4|0.2.3.5"
  "0.2.3-5-g1a2b3c4-modified|0.2.3.5"
  "0.2.0-beta|0.2.0"
  "255.255.65535-65535-g1a2b3c4|255.255.65535.65535"
)
  string(REPLACE "|" ";" case "${case}")
  list(GET case 0 version)
  list(GET case 1 expected)
  crate_decks_numeric_version("${version}" numeric)
  expect_eq("crate_decks_numeric_version(${version})" "${expected}" "${numeric}")
endforeach()

# A version that is not numeric, or does not fit Windows Installer's limits,
# stops the build instead of producing an installer that cannot upgrade.
foreach(
  bad
  "unknown"
  "0.1"
  "256.0.0"
  "0.256.0"
  "0.0.65536"
  "0.1.0-65536-g1a2b3c4"
)
  execute_process(
    COMMAND
      "${CMAKE_COMMAND}" "-DSOURCE_DIR=${SOURCE_DIR}" "-DVERSION=${bad}" -P
      "${CMAKE_CURRENT_LIST_DIR}/decksversiontest_numeric.cmake"
    RESULT_VARIABLE result
    OUTPUT_QUIET
    ERROR_QUIET
  )
  if(result EQUAL 0)
    message(SEND_ERROR "crate_decks_numeric_version(${bad}) did not fail")
  endif()
endforeach()
