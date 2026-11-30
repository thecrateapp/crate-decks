# Crate Decks: the version of a Decks build, for the package names and the
# Windows version information. It is computed like crate::buildVersion()
# (src/crate/appidentity.cpp), which About and --version show. Test:
# src/test/crate/decksversiontest.cmake (ctest CrateDecksVersion).

# The product version, crate::kApplicationVersion in
# <source_dir>/src/crate/appidentity.h.
function(crate_decks_product_version source_dir out_var)
  file(
    STRINGS
    "${source_dir}/src/crate/appidentity.h"
    product_version
    REGEX "kApplicationVersion\\[\\] = \""
  )
  if(NOT product_version MATCHES "= \"([^\"]+)\"")
    message(
      FATAL_ERROR
      "crate::kApplicationVersion not found in ${source_dir}/src/crate/appidentity.h"
    )
  endif()
  set(${out_var} "${CMAKE_MATCH_1}" PARENT_SCOPE)
endfunction()

# The version of the build that `git describe` (GitInfo.cmake, which only
# looks at decks-vX.Y.Z tags) describes:
# - from a tag, the version of the tag: "0.1.0", or "0.1.0-5-g<hash>" five
#   commits after it;
# - without one, the product version and the commit: "0.1.0-dev+g<hash>";
# - if unknown, "0.1.0-unknown".
# "-modified" marks a modified work tree.
function(crate_decks_version git_describe product_version out_var)
  if(git_describe MATCHES "^decks-v(.+)$")
    set(version "${CMAKE_MATCH_1}")
  elseif(git_describe MATCHES "^([0-9a-f]+)(-modified)?$")
    set(version "${product_version}-dev+g${CMAKE_MATCH_1}${CMAKE_MATCH_2}")
  else()
    set(version "${product_version}-unknown")
  endif()
  set(${out_var} "${version}" PARENT_SCOPE)
endfunction()

# The numeric form of `version` (crate_decks_version()) for Windows: the
# ProductVersion of the MSI and the version resource of the executable.
# "X.Y.Z", or "X.Y.Z.N" for N commits after the tag of X.Y.Z. Windows
# Installer compares only X.Y.Z, so every build between two tags upgrades
# the previous one in place (MajorUpgrade with AllowSameVersionUpgrades in
# CPack's template). It fails when the version is not numeric or does not
# fit (X and Y up to 255, Z and N up to 65535).
function(crate_decks_numeric_version version out_var)
  if(NOT version MATCHES "^([0-9]+)\\.([0-9]+)\\.([0-9]+)")
    message(FATAL_ERROR "Decks version ${version} is not X.Y.Z")
  endif()
  set(major "${CMAKE_MATCH_1}")
  set(minor "${CMAKE_MATCH_2}")
  set(patch "${CMAKE_MATCH_3}")
  set(numeric "${major}.${minor}.${patch}")
  set(count "")
  # Commits after a tag, also after a prerelease tag ("1.0.0-beta-5-g<hash>")
  if(
    version
      MATCHES
      "^[0-9]+\\.[0-9]+\\.[0-9]+(-[A-Za-z][0-9A-Za-z.]*)?-([0-9]+)-g[0-9a-f]+"
  )
    set(count "${CMAKE_MATCH_2}")
    string(APPEND numeric ".${count}")
  endif()
  if(major GREATER 255 OR minor GREATER 255 OR patch GREATER 65535)
    message(
      FATAL_ERROR
      "Decks version ${version} does not fit a Windows Installer version"
    )
  endif()
  if(count AND count GREATER 65535)
    message(
      FATAL_ERROR
      "Decks version ${version} does not fit a Windows Installer version"
    )
  endif()
  set(${out_var} "${numeric}" PARENT_SCOPE)
endfunction()

# The version of the .deb for `version` (crate_decks_version()), so that dpkg
# orders the builds as they come: "~" sorts before the end of a version and
# "+" after it.
# - "1.0.0-beta" -> "1.0.0~beta": a prerelease comes before its version;
# - "-dev+g<hash>" and "-unknown" -> "~dev+g<hash>", "~unknown": a build
#   before its tag comes before it;
# - "-5-g<hash>" -> "+r5+g<hash>": commits after a tag come after it;
# - "-modified" -> "+modified".
function(crate_decks_debian_version version out_var)
  if(
    NOT
      version
        MATCHES
        "^([0-9]+\\.[0-9]+\\.[0-9]+)(-([A-Za-z][0-9A-Za-z.]*))?(.*)$"
  )
    message(FATAL_ERROR "Decks version ${version} is not X.Y.Z")
  endif()
  set(core "${CMAKE_MATCH_1}")
  set(pre "${CMAKE_MATCH_3}")
  set(rest "${CMAKE_MATCH_4}")
  # "dev+g<hash>" and "unknown" are no prerelease names
  if(pre STREQUAL "dev" OR pre STREQUAL "unknown")
    set(rest "-${pre}${rest}")
    set(pre "")
  endif()
  set(debian "${core}")
  if(pre)
    string(APPEND debian "~${pre}")
  endif()
  if(rest MATCHES "^-([0-9]+)-g([0-9a-f]+)(.*)$")
    string(APPEND debian "+r${CMAKE_MATCH_1}+g${CMAKE_MATCH_2}")
    set(rest "${CMAKE_MATCH_3}")
  elseif(rest MATCHES "^-(dev\\+g[0-9a-f]+|unknown)(.*)$")
    string(APPEND debian "~${CMAKE_MATCH_1}")
    set(rest "${CMAKE_MATCH_2}")
  endif()
  if(rest STREQUAL "-modified")
    string(APPEND debian "+modified")
  elseif(rest)
    message(
      FATAL_ERROR
      "Decks version ${version} has an unknown suffix ${rest}"
    )
  endif()
  set(${out_var} "${debian}" PARENT_SCOPE)
endfunction()
