project(test_tpch_probe)

add_definitions(-DDEV_MODE)

# Проба покрытия TPC-H на CPU-пути. Ничего не утверждает — пишет ответы в файлы; не ctest-тест.
# Источник — ~/dip-gpu/research/tpc-h/harness/otterbrix; в дерево otterbrix кладёт harness/install.sh.
add_executable(${PROJECT_NAME} EXCLUDE_FROM_ALL test_tpch_probe.cpp)

target_include_directories(${PROJECT_NAME} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/..)

target_link_libraries(
        ${PROJECT_NAME} PRIVATE

        cpp_otterbrix
        non_thread_scheduler

        otterbrix::log
        otterbrix::cursor
        otterbrix::session
        otterbrix::services
        otterbrix::planner
        otterbrix::locks

        spdlog::spdlog
        Catch2::Catch2WithMain
        absl::crc32c
        absl::int128
        actor-zeta::actor-zeta
        Boost::boost
        fmt::fmt
)
