
# ========== ---------- ---------- ---------- ==========
#                          NET
# ========== ---------- ---------- ---------- ==========

add_executable(
  http-timeout-test
  http_timeout_test.cpp
)

target_include_directories(
  http-timeout-test
  PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../src
)

target_link_libraries(
  http-timeout-test
  PRIVATE
    felis::net
    Threads::Threads
)

add_test(NAME http-timeout COMMAND http-timeout-test)

add_executable(
  http-headers-test
  http_headers_test.cpp
)

target_include_directories(
  http-headers-test
  PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../src
)

target_link_libraries(
  http-headers-test
  PRIVATE
    felis::net
    Threads::Threads
)

add_test(NAME http-headers COMMAND http-headers-test)


# ========== ---------- ---------- ---------- ==========
#                          JSON
# ========== ---------- ---------- ---------- ==========

add_executable(
  json-test
  json_test.cpp
)

target_link_libraries(
  json-test
  PRIVATE
    felis::common
)

add_test(NAME json COMMAND json-test)


# ========== ---------- ---------- ---------- ==========
#                          LOG
# ========== ---------- ---------- ---------- ==========

find_package(Threads REQUIRED)

add_executable(
  log-callbacks-test
  log_callbacks_test.cpp
)

target_link_libraries(
  log-callbacks-test
  PRIVATE
    felis::common
    Threads::Threads
)

add_test(NAME log-callbacks COMMAND log-callbacks-test)


# ========== ---------- ---------- ---------- ==========
#                         SQLITE
# ========== ---------- ---------- ---------- ==========

if(FELIS_BUILD_SQLITE3)
  add_executable(
    sqlite-crypto-test
    sqlite_crypto_test.cpp
  )

  target_link_libraries(
    sqlite-crypto-test
    PRIVATE
      felis::sqlite3
      Threads::Threads
  )

  add_test(NAME sqlite-crypto COMMAND sqlite-crypto-test)
endif()
