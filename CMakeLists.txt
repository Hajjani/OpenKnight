cmake_minimum_required(VERSION 3.16)
project(OpenKnight VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

find_package(Threads REQUIRED)

add_library(openknight_core STATIC
  src/engine/uci_engine.cpp
  src/engine/rules.cpp
  src/engine/engine_service.cpp
  src/style/features.cpp
  src/style/model.cpp
  src/data/dataset.cpp
  src/data/chesscom.cpp
  src/app/analysis.cpp
  src/app/store.cpp
  src/app/game.cpp
  src/server/jobs.cpp
)
target_include_directories(openknight_core PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/src
  ${CMAKE_CURRENT_SOURCE_DIR}/third_party
)
target_compile_options(openknight_core PRIVATE -Wall -Wextra)
target_link_libraries(openknight_core PUBLIC Threads::Threads)

add_executable(openknight-server
  src/server/main.cpp
  src/server/api.cpp
  src/server/api_training.cpp
)
target_compile_options(openknight-server PRIVATE -Wall -Wextra)
target_link_libraries(openknight-server PRIVATE openknight_core)

add_executable(openknight-samplegen src/tools/sample_gen.cpp)
target_compile_options(openknight-samplegen PRIVATE -Wall -Wextra)
target_link_libraries(openknight-samplegen PRIVATE openknight_core)

enable_testing()
add_executable(openknight_tests
  tests/test_main.cpp
  tests/unit_tests.cpp
)
target_compile_definitions(openknight_tests PRIVATE OPENKNIGHT_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_options(openknight_tests PRIVATE -Wall -Wextra)
target_link_libraries(openknight_tests PRIVATE openknight_core)
add_test(NAME unit COMMAND openknight_tests)

find_package(Python3 COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
  add_test(NAME integration
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration_test.py
            --server $<TARGET_FILE:openknight-server>
            --root ${CMAKE_CURRENT_SOURCE_DIR}
  )
  set_tests_properties(integration PROPERTIES TIMEOUT 420)
endif()
