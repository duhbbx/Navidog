option(NAVIDOG_WITH_CLICKHOUSE "Build the official ClickHouse C++ adapter" OFF)
set(NAVIDOG_FIREBIRD_ROOT "" CACHE PATH "Firebird 5 client SDK folder")
set(NAVIDOG_DUCKDB_ROOT "" CACHE PATH "DuckDB official C SDK folder")
set(NAVIDOG_IOTDB_ROOT "" CACHE PATH "Apache IoTDB C++ Session SDK prefix")
set(NAVIDOG_CASSANDRA_ROOT "" CACHE PATH "Apache Cassandra C/C++ SDK prefix")
set(NAVIDOG_IGNITE3_ROOT "" CACHE PATH "Installed Ignite 3 C++ SDK prefix")
set(NAVIDOG_IGNITE3_HEADERS "" CACHE PATH "Ignite 3 modules/platforms/cpp source header directory")
set(NAVIDOG_TDENGINE_ROOT "" CACHE PATH "TDengine WebSocket SDK header prefix")
set(NAVIDOG_ZOOKEEPER_ROOT "" CACHE PATH "Apache ZooKeeper C client SDK folder")
set(NAVIDOG_RDKAFKA_ROOT "" CACHE PATH "librdkafka C SDK CMake prefix")
set(NAVIDOG_NATS_ROOT "" CACHE PATH "NATS C SDK CMake prefix")
set(NAVIDOG_MONGOC_ROOT "" CACHE PATH "MongoDB official C SDK CMake prefix")
if(NAVIDOG_WIN7 OR NAVIDOG_HARMONYOS)
    return()
endif()

target_sources(navidog_core PRIVATE src/drivers/rocketmq.cpp src/core/rocketmq_commands.cpp)
target_compile_definitions(navidog_core PRIVATE NAVIDOG_HAS_ROCKETMQ=1)

if(NAVIDOG_FIREBIRD_ROOT)
    find_path(NAVIDOG_FIREBIRD_INCLUDE ibase.h HINTS "${NAVIDOG_FIREBIRD_ROOT}"
              PATH_SUFFIXES include include/firebird Headers NO_DEFAULT_PATH REQUIRED)
    find_library(NAVIDOG_FIREBIRD_LIBRARY NAMES fbclient Firebird HINTS "${NAVIDOG_FIREBIRD_ROOT}"
                 PATH_SUFFIXES lib Libraries NO_DEFAULT_PATH REQUIRED)
    set(navidog_firebird_link_library "${NAVIDOG_FIREBIRD_LIBRARY}")
    if(APPLE AND EXISTS "${NAVIDOG_FIREBIRD_ROOT}/Resources/plugins/libSrp.dylib")
        execute_process(COMMAND bash "${CMAKE_SOURCE_DIR}/scripts/stage-firebird-macos.sh"
                        "${NAVIDOG_FIREBIRD_ROOT}/Resources" "${CMAKE_BINARY_DIR}/firebird"
                        COMMAND_ERROR_IS_FATAL ANY OUTPUT_QUIET)
        set(navidog_firebird_link_library "${CMAKE_BINARY_DIR}/firebird/lib/libfbclient.dylib")
        target_link_options(navidog_core INTERFACE
            "LINKER:-rpath,@executable_path/../Frameworks"
            "LINKER:-rpath,${CMAKE_BINARY_DIR}")
    endif()
    target_sources(navidog_core PRIVATE src/drivers/firebird.cpp)
    target_include_directories(navidog_core PRIVATE "${NAVIDOG_FIREBIRD_INCLUDE}")
    target_link_libraries(navidog_core PRIVATE "${navidog_firebird_link_library}")
    target_compile_definitions(navidog_core PRIVATE NAVIDOG_HAS_FIREBIRD=1)
endif()

if(NAVIDOG_DUCKDB_ROOT)
    find_path(NAVIDOG_DUCKDB_INCLUDE duckdb.h HINTS "${NAVIDOG_DUCKDB_ROOT}" PATH_SUFFIXES include NO_DEFAULT_PATH REQUIRED)
    find_library(NAVIDOG_DUCKDB_LIBRARY NAMES duckdb HINTS "${NAVIDOG_DUCKDB_ROOT}" PATH_SUFFIXES lib NO_DEFAULT_PATH REQUIRED)
    target_sources(navidog_core PRIVATE src/drivers/duckdb.cpp)
    target_include_directories(navidog_core PRIVATE "${NAVIDOG_DUCKDB_INCLUDE}")
    target_link_libraries(navidog_core PRIVATE "${NAVIDOG_DUCKDB_LIBRARY}")
    target_compile_definitions(navidog_core PRIVATE NAVIDOG_HAS_DUCKDB=1)
endif()

if(NAVIDOG_MONGOC_ROOT)
    find_package(mongoc 2.0 CONFIG REQUIRED HINTS "${NAVIDOG_MONGOC_ROOT}")
else()
    find_package(mongoc 2.0 CONFIG QUIET)
endif()
if(TARGET mongoc::shared)
    target_sources(navidog_core PRIVATE src/drivers/mongodb.cpp)
    target_link_libraries(navidog_core PRIVATE mongoc::shared)
    target_compile_definitions(navidog_core PRIVATE NAVIDOG_HAS_MONGODB=1)
endif()

if(NAVIDOG_IOTDB_ROOT)
    find_path(NAVIDOG_IOTDB_INCLUDE SessionC.h HINTS "${NAVIDOG_IOTDB_ROOT}"
              PATH_SUFFIXES include NO_DEFAULT_PATH REQUIRED)
    find_library(NAVIDOG_IOTDB_LIBRARY NAMES iotdb_session HINTS "${NAVIDOG_IOTDB_ROOT}"
                 PATH_SUFFIXES lib lib64 NO_DEFAULT_PATH REQUIRED)
    target_sources(navidog_core PRIVATE src/drivers/iotdb.cpp)
    target_include_directories(navidog_core SYSTEM PRIVATE "${NAVIDOG_IOTDB_INCLUDE}")
    target_link_libraries(navidog_core PRIVATE "${NAVIDOG_IOTDB_LIBRARY}")
    target_compile_definitions(navidog_core PRIVATE NAVIDOG_HAS_IOTDB=1)
endif()

if(NAVIDOG_CASSANDRA_ROOT)
    find_path(NAVIDOG_CASSANDRA_INCLUDE cassandra.h HINTS "${NAVIDOG_CASSANDRA_ROOT}"
              PATH_SUFFIXES include NO_DEFAULT_PATH REQUIRED)
    find_library(NAVIDOG_CASSANDRA_LIBRARY NAMES cassandra HINTS "${NAVIDOG_CASSANDRA_ROOT}"
                 PATH_SUFFIXES lib lib64 NO_DEFAULT_PATH REQUIRED)
    target_sources(navidog_core PRIVATE src/drivers/cassandra.cpp)
    target_include_directories(navidog_core SYSTEM PRIVATE "${NAVIDOG_CASSANDRA_INCLUDE}")
    target_link_libraries(navidog_core PRIVATE "${NAVIDOG_CASSANDRA_LIBRARY}")
    target_compile_definitions(navidog_core PRIVATE NAVIDOG_HAS_CASSANDRA=1)
endif()

if(NAVIDOG_IGNITE3_ROOT)
    find_path(NAVIDOG_IGNITE3_INCLUDE ignite/client/ignite_client.h
              HINTS "${NAVIDOG_IGNITE3_HEADERS}" "${NAVIDOG_IGNITE3_ROOT}"
              PATH_SUFFIXES include NO_DEFAULT_PATH REQUIRED)
    find_library(NAVIDOG_IGNITE3_LIBRARY NAMES ignite3-client HINTS "${NAVIDOG_IGNITE3_ROOT}"
                 PATH_SUFFIXES lib NO_DEFAULT_PATH REQUIRED)
    target_sources(navidog_core PRIVATE src/drivers/ignite3.cpp)
    target_include_directories(navidog_core SYSTEM PRIVATE "${NAVIDOG_IGNITE3_INCLUDE}"
                               "${NAVIDOG_IGNITE3_INCLUDE}/ignite/common")
    target_link_libraries(navidog_core PRIVATE "${NAVIDOG_IGNITE3_LIBRARY}")
    target_compile_definitions(navidog_core PRIVATE NAVIDOG_HAS_IGNITE3=1)
endif()

if(NAVIDOG_TDENGINE_ROOT)
    find_path(NAVIDOG_TDENGINE_INCLUDE taosws.h HINTS "${NAVIDOG_TDENGINE_ROOT}"
              PATH_SUFFIXES include NO_DEFAULT_PATH REQUIRED)
    target_sources(navidog_core PRIVATE src/drivers/tdengine.cpp)
    target_include_directories(navidog_core PRIVATE "${NAVIDOG_TDENGINE_INCLUDE}")
    target_compile_definitions(navidog_core PRIVATE NAVIDOG_HAS_TDENGINE=1)
endif()

if(NAVIDOG_NATS_ROOT)
    find_package(OpenSSL REQUIRED)
    find_package(cnats 3.15 CONFIG REQUIRED HINTS "${NAVIDOG_NATS_ROOT}")
    target_sources(navidog_core PRIVATE src/drivers/nats.cpp)
    if(TARGET cnats::nats_static)
        target_link_libraries(navidog_core PRIVATE cnats::nats_static)
    else()
        target_link_libraries(navidog_core PRIVATE cnats::nats)
    endif()
    target_compile_definitions(navidog_core PRIVATE NAVIDOG_HAS_NATS=1)
endif()

if(NAVIDOG_RDKAFKA_ROOT)
    find_package(RdKafka 2.8 CONFIG REQUIRED HINTS "${NAVIDOG_RDKAFKA_ROOT}")
    target_sources(navidog_core PRIVATE src/drivers/kafka.cpp)
    target_link_libraries(navidog_core PRIVATE RdKafka::rdkafka)
    target_compile_definitions(navidog_core PRIVATE NAVIDOG_HAS_KAFKA=1)
endif()

if(NAVIDOG_ZOOKEEPER_ROOT)
    find_path(NAVIDOG_ZOOKEEPER_INCLUDE zookeeper/zookeeper.h HINTS "${NAVIDOG_ZOOKEEPER_ROOT}"
              PATH_SUFFIXES include NO_DEFAULT_PATH REQUIRED)
    find_library(NAVIDOG_ZOOKEEPER_LIBRARY NAMES zookeeper_mt zookeeper HINTS "${NAVIDOG_ZOOKEEPER_ROOT}"
                 PATH_SUFFIXES lib NO_DEFAULT_PATH REQUIRED)
    find_library(NAVIDOG_ZOOKEEPER_HASHTABLE NAMES hashtable HINTS "${NAVIDOG_ZOOKEEPER_ROOT}"
                 PATH_SUFFIXES lib NO_DEFAULT_PATH)
    find_package(Threads REQUIRED)
    target_sources(navidog_core PRIVATE src/drivers/zookeeper.cpp)
    target_include_directories(navidog_core PRIVATE "${NAVIDOG_ZOOKEEPER_INCLUDE}")
    target_link_libraries(navidog_core PRIVATE "${NAVIDOG_ZOOKEEPER_LIBRARY}" Threads::Threads)
    if(NAVIDOG_ZOOKEEPER_HASHTABLE)
        target_link_libraries(navidog_core PRIVATE "${NAVIDOG_ZOOKEEPER_HASHTABLE}")
    endif()
    target_compile_definitions(navidog_core PRIVATE NAVIDOG_HAS_ZOOKEEPER=1)
endif()

if(NAVIDOG_WITH_CLICKHOUSE)
    include(FetchContent)
    find_package(OpenSSL QUIET)
    set(WITH_OPENSSL ${OpenSSL_FOUND})
    set(BUILD_TESTS OFF)
    set(BUILD_BENCHMARK OFF)
    FetchContent_Declare(navidog_clickhouse
        URL https://codeload.github.com/ClickHouse/clickhouse-cpp/tar.gz/refs/tags/v2.6.2
        URL_HASH SHA256=bac497857759e991fa4e1638bccf936cb36d10ad79273695a570272cc4891428)
    FetchContent_MakeAvailable(navidog_clickhouse)
    target_sources(navidog_core PRIVATE src/drivers/clickhouse.cpp)
    target_link_libraries(navidog_core PRIVATE clickhouse-cpp-lib)
    target_compile_definitions(navidog_core PRIVATE NAVIDOG_HAS_CLICKHOUSE=1)
    if(OpenSSL_FOUND)
        target_compile_definitions(navidog_core PRIVATE NAVIDOG_CLICKHOUSE_TLS=1)
    endif()
endif()
