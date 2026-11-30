# Crate Decks: the version of a Decks build, for the package names. It is
# computed like crate::buildVersion() (src/crate/appidentity.cpp), which About
# and --version show. Test:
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
