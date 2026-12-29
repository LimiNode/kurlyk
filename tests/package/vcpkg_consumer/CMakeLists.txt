cmake_minimum_required(VERSION 3.21)
project(kurlyk_vcpkg_consumer LANGUAGES CXX)

find_package(kurlyk 1.2.1 EXACT CONFIG REQUIRED)

# vcpkg moves the export to share/kurlyk. Both the generated target and the
# WebSocket include bridge must resolve within the relocated triplet.
set(prefix "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}")
if(NOT kurlyk_DIR STREQUAL "${prefix}/share/kurlyk")
    message(FATAL_ERROR "Unexpected Kurlyk package directory: ${kurlyk_DIR}")
endif()
foreach(target IN ITEMS kurlyk::kurlyk simple_ws_server)
    get_target_property(includes ${target} INTERFACE_INCLUDE_DIRECTORIES)
    if(NOT "${prefix}/include" IN_LIST includes)
        message(FATAL_ERROR "Incorrect installed include path for ${target}: ${includes}")
    endif()
endforeach()

if(TARGET kurlyk::http_server OR kurlyk_http_server_FOUND)
    message(FATAL_ERROR "The client port unexpectedly exports the HTTP listener")
endif()
foreach(path IN ITEMS debug/include/kurlyk.hpp debug/share/kurlyk lib/cmake/kurlyk
                      include/kurlyk/http_server.hpp share/kurlyk/kurlykHttpServerTargets.cmake)
    if(EXISTS "${prefix}/${path}")
        message(FATAL_ERROR "Unexpected installed path: ${path}")
    endif()
endforeach()

file(READ "${kurlyk_DIR}/copyright" notices)
foreach(author IN ITEMS "Yaroslav" "Ole Christian Eidheim")
    if(NOT notices MATCHES "${author}")
        message(FATAL_ERROR "Missing copyright notice for ${author}")
    endif()
endforeach()

enable_testing()
foreach(sample IN ITEMS consumer installed_sws)
    add_executable(${sample} "../${sample}/main.cpp")
    target_link_libraries(${sample} PRIVATE kurlyk::kurlyk)
    add_test(NAME ${sample} COMMAND ${sample})
endforeach()
