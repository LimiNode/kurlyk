cmake_minimum_required(VERSION 3.21)

# Read the project declaration without configuring the network dependencies.
get_filename_component(root "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
file(READ "${root}/CMakeLists.txt" project_file)
if(NOT project_file MATCHES "(^|\n)[ \t]*project\\([ \t\r\n]*kurlyk[ \t\r\n]+VERSION[ \t\r\n]+([0-9]+\\.[0-9]+\\.[0-9]+)[ \t\r\n)]")
    message(FATAL_ERROR "Cannot read the Kurlyk project version from CMakeLists.txt")
endif()
set(version "${CMAKE_MATCH_2}")
if(NOT "${KURLYK_RELEASE_TAG}" STREQUAL "" AND NOT KURLYK_RELEASE_TAG STREQUAL "v${version}")
    message(FATAL_ERROR "Release tag '${KURLYK_RELEASE_TAG}' does not match project version v${version}")
endif()

set(ENV{KURLYK_DOC_VERSION} "${version}")
set(output "${CMAKE_CURRENT_BINARY_DIR}/build/docs")
set(index "${output}/html/index.html")
file(MAKE_DIRECTORY "${output}")
file(WRITE "${output}/Doxyfile.html"
    "@INCLUDE = Doxyfile\n"
    "OUTPUT_DIRECTORY = \"${output}\"\n"
    "GENERATE_LATEX = NO\n"
    "WARN_AS_ERROR = FAIL_ON_WARNINGS\n")

# A previous local build must not satisfy the check if HTML generation stops.
file(REMOVE "${index}")
execute_process(COMMAND doxygen "${output}/Doxyfile.html"
    WORKING_DIRECTORY "${root}" COMMAND_ERROR_IS_FATAL ANY)
file(READ "${index}" html)
string(FIND "${html}" "<span id=\"projectnumber\">&#160;${version}</span>" position)
if(position EQUAL -1)
    message(FATAL_ERROR "Missing Kurlyk ${version} in the project header of ${index}")
endif()
message(STATUS "Verified Kurlyk ${version} in ${index}")
