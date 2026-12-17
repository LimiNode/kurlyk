# Include after registering the tests in each loopback suite. Inherited
# NO_PROXY can also bypass an explicit CONNECT proxy. Tests that exercise
# environment proxies set their own loopback address in the child process.
get_property(loopback_tests DIRECTORY PROPERTY TESTS)
set_property(TEST ${loopback_tests} APPEND PROPERTY ENVIRONMENT
    "http_proxy=" "HTTP_PROXY=" "https_proxy=" "HTTPS_PROXY="
    "all_proxy=" "ALL_PROXY=" "no_proxy=" "NO_PROXY=")
unset(loopback_tests)
