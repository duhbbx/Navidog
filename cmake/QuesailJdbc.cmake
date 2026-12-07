# A runtime image is specific to its platform and CPU architecture.
set(quesail_jdbc_native ON)
if(CMAKE_CROSSCOMPILING OR QUESAIL_WIN7 OR QUESAIL_HARMONYOS)
    set(quesail_jdbc_native OFF)
endif()

if(quesail_jdbc_native)
    find_package(Java 25 QUIET COMPONENTS Development)
endif()
set(quesail_jdbc_default OFF)
if(quesail_jdbc_native AND Java_FOUND AND Java_VERSION_MAJOR EQUAL 25)
    set(quesail_jdbc_default ON)
endif()
option(QUESAIL_WITH_JDBC "Build the JDBC bridge using JDK 25" ${quesail_jdbc_default})
if(NOT QUESAIL_WITH_JDBC)
    return()
endif()
if(NOT quesail_jdbc_native OR NOT Java_FOUND OR NOT Java_VERSION_MAJOR EQUAL 25)
    message(FATAL_ERROR "QUESAIL_WITH_JDBC requires a supported native build and JDK 25 (set JAVA_HOME).")
endif()

get_filename_component(quesail_javac "${Java_JAVAC_EXECUTABLE}" REALPATH)
get_filename_component(quesail_java_bin "${quesail_javac}" DIRECTORY)
find_program(QUESAIL_JLINK NAMES jlink HINTS "${quesail_java_bin}" REQUIRED NO_DEFAULT_PATH)
set(quesail_jdbc_dir "${CMAKE_CURRENT_BINARY_DIR}/jdbc")
set(quesail_jdbc_jar "${quesail_jdbc_dir}/quesail-jdbc-bridge.jar")
set(quesail_jdbc_stamp "${quesail_jdbc_dir}/runtime/release")
set(quesail_jdbc_classes "${CMAKE_CURRENT_BINARY_DIR}/jdbc-classes")

add_custom_command(OUTPUT "${quesail_jdbc_jar}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${quesail_jdbc_dir}" "${quesail_jdbc_classes}"
    COMMAND "${Java_JAVAC_EXECUTABLE}" --release 17 -encoding UTF-8 -d "${quesail_jdbc_classes}"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/drivers/jdbc/Bridge.java"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/drivers/jdbc/YashanDebug.java"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/drivers/jdbc/DamengTls.java"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/drivers/jdbc/Neo4jGraph.java"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/drivers/jdbc/IrisSources.java"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/drivers/jdbc/CacheMaintenance.java"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/drivers/jdbc/AccessCatalog.java"
    COMMAND "${Java_JAR_EXECUTABLE}" --create --file "${quesail_jdbc_jar}" -C "${quesail_jdbc_classes}" .
    DEPENDS src/drivers/jdbc/Bridge.java src/drivers/jdbc/YashanDebug.java src/drivers/jdbc/DamengTls.java src/drivers/jdbc/Neo4jGraph.java src/drivers/jdbc/IrisSources.java src/drivers/jdbc/CacheMaintenance.java src/drivers/jdbc/AccessCatalog.java "${Java_JAVAC_EXECUTABLE}"
    VERBATIM)
add_custom_target(quesail-jdbc DEPENDS "${quesail_jdbc_jar}")
add_dependencies(quesail quesail-jdbc)
if(NOT APPLE OR NOT CMAKE_OSX_ARCHITECTURES OR CMAKE_OSX_ARCHITECTURES STREQUAL CMAKE_HOST_SYSTEM_PROCESSOR)
    add_custom_command(OUTPUT "${quesail_jdbc_stamp}"
        COMMAND "${CMAKE_COMMAND}" -E rm -rf "${quesail_jdbc_dir}/runtime"
        COMMAND "${QUESAIL_JLINK}" --add-modules java.sql.rowset,java.naming,java.management,jdk.management,java.desktop,java.compiler,jdk.compiler,java.security.jgss,java.rmi,jdk.net,jdk.crypto.ec,jdk.charsets,jdk.unsupported
            --strip-debug --no-header-files --no-man-pages --compress=zip-6 --output "${quesail_jdbc_dir}/runtime"
        DEPENDS "${QUESAIL_JLINK}" "${CMAKE_CURRENT_SOURCE_DIR}/cmake/QuesailJdbc.cmake"
        VERBATIM)
    add_custom_target(quesail-jre DEPENDS "${quesail_jdbc_stamp}")
    add_dependencies(quesail-jdbc quesail-jre)
endif()
target_sources(quesail_core PRIVATE src/drivers/jdbc_bridge.cpp src/drivers/dameng.cpp src/drivers/jdbc_products.cpp)
target_compile_definitions(quesail_core PRIVATE QUESAIL_HAS_JDBC=1)
if(APPLE)
    set(quesail_app_directory "${CMAKE_CURRENT_BINARY_DIR}")
    if(CMAKE_CONFIGURATION_TYPES)
        string(APPEND quesail_app_directory "/$<CONFIG>")
    endif()
    set(quesail_jdbc_app "${quesail_app_directory}/quesail.app/Contents/Resources/jdbc")
    add_custom_command(OUTPUT "${quesail_jdbc_app}/.bundled"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${quesail_jdbc_app}"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${quesail_jdbc_jar}" "${quesail_jdbc_app}"
        COMMAND "${CMAKE_COMMAND}" -E touch "${quesail_jdbc_app}/.bundled"
        DEPENDS "${quesail_jdbc_jar}"
        VERBATIM)
    add_custom_target(quesail-jdbc-app DEPENDS "${quesail_jdbc_app}/.bundled")
    add_dependencies(quesail-jdbc-app quesail-jdbc)
    add_dependencies(quesail quesail-jdbc-app)
endif()
if(APPLE)
    set(quesail_jdbc_install quesail.app/Contents/Resources/jdbc)
elseif(WIN32)
    set(quesail_jdbc_install bin/jdbc)
else()
    set(quesail_jdbc_install lib/quesail/jdbc)
endif()
install(FILES "${quesail_jdbc_jar}" DESTINATION "${quesail_jdbc_install}")

if(BUILD_TESTING AND QUESAIL_BUILD_TESTS)
    add_executable(quesail-jdbc-tests tests/jdbc_test.cpp)
    target_include_directories(quesail-jdbc-tests PRIVATE src/drivers)
    target_link_libraries(quesail-jdbc-tests PRIVATE quesail_core ${QUESAIL_QT}::Test)
    add_dependencies(quesail-jdbc-tests quesail-jdbc)
    add_test(NAME quesail-jdbc COMMAND quesail-jdbc-tests)
    set_tests_properties(quesail-jdbc PROPERTIES TIMEOUT 90)
endif()
