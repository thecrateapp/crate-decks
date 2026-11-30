# Install script of the Debian package of Decks (cpack -G DEB), set as
# CPACK_INSTALL_SCRIPT by packaging/CPackConfig.cmake. It runs the debhelper
# tools that add what CPack does not: the copyright file, the changelog, the
# man page and the udev rule of the controllers.
#
# Every installed name is Decks' own, so that the package installs next to
# the upstream application's Debian and Ubuntu packages (F9.PR1):
# /usr/bin/crate-decks, /usr/share/crate-decks, /usr/share/doc/crate-decks,
# the man page crate-decks.1 and the udev rule
# 69-crate-decks-usb-uaccess.rules. CI installs both side by side
# (.github/workflows/crate-decks-build.yml). The inherited Debian files
# (packaging/debian/, packaging/CPackDebInstall.cmake) are not used.

find_program(CRATE_DEB_DH_PREP dh_prep)
if(NOT CRATE_DEB_DH_PREP)
  message(FATAL_ERROR "debhelper not found, required for cpack -G DEB")
endif()

set(CRATE_DEB_ROOT "${CPACK_TOPLEVEL_DIRECTORY}/${CPACK_PACKAGE_FILE_NAME}")
set(CRATE_DEB_DIR "${CRATE_DEB_ROOT}/debian")

# A temporary debian folder for debhelper; CPack writes the package's own
# control files
message(NOTICE "Creating temporary debian folder for debhelper")
file(REMOVE_RECURSE "${CRATE_DEB_DIR}")
file(
  COPY "${CPACK_DEBIAN_SOURCE_DIR}/packaging/deb/"
  DESTINATION "${CRATE_DEB_DIR}"
  PATTERN "*.cmake"
  EXCLUDE
  PATTERN "description.txt"
  EXCLUDE
)
configure_file("${CRATE_DEB_DIR}/control.in" "${CRATE_DEB_DIR}/control" @ONLY)
file(REMOVE "${CRATE_DEB_DIR}/control.in")

# The upstream rule under Decks' name: dh_installudev installs
# debian/<package>.<name>.udev as <priority>-<name>.rules
file(
  COPY_FILE
  "${CPACK_DEBIAN_SOURCE_DIR}/res/linux/mixxx-usb-uaccess.rules"
  "${CRATE_DEB_DIR}/crate-decks.crate-decks-usb-uaccess.udev"
)

string(TIMESTAMP CRATE_DEB_DATE "%a, %d %b %Y %H:%M:%S +0000" UTC)
file(
  WRITE
  "${CRATE_DEB_DIR}/changelog"
  "crate-decks (${CPACK_DEBIAN_PACKAGE_VERSION}-${CPACK_DEBIAN_PACKAGE_RELEASE}) unstable; urgency=medium\n"
  "\n"
  "  * Build of Decks ${CPACK_DEBIAN_PACKAGE_VERSION}.\n"
  "\n"
  " -- ${CPACK_PACKAGE_CONTACT}  ${CRATE_DEB_DATE}\n"
)

function(crate_run_dh dh_command)
  execute_process(
    COMMAND ${dh_command} ${ARGN} -P.
    WORKING_DIRECTORY "${CRATE_DEB_ROOT}"
    COMMAND_ERROR_IS_FATAL ANY
  )
endfunction()

# We don't need root, normally read as Rules-Requires-Root from debian/control
set(ENV{DEB_RULES_REQUIRES_ROOT} no)

crate_run_dh(dh_testdir)
crate_run_dh(dh_testroot)
crate_run_dh(dh_installdocs)
crate_run_dh(dh_installchangelogs)
crate_run_dh(dh_installman)
crate_run_dh(dh_installudev --name=crate-decks-usb-uaccess --priority=69)

file(REMOVE_RECURSE "${CRATE_DEB_DIR}")
