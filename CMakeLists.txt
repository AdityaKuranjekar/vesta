cmake_minimum_required(VERSION 3.28)
project(vesta LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

option(VESTA_ASAN "AddressSanitizer + UBSan" OFF)
option(VESTA_TSAN "ThreadSanitizer" OFF)
option(VESTA_FUZZ "libFuzzer + ASan + UBSan instrumentation" OFF)
option(VESTA_TEST_OMIT_SYNC "Negative control: omit the batch sync" OFF)

if(VESTA_ASAN AND VESTA_TSAN)
  message(FATAL_ERROR "VESTA_ASAN and VESTA_TSAN are mutually exclusive")
endif()

if(VESTA_ASAN)
  add_compile_options(-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -g)
  add_link_options(-fsanitize=address,undefined)
endif()
if(VESTA_TSAN)
  add_compile_options(-fsanitize=thread -fno-omit-frame-pointer -g)
  add_link_options(-fsanitize=thread)
endif()
if(VESTA_FUZZ)
  add_compile_options(-fsanitize=fuzzer-no-link,address,undefined -fno-omit-frame-pointer -g)
  add_link_options(-fsanitize=address,undefined)
endif()

include(cmake/deps.cmake)

if(VESTA_TEST_OMIT_SYNC)
  add_compile_definitions(VESTA_TEST_OMIT_SYNC=1)
else()
  add_compile_definitions(VESTA_TEST_OMIT_SYNC=0)
endif()

add_library(vesta_warnings INTERFACE)
target_compile_options(vesta_warnings INTERFACE -Wall -Wextra -Wpedantic -Werror)

include(cmake/vesta_lib.cmake)

foreach(lib fs wal storage session net cache metrics)
  vesta_add_lib(${lib})
endforeach()

target_sources(vesta_storage PUBLIC FILE_SET CXX_MODULES FILES src/storage/gc.cpp)

target_link_libraries(vesta_wal PUBLIC vesta_fs Crc32c::crc32c)
get_target_property(session_sources vesta_session SOURCES)
list(REMOVE_ITEM session_sources "${PROJECT_SOURCE_DIR}/src/session/model.cpp")
set_property(TARGET vesta_session PROPERTY SOURCES ${session_sources})

set(vesta_json_sources
    "${PROJECT_SOURCE_DIR}/src/net/base64.cpp"
    "${PROJECT_SOURCE_DIR}/src/net/json.cpp")
get_target_property(net_sources vesta_net SOURCES)
list(REMOVE_ITEM net_sources ${vesta_json_sources})
set_property(TARGET vesta_net PROPERTY SOURCES ${net_sources})
add_library(vesta_json STATIC ${vesta_json_sources})
target_include_directories(vesta_json PUBLIC ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(vesta_json PRIVATE vesta_warnings)
target_link_libraries(vesta_storage PUBLIC vesta_wal vesta_fs PRIVATE vesta_json OpenSSL::Crypto)
target_link_libraries(vesta_session PUBLIC vesta_storage PRIVATE vesta_json)
target_link_libraries(vesta_cache PUBLIC vesta_storage)
target_link_libraries(vesta_net PUBLIC vesta_session vesta_cache vesta_metrics vesta_json asio::asio OpenSSL::SSL OpenSSL::Crypto)

add_executable(vestad apps/vestad/main.cpp apps/vestad/config.cpp)
target_include_directories(vestad PRIVATE src)
target_link_libraries(vestad PRIVATE vesta_warnings vesta_net vesta_cache vesta_storage vesta_session vesta_wal vesta_fs vesta_metrics Threads::Threads)

add_executable(vestactl apps/vestactl/main.cpp)
target_link_libraries(vestactl PRIVATE vesta_warnings vesta_net vesta_storage vesta_wal vesta_fs Threads::Threads)

enable_testing()
add_subdirectory(tests)
add_subdirectory(benchmarks)
add_subdirectory(examples)
