find_package(hiredis CONFIG REQUIRED)
find_package(PkgConfig REQUIRED)

pkg_check_modules(LIBPQXX REQUIRED libpqxx)


add_executable(corvus-unit-tests
  test_version.cpp
  test_health_handler.cpp
  test_health_probe.cpp
  test_blocking_executor.cpp
  test_metrics.cpp
  test_periodic_task.cpp
  test_router.cpp
  test_envelope.cpp
  test_jwt_validator.cpp
  test_api_key_validator.cpp
  test_authenticator.cpp
  test_pg_api_key_lookup.cpp
  test_rate_limiter.cpp
  test_request_size_limit.cpp
  test_request_id.cpp
  test_pg_pool.cpp
  test_migration_runner.cpp
  test_redis_connection.cpp
  test_cache_aside.cpp
  test_event.cpp
  test_event_consumer.cpp
  test_outbox_relay.cpp
  test_resource_model.cpp
  test_resource_events.cpp
  test_resource_repository.cpp
  test_cursor.cpp
  test_resource_service.cpp
  test_client_context.cpp
  test_resource_handler.cpp
)

target_include_directories(corvus-unit-tests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
)

target_link_libraries(corvus-unit-tests PRIVATE
  corvus-gateway
  corvus-api
  corvus-auth
  corvus-db
  corvus-eventbus
  corvus-resources
  GTest::gtest
  GTest::gtest_main
  GTest::gmock
  Drogon::Drogon
  hiredis::hiredis
  ${LIBPQXX_LIBRARIES}
)

target_compile_features(corvus-unit-tests PRIVATE cxx_std_20)

target_compile_definitions(corvus-unit-tests PRIVATE
  CORVUS_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)

include(GoogleTest)

gtest_add_tests(
  TARGET      corvus-unit-tests
  SOURCES     test_version.cpp
              test_health_handler.cpp
              test_health_probe.cpp
              test_blocking_executor.cpp
              test_metrics.cpp
              test_periodic_task.cpp
              test_router.cpp
              test_envelope.cpp
              test_jwt_validator.cpp
              test_api_key_validator.cpp
              test_authenticator.cpp
              test_pg_api_key_lookup.cpp
              test_rate_limiter.cpp
              test_request_size_limit.cpp
              test_request_id.cpp
              test_pg_pool.cpp
              test_migration_runner.cpp
              test_redis_connection.cpp
              test_cache_aside.cpp
              test_event.cpp
              test_event_consumer.cpp
              test_outbox_relay.cpp
              test_resource_model.cpp
              test_resource_events.cpp
              test_resource_repository.cpp
              test_cursor.cpp
              test_resource_service.cpp
              test_client_context.cpp
              test_resource_handler.cpp
)

# These temporarily change server-wide Redis settings (ACLs, requirepass),
# so they must never overlap another test under.
set_tests_properties(
  ApiKeyValidatorTest.RedisErrorReplyIsBackendErrorNotRejection
  ApiKeyValidatorTest.ValidatesAgainAfterRedisRecovers
  ApiKeyValidatorTest.AuthenticatesWithTheConfiguredPassword
  ApiKeyValidatorTest.MissingPasswordIsABackendErrorNotARejection
  ApiKeyValidatorTest.WrongPasswordFailsAtStartup
  ApiKeyValidatorTest.RedisOutageFallsBackToPostgres
  ApiKeyValidatorTest.RecoversWhenParkedConnectionsDie
  LiveMigrationTest.ConcurrentRunnersApplyEachMigrationOnce
  LiveMigrationTest.FailingMigrationLeavesNoPartialSchema
  LiveMigrationTest.FixedMigrationIsRetriedOnNextRun
  LiveMigrationTest.LockIsReleasedAfterAFailure
  LiveMigrationTest.RejectsFilesThatManageTheirOwnTransaction
  PROPERTIES RUN_SERIAL TRUE
)