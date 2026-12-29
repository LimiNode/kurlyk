vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO LimiNode/kurlyk
    REF "v${VERSION}"
    SHA512 a0ba16913c3f0026cd358e81a8c0ad6ae54532ed1bf9a59376fc3f95102ba02e02adeff42c0a78f20d726151844e9bd571c093cf29469029e01d383440c70255
)

# GitHub release archives omit submodules. Match the release's gitlink so
# Kurlyk installs the tested WebSocket headers and its generated include bridge.
vcpkg_from_github(
    OUT_SOURCE_PATH SIMPLE_WS_SOURCE_PATH
    REPO LimiNode/Simple-WebSocket-Server
    REF de7cb7c39edd6b4178adcc3f5f17d219720b3cdb
    SHA512 543cd182071cb1018cf77c4d2bd9ca1c1a7651410dcc6b5a303a69a6ec7a762d449344c35778555ae5ea8853355b1a0f7a9611ca13f49a15bb4c4a4d71abec8b
)
file(COPY "${SIMPLE_WS_SOURCE_PATH}/"
     DESTINATION "${SOURCE_PATH}/external/Simple-WebSocket-Server")

vcpkg_cmake_configure(
    SOURCE_PATH "${SOURCE_PATH}"
    OPTIONS
        -DKURLYK_ALLOW_DOWNLOADS=OFF
        -DKURLYK_BUILD_EXAMPLES=OFF
        -DKURLYK_HTTP_SERVER_SUPPORT=OFF
        -DKURLYK_USE_BUNDLED_SIMPLE_WS_SERVER=ON
        -DKURLYK_USE_FALLBACK_ASIO=OFF
        -DKURLYK_USE_FALLBACK_CURL=OFF
        -DKURLYK_USE_FALLBACK_OPENSSL=OFF
        -DKURLYK_USE_FALLBACK_SIMPLE_WS_SERVER=OFF
)

vcpkg_cmake_install()
vcpkg_cmake_config_fixup(CONFIG_PATH lib/cmake/kurlyk)

file(INSTALL
    "${CMAKE_CURRENT_LIST_DIR}/usage"
    DESTINATION "${CURRENT_PACKAGES_DIR}/share/${PORT}"
)

# Use the installed filenames so the two MIT notices have distinct labels.
vcpkg_install_copyright(
    FILE_LIST
        "${CURRENT_PACKAGES_DIR}/share/licenses/kurlyk/LICENSE"
        "${CURRENT_PACKAGES_DIR}/share/licenses/kurlyk/Simple-WebSocket-Server-LICENSE"
)

# Both configurations use the same headers, fixed-up export and copyright.
file(REMOVE_RECURSE
    "${CURRENT_PACKAGES_DIR}/debug"
    "${CURRENT_PACKAGES_DIR}/lib"
    "${CURRENT_PACKAGES_DIR}/share/licenses"
)
