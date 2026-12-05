# Navidog 0.57.63

- Huawei GaussDB supports browsing accessible databases and schemas, editing table definitions and row data, and searching native routine catalogs.
- GaussDB shares the JDBC result editor and transaction framework. Row changes verify database, relation and storage identity with the original record values.
- Tablespace operations include capacity limits and existing storage placement. Native SQL export uses the Huawei distribution of gs_dump configured through NAVIDOG_GAUSSDB_GS_DUMP.
- Materialized views, function calls, procedure debugging and program packages use GaussDB catalogs. Package compilation follows the server's plpgsql_dependency setting.
