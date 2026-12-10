#
# cmake include to be used for config generator based projects.
#
# Configuration packages for servers can have a very simple CMakeLists.txt like this:
#
#   PROJECT(exampleserver-config NONE)
#   cmake_minimum_required(VERSION 3.14)
#
#   # Note: Always keep MAJOR_VERSION and MINOR_VERSION identical to the server version. Count only the patch separately.
#   set(${PROJECT_NAME}_MAJOR_VERSION 01)
#   set(${PROJECT_NAME}_MINOR_VERSION 00)
#   set(${PROJECT_NAME}_PATCH_VERSION 00)
#   include(cmake/set_version_numbers.cmake)
#
#   include(cmake/config_generator_project.cmake)
#
cmake_minimum_required(VERSION 3.14)

list(APPEND CMAKE_MODULE_PATH ${CMAKE_SOURCE_DIR}/cmake/Modules)

find_package(ConfigGenerator 03.00 REQUIRED)
list(APPEND CMAKE_MODULE_PATH ${ConfigGenerator_DIR}/shared)


set(DESTDIR share/ConfigGenerator-${PROJECT_NAME}-${${PROJECT_NAME}_MAJOR_VERSION}-${${PROJECT_NAME}_MINOR_VERSION})

# find all server type directories in our source directory and copy them to the build directory
file(GLOB hostlists RELATIVE ${PROJECT_SOURCE_DIR} */hostlist)
foreach(hostlist ${hostlists})
  string(REPLACE "/hostlist" "" servertype "${hostlist}")
  # FOLLOW_SYMLINK_CHAIN is necessary to allow symlinks to git-submodules. This is used to create
  # "derived" configurations which reuse some files from their base configuration (example: configs for
  # different control systems)
  file(COPY "${PROJECT_SOURCE_DIR}/${servertype}" DESTINATION "${PROJECT_BINARY_DIR}" FOLLOW_SYMLINK_CHAIN)
  list(APPEND servertypes "${servertype}")
endforeach()

# prepare a configure script which knows the version of config generator to call
configure_file(${PROJECT_SOURCE_DIR}/cmake/ConfigGenerator_configureThisHost.sh.in ${PROJECT_BINARY_DIR}/configureThisHost.sh @ONLY)

# prepare the config generator entry point of this project
configure_file(${CMAKE_CURRENT_LIST_DIR}/ConfigGenerator_config.sh.in ${PROJECT_BINARY_DIR}/config @ONLY)


# install server types (scripts are installed by upstream config generator project)
foreach(servertype ${servertypes})
  install(DIRECTORY "${PROJECT_BINARY_DIR}/${servertype}/settings" DESTINATION "${DESTDIR}/${servertype}")
  install(DIRECTORY "${PROJECT_BINARY_DIR}/${servertype}/templates" DESTINATION "${DESTDIR}/${servertype}" USE_SOURCE_PERMISSIONS)
  file(GLOB thefiles LIST_DIRECTORIES no "${PROJECT_BINARY_DIR}/${servertype}/*")
  install(FILES ${thefiles} DESTINATION "${DESTDIR}/${servertype}")
endforeach()

install(PROGRAMS ${PROJECT_BINARY_DIR}/configureThisHost.sh DESTINATION "${DESTDIR}" )
install(PROGRAMS ${PROJECT_BINARY_DIR}/config DESTINATION "${DESTDIR}" )
