# Helper of decksversiontest.cmake: crate_decks_numeric_version(VERSION) in a
# process of its own, to check that it fails on the versions it rejects.
list(APPEND CMAKE_MODULE_PATH "${SOURCE_DIR}/cmake/modules")
include(CrateDecksVersion)
crate_decks_numeric_version("${VERSION}" numeric)
message(STATUS "${numeric}")
