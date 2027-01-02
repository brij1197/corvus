add_library(corvus-api STATIC
  api/envelope.cpp
  api/response.cpp
  api/request_id.cpp
)

target_include_directories(corvus-api PUBLIC
  ${CMAKE_SOURCE_DIR}/include
)

target_link_libraries(corvus-api PUBLIC
  Drogon::Drogon
)

target_compile_features(corvus-api PUBLIC cxx_std_20)

find_package(PkgConfig REQUIRED)
pkg_check_modules(LIBPQXX REQUIRED libpqxx)
find_package(hiredis CONFIG REQUIRED)

add_library(corvus-db STATIC
  db/pg_pool.cpp
  db/migration_runner.cpp
  db/redis_connection.cpp
  db/cache_aside.cpp
)

target_include_directories(corvus-db PUBLIC
  ${CMAKE_SOURCE_DIR}/include
  ${LIBPQXX_INCLUDE_DIRS}
)

target_link_libraries(corvus-db PUBLIC
  ${LIBPQXX_LIBRARIES}
  hiredis::hiredis
  Drogon::Drogon
)

target_compile_features(corvus-db PUBLIC cxx_std_20)

find_package(prometheus-cpp CONFIG REQUIRED)

add_library(corvus-metrics STATIC
  metrics/metrics.cpp
  metrics/periodic_task.cpp
)

target_include_directories(corvus-metrics PUBLIC
  ${CMAKE_SOURCE_DIR}/include
)

find_package(Threads REQUIRED)

target_link_libraries(corvus-metrics PUBLIC
  prometheus-cpp::core
  Threads::Threads
)

target_compile_features(corvus-metrics PUBLIC cxx_std_20)

add_library(corvus-gateway STATIC
  gateway/router.cpp
  gateway/health_handler.cpp
  gateway/health_probe.cpp
  gateway/blocking_executor.cpp
  gateway/offload.cpp
  gateway/metrics_middleware.cpp
  gateway/readiness_handler.cpp
  gateway/not_found_handler.cpp
  gateway/rate_limiter.cpp
  gateway/request_size_limit.cpp
  gateway/request_id_middleware.cpp
)

target_include_directories(corvus-gateway PUBLIC
  ${CMAKE_SOURCE_DIR}/include
)

target_link_libraries(corvus-gateway PUBLIC
  corvus-metrics
  corvus-api
  corvus-db
  Drogon::Drogon
)

target_compile_features(corvus-gateway PUBLIC cxx_std_20)


find_package(jwt-cpp CONFIG REQUIRED)
find_package(OpenSSL REQUIRED)

add_library(corvus-auth STATIC
  auth/jwt_validator.cpp
  auth/middleware.cpp
  auth/api_key_validator.cpp
  auth/pg_api_key_lookup.cpp
  auth/authenticator.cpp
  auth/client_context.cpp
)

target_include_directories(corvus-auth PUBLIC
  ${CMAKE_SOURCE_DIR}/include
)

target_link_libraries(corvus-auth PUBLIC
  corvus-api
  corvus-gateway
  corvus-db
  Drogon::Drogon
  jwt-cpp::jwt-cpp
  hiredis::hiredis
  OpenSSL::Crypto
)

target_compile_features(corvus-auth PUBLIC cxx_std_20)

find_package(nlohmann_json CONFIG REQUIRED)

add_library(corvus-eventbus STATIC
  eventbus/event.cpp
  eventbus/event_consumer.cpp
  eventbus/event_producer.cpp
  eventbus/outbox.cpp
  eventbus/outbox_relay.cpp
)

target_include_directories(corvus-eventbus PUBLIC
  ${CMAKE_SOURCE_DIR}/include
)

target_link_libraries(corvus-eventbus PUBLIC
  nlohmann_json::nlohmann_json
  corvus-db
)

target_compile_features(corvus-eventbus PUBLIC cxx_std_20)

add_library(corvus-resources STATIC
  resources/resource.cpp
  resources/resource_events.cpp
  resources/resource_repository.cpp
  resources/cursor.cpp
  resources/resource_service.cpp
  resources/resource_routes.cpp
  resources/resource_handler.cpp
)

target_include_directories(corvus-resources PUBLIC
  ${CMAKE_SOURCE_DIR}/include
  ${LIBPQXX_INCLUDE_DIRS}
)

target_link_libraries(corvus-resources PUBLIC
  nlohmann_json::nlohmann_json
  corvus-eventbus
  corvus-gateway
  corvus-db
  corvus-auth
  Drogon::Drogon
)

target_compile_features(corvus-resources PUBLIC cxx_std_20)


add_executable(corvus-core
  main.cpp
)

target_link_libraries(corvus-core PRIVATE
  corvus-eventbus
  corvus-gateway
  corvus-auth
  corvus-db
  corvus-resources
)

target_compile_features(corvus-core PRIVATE cxx_std_20)