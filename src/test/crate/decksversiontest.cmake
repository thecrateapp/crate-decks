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
if(
  NOT
    product_version
      MATCHES
      "^[0-9]+\\.[0-9]+\\.[0-9]+(-[A-Za-z][0-9A-Za-z.]*)?$"
)
  message(SEND_ERROR "product version '${product_version}' is not X.Y.Z[-pre]")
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
  "decks-v1.0.0-beta|1.0.0-beta"
  "decks-v1.0.0-beta-5-g1a2b3c4|1.0.0-beta-5-g1a2b3c4"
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
  "1.0.0-beta|1.0.0"
  "1.0.0-beta-5-g1a2b3c4|1.0.0.5"
  "1.0.0-beta.2-3-g1a2b3c4-modified|1.0.0.3"
  "1.0.0-beta-dev+g1a2b3c4d5e|1.0.0"
)
  string(REPLACE "|" ";" case "${case}")
  list(GET case 0 version)
  list(GET case 1 expected)
  crate_decks_numeric_version("${version}" numeric)
  expect_eq("crate_decks_numeric_version(${version})" "${expected}" "${numeric}")
endforeach()

# A development build of a prerelease product version comes before it
crate_decks_version("1a2b3c4d5e" "1.0.0-beta" version)
expect_eq("crate_decks_version(1a2b3c4d5e, 1.0.0-beta)" "1.0.0-beta-dev+g1a2b3c4d5e" "${version}")

# crate_decks_debian_version(): dpkg's order must follow the builds' order.
# "~" sorts before the end of the version and "+" after it.
set(
  debian_cases
  "1.0.0-beta-dev+g1a2b3c4d5e|1.0.0~beta~dev+g1a2b3c4d5e"
  "1.0.0-beta-unknown|1.0.0~beta~unknown"
  "1.0.0-beta|1.0.0~beta"
  "1.0.0-beta-5-g1a2b3c4|1.0.0~beta+r5+g1a2b3c4"
  "1.0.0-dev+g1a2b3c4d5e|1.0.0~dev+g1a2b3c4d5e"
  "1.0.0|1.0.0"
  "1.0.0-5-g1a2b3c4|1.0.0+r5+g1a2b3c4"
  "1.0.0-5-g1a2b3c4-modified|1.0.0+r5+g1a2b3c4+modified"
)
set(debian_versions "")
foreach(case ${debian_cases})
  string(REPLACE "|" ";" case "${case}")
  list(GET case 0 version)
  list(GET case 1 expected)
  crate_decks_debian_version("${version}" debian)
  expect_eq("crate_decks_debian_version(${version})" "${expected}" "${debian}")
  list(APPEND debian_versions "${debian}")
endforeach()
# The cases are in build order (the last two equal but for the modified mark)
find_program(DPKG dpkg)
if(DPKG)
  list(LENGTH debian_versions count)
  math(EXPR last "${count} - 3")
  foreach(i RANGE 0 ${last})
    math(EXPR j "${i} + 1")
    list(GET debian_versions ${i} lower)
    list(GET debian_versions ${j} higher)
    execute_process(
      COMMAND "${DPKG}" --compare-versions "${lower}" lt "${higher}"
      RESULT_VARIABLE result
    )
    if(NOT result EQUAL 0)
      message(SEND_ERROR "dpkg does not order ${lower} before ${higher}")
    endif()
  endforeach()
endif()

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
