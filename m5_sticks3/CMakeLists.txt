cmake_minimum_required(VERSION 3.16)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Reuse the audited VQF implementation from the requested reference project.
set(EXTRA_COMPONENT_DIRS
    "${CMAKE_CURRENT_LIST_DIR}/../esp-idf-icm42688/components/third_party/vqf"
)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
set(M5_RELEASE_VERSION "1.1.2" CACHE STRING "StickS3 OTA version (major.minor.patch)")
if(NOT M5_RELEASE_VERSION MATCHES "^(0|[1-9][0-9]*)[.](0|[1-9][0-9]*)[.](0|[1-9][0-9]*)$")
    message(FATAL_ERROR "M5_RELEASE_VERSION must be a numeric major.minor.patch version")
endif()
string(LENGTH "${M5_RELEASE_VERSION}" version_length)
if(version_length GREATER 31)
    message(FATAL_ERROR "M5_RELEASE_VERSION must fit in the ESP image descriptor (31 characters)")
endif()
string(REPLACE "." ";" version_parts "${M5_RELEASE_VERSION}")
foreach(part IN LISTS version_parts)
    string(LENGTH "${part}" part_length)
    if(part_length GREATER 10 OR (part_length EQUAL 10 AND part STRGREATER "4294967295"))
        message(FATAL_ERROR "M5_RELEASE_VERSION fields must fit in 32 bits")
    endif()
endforeach()
set(PROJECT_VER "${M5_RELEASE_VERSION}")
project(m5_sticks3
        VERSION ${M5_RELEASE_VERSION}
        LANGUAGES C CXX)

