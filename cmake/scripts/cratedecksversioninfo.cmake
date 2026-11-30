# Crate Decks: writes OUTPUT_FILE from INPUT_FILE (src/crate/decks.rc.include.in)
# with the version of the build, for the version information of
# crate-decks.exe (src/crate/decks.rc). Run at build time, like gitinfo.cmake,
# so that the version follows the commit without configuring again.
# configure_file() only writes the file when it changes.
cmake_minimum_required(VERSION 3.22)
list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake/modules")
include(GitInfo)
include(CrateDecksVersion)

crate_decks_product_version("${CMAKE_CURRENT_SOURCE_DIR}" product_version)
crate_decks_version("${GIT_DESCRIBE}" "${product_version}" DECKS_VERSION)
crate_decks_numeric_version("${DECKS_VERSION}" numeric_version)
# The resource takes four numbers separated by commas
string(REPLACE "." "," DECKS_FILEVERSION "${numeric_version}")
if(NOT numeric_version MATCHES "^[0-9]+\\.[0-9]+\\.[0-9]+\\.[0-9]+$")
  string(APPEND DECKS_FILEVERSION ",0")
endif()
set(DECKS_COPYRIGHT_YEAR "${GIT_COMMIT_YEAR}")
if(NOT DECKS_COPYRIGHT_YEAR)
  string(TIMESTAMP DECKS_COPYRIGHT_YEAR "%Y" UTC)
endif()
# A version with a suffix (-dev, -beta, commits after a tag) is not a release
if(DECKS_VERSION MATCHES "^[0-9]+\\.[0-9]+\\.[0-9]+$")
  set(DECKS_PRERELEASE 0)
else()
  set(DECKS_PRERELEASE VS_FF_PRERELEASE)
endif()
if(DECKS_VERSION MATCHES "-modified$")
  set(DECKS_PATCHED VS_FF_PATCHED)
else()
  set(DECKS_PATCHED 0)
endif()
message(
  STATUS
  "Decks version information: ${DECKS_VERSION} (${DECKS_FILEVERSION})"
)
configure_file("${INPUT_FILE}" "${OUTPUT_FILE}" @ONLY)
