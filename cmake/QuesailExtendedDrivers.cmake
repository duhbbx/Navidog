option(QUESAIL_WITH_CLICKHOUSE "Build the official ClickHouse C++ adapter" OFF)
set(QUESAIL_FIREBIRD_ROOT "" CACHE PATH "Firebird 5 client SDK folder")
set(QUESAIL_DUCKDB_ROOT "" CACHE PATH "DuckDB official C SDK folder")
set(QUESAIL_IOTDB_ROOT "" CACHE PATH "Apache IoTDB C++ Session SDK prefix")
set(QUESAIL_CASSANDRA_ROOT "" CACHE PATH "Apache Cassandra C/C++ SDK prefix")
set(QUESAIL_IGNITE3_ROOT "" CACHE PATH "Installed Ignite 3 C++ SDK prefix")
set(QUESAIL_IGNITE3_HEADERS "" CACHE PATH "Ignite 3 modules/platforms/cpp source header directory")
set(QUESAIL_TDENGINE_ROOT "" CACHE PATH "TDengine WebSocket SDK header prefix")
set(QUESAIL_ZOOKEEPER_ROOT "" CACHE PATH "Apache ZooKeeper C client SDK folder")
set(QUESAIL_RDKAFKA_ROOT "" CACHE PATH "librdkafka C SDK CMake prefix")
set(QUESAIL_NATS_ROOT "" CACHE PATH "NATS C SDK CMake prefix")
set(QUESAIL_MONGOC_ROOT "" CACHE PATH "MongoDB official C SDK CMake prefix")
if(QUESAIL_WIN7 OR QUESAIL_HARMONYOS)
    return()
endif()

target_sources(quesail_core PRIVATE src/drivers/rocketmq.cpp src/core/rocketmq_commands.cpp)
target_compile_definitions(quesail_core PRIVATE QUESAIL_HAS_ROCKETMQ=1)

if(QUESAIL_FIREBIRD_ROOT)
    find_path(QUESAIL_FIREBIRD_INCLUDE ibase.h HINTS "${QUESAIL_FIREBIRD_ROOT}"
              PATH_SUFFIXES include include/firebird Headers NO_DEFAULT_PATH REQUIRED)
    find_library(QUESAIL_FIREBIRD_LIBRARY NAMES fbclient Firebird HINTS "${QUESAIL_FIREBIRD_ROOT}"
                 PATH_SUFFIXES lib Libraries NO_DEFAULT_PATH REQUIRED)
    set(quesail_firebird_link_library "${QUESAIL_FIREBIRD_LIBRARY}")
    if(APPLE AND EXISTS "${QUESAIL_FIREBIRD_ROOT}/Resources/plugins/libSrp.dylib")
        execute_process(COMMAND bash "${CMAKE_SOURCE_DIR}/scripts/stage-firebird-macos.sh"
                        "${QUESAIL_FIREBIRD_ROOT}/Resources" "${CMAKE_BINARY_DIR}/firebird"
                        COMMAND_ERROR_IS_FATAL ANY OUTPUT_QUIET)
        set(quesail_firebird_link_library "${CMAKE_BINARY_DIR}/firebird/lib/libfbclient.dylib")
        target_link_options(quesail_core INTERFACE
            "LINKER:-rpath,@executable_path/../Frameworks"
            "LINKER:-rpath,${CMAKE_BINARY_DIR}")
    endif()
    target_sources(quesail_core PRIVATE src/drivers/firebird.cpp)
    target_include_directories(quesail_core PRIVATE "${QUESAIL_FIREBIRD_INCLUDE}")
    target_link_libraries(quesail_core PRIVATE "${quesail_firebird_link_library}")
    target_compile_definitions(quesail_core PRIVATE QUESAIL_HAS_FIREBIRD=1)
endif()

if(QUESAIL_DUCKDB_ROOT)
    find_path(QUESAIL_DUCKDB_INCLUDE duckdb.h HINTS "${QUESAIL_DUCKDB_ROOT}" PATH_SUFFIXES include NO_DEFAULT_PATH REQUIRED)
    find_library(QUESAIL_DUCKDB_LIBRARY NAMES duckdb HINTS "${QUESAIL_DUCKDB_ROOT}" PATH_SUFFIXES lib NO_DEFAULT_PATH REQUIRED)
    target_sources(quesail_core PRIVATE src/drivers/duckdb.cpp)
    target_include_directories(quesail_core PRIVATE "${QUESAIL_DUCKDB_INCLUDE}")
    target_link_libraries(quesail_core PRIVATE "${QUESAIL_DUCKDB_LIBRARY}")
    target_compile_definitions(quesail_core PRIVATE QUESAIL_HAS_DUCKDB=1)
endif()

if(QUESAIL_MONGOC_ROOT)
    find_package(mongoc 2.0 CONFIG REQUIRED HINTS "${QUESAIL_MONGOC_ROOT}")
else()
    find_package(mongoc 2.0 CONFIG QUIET)
endif()
if(TARGET mongoc::shared)
    target_sources(quesail_core PRIVATE src/drivers/mongodb.cpp)
    target_link_libraries(quesail_core PRIVATE mongoc::shared)
    target_compile_definitions(quesail_core PRIVATE QUESAIL_HAS_MONGODB=1)
endif()

if(QUESAIL_IOTDB_ROOT)
    find_path(QUESAIL_IOTDB_INCLUDE SessionC.h HINTS "${QUESAIL_IOTDB_ROOT}"
              PATH_SUFFIXES include NO_DEFAULT_PATH REQUIRED)
    find_library(QUESAIL_IOTDB_LIBRARY NAMES iotdb_session HINTS "${QUESAIL_IOTDB_ROOT}"
                 PATH_SUFFIXES lib lib64 NO_DEFAULT_PATH REQUIRED)
    target_sources(quesail_core PRIVATE src/drivers/iotdb.cpp)
    target_include_directories(quesail_core SYSTEM PRIVATE "${QUESAIL_IOTDB_INCLUDE}")
    target_link_libraries(quesail_core PRIVATE "${QUESAIL_IOTDB_LIBRARY}")
    target_compile_definitions(quesail_core PRIVATE QUESAIL_HAS_IOTDB=1)
endif()

if(QUESAIL_CASSANDRA_ROOT)
    find_path(QUESAIL_CASSANDRA_INCLUDE cassandra.h HINTS "${QUESAIL_CASSANDRA_ROOT}"
              PATH_SUFFIXES include NO_DEFAULT_PATH REQUIRED)
    find_library(QUESAIL_CASSANDRA_LIBRARY NAMES cassandra HINTS "${QUESAIL_CASSANDRA_ROOT}"
                 PATH_SUFFIXES lib lib64 NO_DEFAULT_PATH REQUIRED)
    target_sources(quesail_core PRIVATE src/drivers/cassandra.cpp)
    target_include_directories(quesail_core SYSTEM PRIVATE "${QUESAIL_CASSANDRA_INCLUDE}")
    target_link_libraries(quesail_core PRIVATE "${QUESAIL_CASSANDRA_LIBRARY}")
    target_compile_definitions(quesail_core PRIVATE QUESAIL_HAS_CASSANDRA=1)
endif()

if(QUESAIL_IGNITE3_ROOT)
    find_path(QUESAIL_IGNITE3_INCLUDE ignite/client/ignite_client.h
              HINTS "${QUESAIL_IGNITE3_HEADERS}" "${QUESAIL_IGNITE3_ROOT}"
              PATH_SUFFIXES include NO_DEFAULT_PATH REQUIRED)
    find_library(QUESAIL_IGNITE3_LIBRARY NAMES ignite3-client HINTS "${QUESAIL_IGNITE3_ROOT}"
                 PATH_SUFFIXES lib NO_DEFAULT_PATH REQUIRED)
    target_sources(quesail_core PRIVATE src/drivers/ignite3.cpp)
    target_include_directories(quesail_core SYSTEM PRIVATE "${QUESAIL_IGNITE3_INCLUDE}"
                               "${QUESAIL_IGNITE3_INCLUDE}/ignite/common")
    target_link_libraries(quesail_core PRIVATE "${QUESAIL_IGNITE3_LIBRARY}")
    target_compile_definitions(quesail_core PRIVATE QUESAIL_HAS_IGNITE3=1)
endif()

if(QUESAIL_TDENGINE_ROOT)
    find_path(QUESAIL_TDENGINE_INCLUDE taosws.h HINTS "${QUESAIL_TDENGINE_ROOT}"
              PATH_SUFFIXES include NO_DEFAULT_PATH REQUIRED)
    target_sources(quesail_core PRIVATE src/drivers/tdengine.cpp)
    target_include_directories(quesail_core PRIVATE "${QUESAIL_TDENGINE_INCLUDE}")
    target_compile_definitions(quesail_core PRIVATE QUESAIL_HAS_TDENGINE=1)
endif()

if(QUESAIL_NATS_ROOT)
    find_package(OpenSSL REQUIRED)
    find_package(cnats 3.15 CONFIG REQUIRED HINTS "${QUESAIL_NATS_ROOT}")
    target_sources(quesail_core PRIVATE src/drivers/nats.cpp)
    if(TARGET cnats::nats_static)
        target_link_libraries(quesail_core PRIVATE cnats::nats_static)
    else()
        target_link_libraries(quesail_core PRIVATE cnats::nats)
    endif()
    target_compile_definitions(quesail_core PRIVATE QUESAIL_HAS_NATS=1)
endif()

if(QUESAIL_RDKAFKA_ROOT)
    find_package(RdKafka 2.8 CONFIG REQUIRED HINTS "${QUESAIL_RDKAFKA_ROOT}")
    target_sources(quesail_core PRIVATE src/drivers/kafka.cpp)
    target_link_libraries(quesail_core PRIVATE RdKafka::rdkafka)
    target_compile_definitions(quesail_core PRIVATE QUESAIL_HAS_KAFKA=1)
endif()

if(QUESAIL_ZOOKEEPER_ROOT)
    find_path(QUESAIL_ZOOKEEPER_INCLUDE zookeeper/zookeeper.h HINTS "${QUESAIL_ZOOKEEPER_ROOT}"
              PATH_SUFFIXES include NO_DEFAULT_PATH REQUIRED)
    find_library(QUESAIL_ZOOKEEPER_LIBRARY NAMES zookeeper_mt zookeeper HINTS "${QUESAIL_ZOOKEEPER_ROOT}"
                 PATH_SUFFIXES lib NO_DEFAULT_PATH REQUIRED)
    find_library(QUESAIL_ZOOKEEPER_HASHTABLE NAMES hashtable HINTS "${QUESAIL_ZOOKEEPER_ROOT}"
                 PATH_SUFFIXES lib NO_DEFAULT_PATH)
    find_package(Threads REQUIRED)
    target_sources(quesail_core PRIVATE src/drivers/zookeeper.cpp)
    target_include_directories(quesail_core PRIVATE "${QUESAIL_ZOOKEEPER_INCLUDE}")
    target_link_libraries(quesail_core PRIVATE "${QUESAIL_ZOOKEEPER_LIBRARY}" Threads::Threads)
    if(QUESAIL_ZOOKEEPER_HASHTABLE)
        target_link_libraries(quesail_core PRIVATE "${QUESAIL_ZOOKEEPER_HASHTABLE}")
    endif()
    target_compile_definitions(quesail_core PRIVATE QUESAIL_HAS_ZOOKEEPER=1)
endif()

if(QUESAIL_WITH_CLICKHOUSE)
    include(FetchContent)
    find_package(OpenSSL QUIET)
    set(WITH_OPENSSL ${OpenSSL_FOUND})
    set(BUILD_TESTS OFF)
    set(BUILD_BENCHMARK OFF)
    FetchContent_Declare(quesail_clickhouse
        URL https://codeload.github.com/ClickHouse/clickhouse-cpp/tar.gz/refs/tags/v2.6.2
        URL_HASH SHA256=bac497857759e991fa4e1638bccf936cb36d10ad79273695a570272cc4891428)
    FetchContent_MakeAvailable(quesail_clickhouse)
    target_sources(quesail_core PRIVATE src/drivers/clickhouse.cpp)
    target_link_libraries(quesail_core PRIVATE clickhouse-cpp-lib)
    target_compile_definitions(quesail_core PRIVATE QUESAIL_HAS_CLICKHOUSE=1)
    if(OpenSSL_FOUND)
        target_compile_definitions(quesail_core PRIVATE QUESAIL_CLICKHOUSE_TLS=1)
    endif()
endif()
