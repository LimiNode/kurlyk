if(NOT DEFINED KURLYK_STAGE_DIR)
    message(FATAL_ERROR "KURLYK_STAGE_DIR must point to the install staging directory")
endif()

foreach(required_path IN ITEMS
    "${KURLYK_STAGE_DIR}/include/kurlyk.hpp"
    "${KURLYK_STAGE_DIR}/include/kurlyk/http/ProxyChecker.hpp"
    "${KURLYK_STAGE_DIR}/include/kurlyk/http/server/data.hpp"
    "${KURLYK_STAGE_DIR}/include/kurlyk/http/data/ProxyCheckOptions.hpp"
    "${KURLYK_STAGE_DIR}/include/kurlyk/http/data/ProxyCheckResult.hpp"
    "${KURLYK_STAGE_DIR}/include/kurlyk/types/ProxyConfig.hpp"
    "${KURLYK_STAGE_DIR}/include/kurlyk/utils/pkce.hpp"
    "${KURLYK_STAGE_DIR}/include/kurlyk/utils/base64_url.hpp"
    "${KURLYK_STAGE_DIR}/include/kurlyk/detail/simple_websocket_server_client.hpp"
    "${KURLYK_STAGE_DIR}/include/simple-websocket-server/client_ws.hpp"
    "${KURLYK_STAGE_DIR}/include/simple-websocket-server/client_wss.hpp"
    "${KURLYK_STAGE_DIR}/share/licenses/kurlyk/LICENSE"
    "${KURLYK_STAGE_DIR}/share/licenses/kurlyk/Simple-WebSocket-Server-LICENSE"
    "${KURLYK_STAGE_DIR}/lib/cmake/kurlyk/kurlykConfig.cmake"
    "${KURLYK_STAGE_DIR}/lib/cmake/kurlyk/kurlykConfigVersion.cmake"
    "${KURLYK_STAGE_DIR}/lib/cmake/kurlyk/kurlykTargets.cmake"
)
    if(NOT EXISTS "${required_path}")
        message(FATAL_ERROR "Required installed path is missing: ${required_path}")
    endif()
endforeach()

set(listener_export "${KURLYK_STAGE_DIR}/lib/cmake/kurlyk/kurlykHttpServerTargets.cmake")
foreach(listener_file IN ITEMS
    "include/kurlyk/http_server.hpp"
    "include/kurlyk/http/server/HttpServer.hpp"
    "include/kurlyk/http/server/backend/SimpleWeb/headers.hpp"
    "lib/cmake/kurlyk/kurlykValidateHttpProvider.cmake"
)
    if(EXISTS "${listener_export}" AND NOT EXISTS "${KURLYK_STAGE_DIR}/${listener_file}")
        message(FATAL_ERROR "Listener export is missing ${listener_file}")
    elseif(NOT EXISTS "${listener_export}" AND EXISTS "${KURLYK_STAGE_DIR}/${listener_file}")
        message(FATAL_ERROR "Disabled listener installed ${listener_file}")
    endif()
endforeach()

foreach(forbidden_path IN ITEMS
    "${KURLYK_STAGE_DIR}/include/.codebase-memory"
    "${KURLYK_STAGE_DIR}/include/AGENTS.md"
    "${KURLYK_STAGE_DIR}/include/kurlyk/third_party/simple-websocket-server"
    "${KURLYK_STAGE_DIR}/tests"
    "${KURLYK_STAGE_DIR}/examples"
    "${KURLYK_STAGE_DIR}/docs"
)
    if(EXISTS "${forbidden_path}")
        message(FATAL_ERROR "Internal project content was installed: ${forbidden_path}")
    endif()
endforeach()
