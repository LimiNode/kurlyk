function(load_curl target)
    if(TARGET CURL::libcurl)
        target_link_libraries(${target} INTERFACE CURL::libcurl)
        return()
    endif()
    if(NOT KURLYK_CURL_SHARED)
        message(FATAL_ERROR "Windows libcurl fallback supports only the shared snapshot. Provide CURL::libcurl for static linking.")
    endif()
    if(DEFINED KURLYK_ALLOW_DOWNLOADS AND NOT KURLYK_ALLOW_DOWNLOADS)
        message(FATAL_ERROR "libcurl fallback requires downloads but KURLYK_ALLOW_DOWNLOADS=OFF. Provide CURL::libcurl.")
    endif()

    include(CheckCXXSourceCompiles)
    check_cxx_source_compiles([=[
#if defined(_M_ARM64EC) || (!defined(_M_X64) && !defined(__x86_64__))
#error The curl snapshot targets x64 Windows
#endif
int main() { static_assert(sizeof(void*) == 8, "x64 pointer size"); }
]=] KURLYK_CURL_TARGET_X64)
    if(NOT KURLYK_CURL_TARGET_X64)
        message(FATAL_ERROR "Windows libcurl fallback requires an x64 compiler target. Provide CURL::libcurl for this architecture.")
    endif()

    include(FetchContent)
    FetchContent_Declare(curl_dep
        GIT_REPOSITORY https://github.com/LimiNode/curl-8.22.0_1-win64-mingw.git
        GIT_TAG 5a639c3fbe1c322a9048f4d54f66ba48f48a2d7d
    )
    FetchContent_GetProperties(curl_dep)
    if(NOT curl_dep_POPULATED)
        FetchContent_Populate(curl_dep)
    endif()

    foreach(path IN ITEMS include/curl/curl.h include/curl/curlver.h lib/libcurl.dll.a bin/libcurl-x64.dll)
        if(NOT EXISTS "${curl_dep_SOURCE_DIR}/${path}" OR IS_DIRECTORY "${curl_dep_SOURCE_DIR}/${path}")
            message(FATAL_ERROR "Windows libcurl snapshot is incomplete: missing ${path}")
        endif()
    endforeach()
    file(STRINGS "${curl_dep_SOURCE_DIR}/include/curl/curlver.h" curl_version
        REGEX "^#define LIBCURL_VERSION +\"8\\.22\\.0\"$")
    if(NOT curl_version)
        message(FATAL_ERROR "Windows libcurl snapshot requires version 8.22.0 headers.")
    endif()

    # Both Windows toolchains link against this snapshot's import archive.
    message(STATUS "CURL: using pinned Windows x64 shared fallback at ${curl_dep_SOURCE_DIR}")
    add_library(CURL::libcurl SHARED IMPORTED GLOBAL)
    set_target_properties(CURL::libcurl PROPERTIES
        IMPORTED_IMPLIB "${curl_dep_SOURCE_DIR}/lib/libcurl.dll.a"
        IMPORTED_LOCATION "${curl_dep_SOURCE_DIR}/bin/libcurl-x64.dll"
        INTERFACE_INCLUDE_DIRECTORIES "${curl_dep_SOURCE_DIR}/include"
    )
    target_link_libraries(${target} INTERFACE CURL::libcurl)
endfunction()
