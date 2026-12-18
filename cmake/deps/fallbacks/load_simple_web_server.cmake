include("${CMAKE_CURRENT_LIST_DIR}/../simple_web_server.cmake")

function(kurlyk_resolve_simple_web_server)
    if(TARGET simple_web_server)
        kurlyk_validate_simple_web_server(simple_web_server)
        return()
    endif()

    if(KURLYK_SIMPLE_WEB_SERVER_SOURCE_DIR)
        set(source "${KURLYK_SIMPLE_WEB_SERVER_SOURCE_DIR}")
        if(NOT EXISTS "${source}/server_http.hpp")
            message(FATAL_ERROR "KURLYK_SIMPLE_WEB_SERVER_SOURCE_DIR must contain server_http.hpp")
        endif()
    else()
        set(source "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../../external/Simple-Web-Server")
    endif()

    if(NOT EXISTS "${source}/server_http.hpp")
        if(DEFINED KURLYK_ALLOW_DOWNLOADS AND NOT KURLYK_ALLOW_DOWNLOADS)
            message(FATAL_ERROR "Simple-Web-Server is unavailable and KURLYK_ALLOW_DOWNLOADS=OFF. Provide simple_web_server or KURLYK_SIMPLE_WEB_SERVER_SOURCE_DIR.")
        endif()
        include(FetchContent)
        FetchContent_Declare(simple_web_server
            GIT_REPOSITORY https://github.com/LimiNode/Simple-Web-Server.git
            GIT_TAG eff07fe0231add191e8433af38775153b958e426
        )
        FetchContent_GetProperties(simple_web_server)
        if(NOT simple_web_server_POPULATED)
            FetchContent_Populate(simple_web_server)
        endif()
        set(source "${simple_web_server_SOURCE_DIR}")
    endif()

    message(STATUS "Simple-Web-Server: using headers at ${source}")
    add_library(simple_web_server INTERFACE)
    target_include_directories(simple_web_server INTERFACE "${source}")
    if(KURLYK_USE_STANDALONE_ASIO)
        target_compile_definitions(simple_web_server INTERFACE ASIO_STANDALONE)
    endif()
    # Only package the checkout selected by this resolver. A parent target
    # supplies its own headers and may differ from an available submodule.
    set_property(TARGET simple_web_server PROPERTY KURLYK_SERVER_SOURCE_DIR "${source}")
endfunction()

function(load_simple_web_server target)
    kurlyk_resolve_simple_web_server()
    get_target_property(target_type ${target} TYPE)
    if(target_type STREQUAL "INTERFACE_LIBRARY")
        target_link_libraries(${target} INTERFACE simple_web_server)
    else()
        target_link_libraries(${target} PRIVATE simple_web_server)
    endif()
endfunction()
