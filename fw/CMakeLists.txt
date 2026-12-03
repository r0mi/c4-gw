cmake_minimum_required(VERSION 3.16)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)

# Version shown in /status: only firmware tags count (hw-revX tags live in the same repo).
# Without git (e.g. a source archive) PROJECT_VER stays unset and ESP-IDF falls back to "1".
execute_process(COMMAND git describe --always --tags --dirty --match "fw-v*"
                WORKING_DIRECTORY ${CMAKE_CURRENT_LIST_DIR}
                OUTPUT_VARIABLE PROJECT_VER OUTPUT_STRIP_TRAILING_WHITESPACE
                ERROR_QUIET)
if(PROJECT_VER)
    string(REGEX REPLACE "^fw-" "" PROJECT_VER "${PROJECT_VER}")   # tag fw-v1.2 -> version v1.2
else()
    unset(PROJECT_VER)
endif()

project(c4gw)
