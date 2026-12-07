#pragma once

namespace quesail::metadata_detail {
// Stored in MetadataObject::type. The member rows use the existing
// MetadataColumn storage so older caches can keep type names without shapes.
inline constexpr auto sqlServerTableType = "sqlserver-table-type";
inline constexpr auto sqlServerTableTypeNotNull = "not-null";
inline constexpr auto sqlServerTableTypeNullable = "nullable";

// sys.columns reports character lengths in bytes, including nchar/nvarchar.
inline constexpr auto sqlServerTableTypeColumns = R"SQL(
SELECT s.name, CONVERT(nvarchar(20), tt.user_type_id), c.column_id, c.name,
       CASE
         WHEN t.is_assembly_type=1 THEN QUOTENAME(ts.name)+N'.'+QUOTENAME(t.name)
         WHEN TYPE_NAME(c.system_type_id) IN(N'decimal',N'numeric')
           THEN CONCAT(TYPE_NAME(c.system_type_id),N'(',c.precision,N',',c.scale,N')')
         WHEN TYPE_NAME(c.system_type_id) IN(N'char',N'varchar',N'binary',N'varbinary',N'nchar',N'nvarchar')
           THEN CONCAT(TYPE_NAME(c.system_type_id),N'(',
                 CASE WHEN c.max_length=-1 THEN N'max'
                      WHEN TYPE_NAME(c.system_type_id) IN(N'nchar',N'nvarchar')
                           THEN CONVERT(nvarchar(6),c.max_length/2)
                      ELSE CONVERT(nvarchar(6),c.max_length) END,N')')
         WHEN TYPE_NAME(c.system_type_id) IN(N'datetime2',N'datetimeoffset',N'time')
           THEN CONCAT(TYPE_NAME(c.system_type_id),N'(',c.scale,N')')
         WHEN TYPE_NAME(c.system_type_id)=N'float' THEN CONCAT(N'float(',c.precision,N')')
         WHEN x.name IS NOT NULL AND xs.name IS NOT NULL
           THEN CONCAT(N'xml(',CASE WHEN c.is_xml_document=1 THEN N'DOCUMENT ' ELSE N'CONTENT ' END,
                       QUOTENAME(xs.name),N'.',QUOTENAME(x.name),N')')
         ELSE TYPE_NAME(c.system_type_id)
       END,
       c.is_nullable
FROM sys.table_types tt
JOIN sys.schemas s ON s.schema_id=tt.schema_id
JOIN sys.columns c ON c.object_id=tt.type_table_object_id
JOIN sys.types t ON t.user_type_id=c.user_type_id
JOIN sys.schemas ts ON ts.schema_id=t.schema_id
LEFT JOIN sys.xml_schema_collections x ON x.xml_collection_id=c.xml_collection_id
LEFT JOIN sys.schemas xs ON xs.schema_id=x.schema_id
ORDER BY tt.user_type_id, c.column_id
)SQL";
}
