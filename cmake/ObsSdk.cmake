set(OBS_SOURCE_DIR "" CACHE PATH "OBS source tree (headers only)")
set(OBS_IMPORT_DIR "" CACHE PATH "Directory containing obs.lib and obs-frontend-api.lib")

# A packaged OBS SDK works too. The Windows setup script uses headers and import
# libraries from the installed OBS, so building OBS itself is unnecessary.
if(WIN32 AND OBS_SOURCE_DIR AND OBS_IMPORT_DIR)
  file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/obs-config")
  file(WRITE "${CMAKE_BINARY_DIR}/obs-config/obsconfig.h"
    "#pragma once\n#define OBS_VERSION \"32.2.2\"\n#define OBS_DATA_PATH \"\"\n#define OBS_PLUGIN_PATH \"\"\n#define OBS_PLUGIN_DESTINATION \"\"\n#define OBS_RELEASE_CANDIDATE 0\n#define OBS_BETA 0\n")
  add_library(OBS::libobs SHARED IMPORTED)
  set_target_properties(OBS::libobs PROPERTIES
    IMPORTED_IMPLIB "${OBS_IMPORT_DIR}/obs.lib"
    INTERFACE_INCLUDE_DIRECTORIES "${OBS_SOURCE_DIR}/libobs;${CMAKE_BINARY_DIR}/obs-config")
  add_library(OBS::obs-frontend-api SHARED IMPORTED)
  set_target_properties(OBS::obs-frontend-api PROPERTIES
    IMPORTED_IMPLIB "${OBS_IMPORT_DIR}/obs-frontend-api.lib"
    INTERFACE_INCLUDE_DIRECTORIES "${OBS_SOURCE_DIR}/frontend/api")
else()
  find_package(libobs CONFIG REQUIRED)
  find_package(obs-frontend-api CONFIG REQUIRED)
endif()
