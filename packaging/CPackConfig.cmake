# unlike CMakeLists.txt this file is include at cpack time, once per generator after CPack has set CPACK_GENERATOR
# to the actual generator being used. It allows per-generator setting of CPACK_* variables at cpack time.
set(GIT_DESCRIBE "${CPACK_GIT_DESCRIBE}")
set(GIT_COMMIT_DATE ${CPACK_GIT_COMMIT_DATE})
set(CMAKE_CURRENT_SOURCE_DIR "${CPACK_SOURCE_DIR}")
list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake/modules")
include(GitInfo)

# Crate Decks: the packages carry the version of Crate Decks, computed like
# crate::buildVersion() (src/crate/appidentity.cpp) does for About and
# --version. GitInfo.cmake only describes the build with decks-vX.Y.Z tags, so
# it is the version of the tag or, without one, the product version
# (crate::kApplicationVersion) and the commit. The AppImage job of
# .github/workflows/crate-decks-build.yml checks that both agree.
file(
  STRINGS
  "${CMAKE_CURRENT_SOURCE_DIR}/src/crate/appidentity.h"
  CRATE_APPLICATION_VERSION
  REGEX "kApplicationVersion\\[\\] = \""
)
if(NOT CRATE_APPLICATION_VERSION MATCHES "= \"([^\"]+)\"")
  message(
    FATAL_ERROR
    "crate::kApplicationVersion not found in src/crate/appidentity.h"
  )
endif()
set(CRATE_APPLICATION_VERSION "${CMAKE_MATCH_1}")
if(GIT_DESCRIBE MATCHES "^decks-v(.+)$")
  set(PACKAGE_VERSION "${CMAKE_MATCH_1}")
elseif(GIT_DESCRIBE MATCHES "^([0-9a-f]+)(-modified)?$")
  set(
    PACKAGE_VERSION
    "${CRATE_APPLICATION_VERSION}-dev+g${CMAKE_MATCH_1}${CMAKE_MATCH_2}"
  )
else()
  set(PACKAGE_VERSION "${CRATE_APPLICATION_VERSION}-unknown")
endif()
set(
  CPACK_PACKAGE_FILE_NAME
  "crate-decks-${PACKAGE_VERSION}-${CPACK_SYSTEM_PROCESSOR}"
)
set(CPACK_SOURCE_PACKAGE_FILE_NAME "${CPACK_PACKAGE_FILE_NAME}-source")

# The upstream version must not contain hyphen
# . for normal versioning + for advance and ~ for decline the version
# dpkg --compare-versions 2.3~alpha~1234~g8163 lt 2.3~beta~1234~g8163 && echo true
# dpkg --compare-versions 2.3~beta~1234~g8163 lt 2.3.0 && echo true
# dpkg --compare-versions 2.3.0 lt 2.3.0+2345+g163  && echo true
# Crate Decks: the builds before a decks-vX.Y.Z tag ("-dev+g") come before the
# version too: 0.1.0~dev+g8163 < 0.1.0.
if(PACKAGE_VERSION MATCHES "^[0-9]+\\.[0-9]+[A-Za-z0-9.+~-]*$")
  if(PACKAGE_VERSION MATCHES "(alpha|beta|-dev\\+g)")
    string(REPLACE "-" "~" CPACK_DEBIAN_PACKAGE_VERSION "${PACKAGE_VERSION}")
  else()
    string(REPLACE "-g" "+g" CPACK_DEBIAN_PACKAGE_VERSION "${PACKAGE_VERSION}")
    string(
      REPLACE
      "-"
      "+r"
      CPACK_DEBIAN_PACKAGE_VERSION
      "${CPACK_DEBIAN_PACKAGE_VERSION}"
    )
  endif()
else()
  string(
    REPLACE
    "-"
    "~"
    CPACK_DEBIAN_PACKAGE_VERSION
    "${CRATE_APPLICATION_VERSION}"
  )
endif()

if(CPACK_GENERATOR STREQUAL "DEB")
  set(CPACK_INSTALL_SCRIPT ${CPACK_DEBIAN_INSTALL_SCRIPT})
endif()

if(CPACK_GENERATOR STREQUAL "External")
  if(DEB_SOURCEPKG OR DEB_UPLOAD_PPA OR DEB_BUILD)
    set(CPACK_EXTERNAL_ENABLE_STAGING true)
    set(CPACK_INSTALLED_DIRECTORIES "${CPACK_DEBIAN_SOURCE_DIR};/")
    set(CPACK_IGNORE_FILES "${CPACK_SOURCE_IGNORE_FILES}")
    set(CPACK_INSTALL_CMAKE_PROJECTS "")
    set(CPACK_EXTERNAL_PACKAGE_SCRIPT "${CPACK_DEBIAN_UPLOAD_PPA_SCRIPT}")
  endif()
endif()

if(CPACK_GENERATOR STREQUAL "AppImage")
  # The AppImage desktop file regenerates Exec= to "crate-decks" (it must refer
  # to the binary by basename only, as CPack matches it against an installed
  # file). It is named after the app id (CPACK_CRATE_APP_ID, CRATE_APP_ID in
  # CMakeLists.txt), like the installed one.
  set(CPACK_APPIMAGE_DESKTOP_FILE "${CPACK_CRATE_APP_ID}.desktop")
  # CPACK_PACKAGE_ICON must be the bare file name of an installed icon matching
  # the Icon= key in the desktop file (the app id).
  set(CPACK_PACKAGE_ICON "${CPACK_CRATE_APP_ID}.png")
endif()

if(CPACK_GENERATOR STREQUAL "DragNDrop")
  # Crate Decks: the DMG opens as "Decks", with the bundle's icon
  # (CPACK_CRATE_MACOS_ICNS, made from the Decks icons in CMakeLists.txt) and
  # the link to /Applications that DragNDrop adds.
  set(CPACK_DMG_VOLUME_NAME "Decks")
  set(CPACK_PACKAGE_ICON "${CPACK_CRATE_MACOS_ICNS}")
  # No licence agreement to accept on opening: CMake < 3.23 made one of
  # CPACK_RESOURCE_FILE_LICENSE, which opens with Mixxx's name and stops a
  # scripted hdiutil attach. The GPL asks for no agreement; the licences are
  # in the bundle (Contents/Resources/licenses).
  unset(CPACK_RESOURCE_FILE_LICENSE)
  set(CPACK_DMG_SLA_USE_RESOURCE_FILE_LICENSE OFF)
endif()
