package app.navidog.jdbc;

import java.lang.reflect.InvocationTargetException;
import java.nio.file.Files;
import java.nio.file.attribute.BasicFileAttributes;
import java.sql.Connection;
import java.sql.SQLException;
import java.sql.Types;
import java.util.ArrayList;
import java.util.List;
import javax.sql.rowset.CachedRowSet;
import javax.sql.rowset.RowSetMetaDataImpl;
import javax.sql.rowset.RowSetProvider;

final class AccessCatalog {
    private static final String DRIVER = "net.ucanaccess.jdbc.UcanaccessConnection";
    private final Object database;
    private final String api;
    private final ClassLoader loader;

    private AccessCatalog(Connection connection) throws Exception {
        loader = connection.getClass().getClassLoader();
        Class<?> driver = Class.forName(DRIVER, false, loader);
        if (!driver.isInstance(connection)) throw new SQLException("此 JDBC 会话不是 UCanAccess 文件连接。");
        var method=driver.getMethod("getDbIO");
        database=method.invoke(connection);
        api=method.getReturnType().getPackageName()+".";
    }

    private Object read(String type, Object target, String method, Class<?>[] parameters, Object... values) throws Exception {
        try {
            return Class.forName(api + type, false, loader).getMethod(method, parameters).invoke(target, values);
        } catch (InvocationTargetException error) {
            if (error.getCause() instanceof Exception cause) throw cause;
            throw error;
        }
    }

    private Object read(String type, Object target, String method) throws Exception {
        return read(type, target, method, new Class<?>[0]);
    }

    private Object lookupTable(String name) throws Exception {
        return read("Database", database, "getTableMetaData", new Class<?>[]{String.class}, name);
    }

    private String property(Object properties, String key) throws Exception {
        Object value = read("PropertyMap", properties, "getValue", new Class<?>[]{String.class}, key);
        return value == null ? "" : value.toString();
    }

    private List<String[]> tables(String name, int maximum) throws Exception {
        List<String[]> result = new ArrayList<>();
        var path = ((java.io.File)read("Database", database, "getFile")).toPath();
        Object fileKey = Files.readAttributes(path, BasicFileAttributes.class).fileKey();
        String identity = fileKey == null ? path.toRealPath().toString() : fileKey.toString();
        Iterable<?> names = name.isEmpty() ? (Iterable<?>)read("Database", database, "getTableNames") : List.of(name);
        for (Object entry : names) {
            Object table = lookupTable(entry.toString());
            if (table == null || (boolean)read("TableMetaData", table, "isSystem")) continue;
            if (result.size() > maximum) break;
            boolean linked=(boolean)read("TableMetaData", table, "isLinked");
            String exactName=read("TableMetaData", table, "getName").toString();
            String identityKey=identity;
            if (!linked) {
                Object local=read("Database",database,"getTable",new Class<?>[]{String.class},exactName);
                if (local==null) continue;
                identityKey+=":"+read("impl.TableImpl",local,"getTableDefPageNumber");
            }
            result.add(new String[]{exactName,read("TableMetaData", table, "getType").toString(),
                linked ? "1" : "0",identityKey});
        }
        return result;
    }

    private List<String[]> queries(String name, int maximum) throws Exception {
        List<String[]> result = new ArrayList<>();
        for (Object query : (Iterable<?>)read("Database", database, "getQueries")) {
            var queryName = read("query.Query", query, "getName").toString();
            if (!name.isEmpty() && !queryName.equals(name)) continue;
            if (result.size() > maximum) break;
            String sql = "", parameters = "";
            if (!name.isEmpty()) {
                sql = read("query.Query", query, "toSQLString").toString();
                List<?> values = (List<?>)read("query.Query", query, "getParameters");
                parameters = String.join("\n",values.stream().map(Object::toString).toList());
            }
            result.add(new String[]{queryName,read("query.Query", query, "getType").toString(),
                read("query.Query", query, "getObjectId").toString(), sql, parameters});
        }
        return result;
    }

    private List<String[]> properties(String name, int maximum) throws Exception {
        Object metadata = lookupTable(name);
        if (metadata == null || (boolean)read("TableMetaData", metadata, "isLinked") ||
            (boolean)read("TableMetaData", metadata, "isSystem") ||
            !name.equals(read("TableMetaData", metadata, "getName")))
            return List.of();
        Object table = read("Database", database, "getTable",new Class<?>[]{String.class},name);
        if (table == null) return List.of();
        var tableProperties = read("Table", table, "getProperties");
        List<String[]> result = new ArrayList<>();
        result.add(propertyRow("", "", tableProperties));
        for (Object column : (Iterable<?>)read("Table", table, "getColumns")) {
            if (result.size() > maximum) break;
            result.add(propertyRow(read("Column", column, "getName").toString(),
                read("Column", column, "getType").toString(),read("Column", column, "getProperties")));
        }
        return result;
    }

    private String[] propertyRow(String name, String type, Object properties) throws Exception {
        return new String[]{name,type,property(properties,"Description"),property(properties,"DefaultValue"),
            property(properties,"ValidationRule"),property(properties,"ValidationText")};
    }

    static CachedRowSet metadata(Connection connection, int kind, String object, int maximum) throws Exception {
        var access = new AccessCatalog(connection);
        final String[] columns = switch (kind) {
            case 14 -> new String[]{"NAME","TYPE","LINKED","FILE_IDENTITY"};
            case 15 -> new String[]{"NAME","TYPE","OBJECT_ID","SQL","PARAMETERS"};
            case 16 -> new String[]{"COLUMN","TYPE","DESCRIPTION","DEFAULT","VALIDATION_RULE","VALIDATION_TEXT"};
            default -> throw new SQLException("未知 Access 元数据请求。");
        };
        final List<String[]> values = switch (kind) {
            case 14 -> access.tables(object,maximum);
            case 15 -> access.queries(object,maximum);
            case 16 -> access.properties(object,maximum);
            default -> throw new SQLException("未知 Access 元数据请求。");
        };
        var rows = RowSetProvider.newFactory().createCachedRowSet();
        var shape = new RowSetMetaDataImpl();
        shape.setColumnCount(columns.length);
        for (int index = 1; index <= columns.length; ++index) {
            shape.setColumnName(index, columns[index - 1]);
            shape.setColumnLabel(index, columns[index - 1]);
            shape.setColumnType(index, Types.VARCHAR);
        }
        rows.setMetaData(shape);
        for (int row = values.size() - 1; row >= 0; --row) {
            rows.moveToInsertRow();
            for (int index = 1; index <= columns.length; ++index)
                rows.updateString(index, values.get(row)[index - 1]);
            rows.insertRow();
            rows.moveToCurrentRow();
        }
        rows.beforeFirst();
        return rows;
    }
}
