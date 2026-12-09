# Can also be built without Qt/drivers through QUESAIL_COMPILER_ONLY.
add_library(quesail_sql_frontend STATIC
    time_zone_expression.cpp
    temporal.cpp firebird_temporal.cpp types.cpp type_inference.cpp inspection.cpp table_lock.cpp oracle_flashback.cpp oracle_session.cpp oracle_routine_alter.cpp oracle_synonym.cpp oracle_database_link.cpp tidb_snapshot.cpp tidb_explain.cpp mysql_handler.cpp row_policy.cpp postgres_explain.cpp postgres_cursor.cpp sqlserver_cursor.cpp sqlserver_bulk_insert.cpp sqlserver_local_table.cpp sqlserver_alter_index.cpp oracle_multi_insert.cpp transaction.cpp prepared.cpp postgres_prepared.cpp sql_literal.cpp json_table.cpp sqlite_json_rows.cpp postgres_json.cpp postgres_json_table.cpp operator_catalog.cpp merge.cpp script_context.cpp semantic.cpp grouping.cpp query_features.cpp completion.cpp conversion.cpp outline.cpp routine.cpp routine_printer.cpp
    format_style.cpp formatter.cpp context.cpp dialect_features.cpp lexer.cpp parser.cpp dml.cpp ddl.cpp mysql_partition.cpp index_hints.cpp postgres_cte.cpp joins.cpp query_extensions.cpp model.cpp model_ddl.cpp dump.cpp dump_ddl.cpp printer.cpp
    spark_literals.cpp postgres_generated.cpp db2_path.cpp sql_trim.cpp mariadb_sequences.cpp
    frontends/registry.cpp frontends/mysql.cpp frontends/postgresql.cpp
    frontends/oracle.cpp frontends/sqlite.cpp frontends/sqlserver.cpp frontends/h2.cpp frontends/db2.cpp frontends/db2i.cpp db2i_semantic.cpp db2i_label.cpp frontends/db2z.cpp frontends/db2z_tablespace.cpp frontends/db2z_table.cpp db2z_storage.cpp db2z_tablespace.cpp frontends/firebird.cpp frontends/dameng.cpp frontends/trino.cpp frontends/trino_ddl.cpp frontends/warehouse.cpp frontends/spark_generators.cpp frontends/cloud.cpp frontends/snowflake_dynamic.cpp frontends/spanner.cpp frontends/lakehouse.cpp frontends/enterprise.cpp frontends/mpp.cpp frontends/vertica_projection.cpp frontends/teradata_sample.cpp frontends/timeseries.cpp frontends/telemetry.cpp frontends/streaming.cpp frontends/greenplum.cpp frontends/ignite.cpp frontends/office.cpp frontends/embedded_java.cpp frontends/domestic.cpp frontends/sharding.cpp frontends/singlestore.cpp
    frontends/hologres.cpp frontends/athena.cpp frontends/athena_table.cpp frontends/athena_partitions.cpp frontends/yellowbrick.cpp frontends/yellowbrick_partitions.cpp
    frontends/cratedb.cpp
    frontends/drill.cpp frontends/druid.cpp frontends/druid_intervals.cpp frontends/pinot.cpp frontends/pinot_ddl.cpp frontends/cubrid.cpp frontends/sqlanywhere.cpp frontends/ksqldb.cpp frontends/alloydb.cpp frontends/netezza.cpp frontends/voltdb.cpp frontends/timesten.cpp
    frontends/synapse.cpp frontends/fabric_warehouse.cpp frontends/fabric_copy.cpp frontends/edb.cpp frontends/sap_ase.cpp frontends/babelfish.cpp frontends/sap_iq.cpp frontends/sap_iq_indexes.cpp frontends/aurora_dsql.cpp frontends/couchbase_sql.cpp frontends/vitess.cpp vitess_vschema.cpp vitess_inspection.cpp vitess_sequence.cpp
    frontends/firebolt.cpp
    frontends/monetdb.cpp
    frontends/ydb.cpp frontends/gbase.cpp frontends/iotdb_tree.cpp frontends/gbase8c.cpp frontends/xugu.cpp frontends/golden.cpp frontends/manticore.cpp frontends/transwarp.cpp frontends/doltgres.cpp frontends/ivorysql.cpp frontends/sundb.cpp frontends/oscar.cpp frontends/vastbase.cpp frontends/highgo.cpp frontends/flink.cpp frontends/cql.cpp frontends/cql_keyspace.cpp frontends/cql_index.cpp frontends/mysql_ndb.cpp mysql_ndb.cpp
    sqlserver_statistics.cpp sqlserver_fulltext.cpp sqlserver_local_scalar.cpp sqlserver_dynamic.cpp sqlserver_control_flow.cpp oracle_qualified_iterator.cpp sqlserver_type_methods.cpp frontends/sqlserver_json.cpp
    postgres_statistics.cpp postgres_privileges.cpp postgres_role.cpp postgres_maintenance.cpp postgres_publication.cpp postgres_subscription.cpp postgres_extension.cpp postgres_partition.cpp postgres_table_controls.cpp postgres_temporal_constraints.cpp sqlserver_permissions.cpp
    oracle_grouping.cpp oracle_partition.cpp oracle_partition_alter.cpp oracle_domain_index.cpp oracle_index.cpp oracle_view.cpp oracle_privileges.cpp oracle_storage.cpp postgres_namespace.cpp postgres_types.cpp postgres_foreign_data.cpp postgres_event_trigger.cpp postgres_distinct_on.cpp mysql_privileges.cpp mysql_account.cpp mysql_replication.cpp mysql_signal.cpp
    clickhouse_fill.cpp
    duckdb_wildcard.cpp duckdb_lambda.cpp duckdb_macro.cpp
    yugabyte_layout.cpp frontends/yugabyte.cpp
    mysql_online_ddl.cpp mysql_file_transfer.cpp
    tidb_index.cpp tidb_index_advisor.cpp tidb_ttl.cpp
    frontends/mariadb.cpp frontends/mariadb_oracle.cpp frontends/oceanbase.cpp frontends/tidb.cpp frontends/duckdb.cpp frontends/opengauss.cpp frontends/timescale.cpp
    cockroach_explain.cpp cockroach_snapshot.cpp frontends/cockroach.cpp)
target_include_directories(quesail_sql_frontend PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/../../../include")
target_compile_features(quesail_sql_frontend PUBLIC cxx_std_17)
set_target_properties(quesail_sql_frontend PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
if(MSVC)
    target_compile_options(quesail_sql_frontend PRIVATE /W4 /utf-8 /bigobj)
else()
    target_compile_options(quesail_sql_frontend PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_executable(quesail-sql "${CMAKE_CURRENT_SOURCE_DIR}/../../../apps/sql/main.cpp")
target_link_libraries(quesail-sql PRIVATE quesail_sql_optimizer)
set_target_properties(quesail-sql PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF
    AUTOMOC OFF RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
if(BUILD_TESTING AND QUESAIL_BUILD_TESTS)
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        add_test(NAME quesail-sql-grammar-tools COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/grammar_tools_test.py")
        set_tests_properties(quesail-sql-grammar-tools PROPERTIES TIMEOUT 15)
    endif()
    add_executable(quesail-sql-syntax-tests "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/syntax_fixture_test.cpp")
    target_link_libraries(quesail-sql-syntax-tests PRIVATE quesail_sql_frontend)
    set_target_properties(quesail-sql-syntax-tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
    add_test(NAME quesail-sql-syntax COMMAND quesail-sql-syntax-tests "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/syntax")
    set_tests_properties(quesail-sql-syntax PROPERTIES TIMEOUT 30)
    add_executable(quesail-sql-completion-tests "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/completion_test.cpp")
    target_link_libraries(quesail-sql-completion-tests PRIVATE quesail_sql_frontend)
    set_target_properties(quesail-sql-completion-tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON AUTOMOC OFF)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 12)
        # GCC 11 spends most of the Rocky Linux build timeout optimizing the test fixtures.
        target_compile_options(quesail-sql-completion-tests PRIVATE "$<$<CONFIG:Release>:-O0>")
    endif()
    add_test(NAME quesail-sql-completion COMMAND quesail-sql-completion-tests)
    set_tests_properties(quesail-sql-completion PROPERTIES TIMEOUT 30)
    add_executable(quesail-sql-conversion-tests "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/conversion_test.cpp")
    target_link_libraries(quesail-sql-conversion-tests PRIVATE quesail_sql_frontend)
    set_target_properties(quesail-sql-conversion-tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON AUTOMOC OFF)
    add_test(NAME quesail-sql-conversion COMMAND quesail-sql-conversion-tests)
    set_tests_properties(quesail-sql-conversion PROPERTIES TIMEOUT 30)
    find_package(Threads REQUIRED)
    add_executable(quesail-sql-type-tests "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/type_test.cpp")
    target_link_libraries(quesail-sql-type-tests PRIVATE quesail_sql_frontend Threads::Threads)
    set_target_properties(quesail-sql-type-tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON AUTOMOC OFF)
    add_test(NAME quesail-sql-types COMMAND quesail-sql-type-tests)
    set_tests_properties(quesail-sql-types PROPERTIES TIMEOUT 30)
    add_executable(quesail-sql-tests "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/compiler_test.cpp")
    target_link_libraries(quesail-sql-tests PRIVATE quesail_sql_frontend Threads::Threads)
    set_target_properties(quesail-sql-tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
    add_test(NAME quesail-sql-foundation COMMAND quesail-sql-tests)
    set_tests_properties(quesail-sql-foundation PROPERTIES TIMEOUT 30)
endif()
