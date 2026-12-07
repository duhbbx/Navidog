package app.navidog.jdbc;

import java.lang.reflect.Array;
import java.lang.reflect.Method;
import java.sql.Connection;
import java.sql.SQLException;

import static app.navidog.jdbc.IrisSources.call;

/** Calls Caché's object binding on the already scoped JDBC session. */
final class CacheMaintenance {
    private record Binding(Object database, Class<?> dbType, Class<?> holderType) implements AutoCloseable {
        Object[] run(String owner, String name, int[] outputs, Object... args) throws Exception {
            Object values = Array.newInstance(holderType, args.length);
            Method create = holderType.getMethod("create", Object.class);
            for (int i = 0; i < args.length; ++i)
                Array.set(values, i, call(create, null, args[i]));
            // Caché uses one-based output positions and mode 0 for a scalar return.
            Object[] result = (Object[]) call(dbType.getMethod("runClassMethod", String.class,
                String.class, int[].class, values.getClass(), int.class), database,
                owner, name, outputs, values, 0);
            if (result == null || result.length != outputs.length + 1 || result[0] == null)
                throw new SQLException("Caché 未返回完整的表维护结果。");
            return result;
        }

        @Override public void close() throws Exception {
            call(dbType.getMethod("close"), database);
        }
    }

    private static Binding open(Connection connection) throws Exception {
        if (!connection.getAutoCommit())
            throw new SQLException("Caché 表维护需要独立的自动提交会话。");
        ClassLoader loader = connection.getClass().getClassLoader();
        try {
            Class<?> driver = Class.forName("com.intersys.jdbc.CacheConnection", false, loader);
            Class<?> factory = Class.forName("com.intersys.objects.CacheDatabase", false, loader);
            Class<?> database = Class.forName("com.intersys.objects.Database", false, loader);
            Class<?> holder = Class.forName("com.intersys.cache.Dataholder", false, loader);
            if (!driver.isInstance(connection))
                throw new SQLException("Caché 表维护需要官方 Caché JDBC 驱动。");
            Object session = call(factory.getMethod("getDatabase", Connection.class), null, connection);
            return new Binding(session, database, holder);
        } catch (ClassNotFoundException | LinkageError error) {
            throw new SQLException("Caché 表维护需要带对象绑定的官方 CacheDB.jar，或 JDBC JAR 同目录下的配套 cache-db-2.0.0.jar。", error);
        }
    }

    static IrisSources.Result execute(Connection connection, int action, String owner, String qualifiedTable)
        throws Exception {
        if ((action != 10 && action != 11) || owner.isBlank() || owner.length() > 1024 ||
            owner.indexOf(0) >= 0 || qualifiedTable.isBlank() || qualifiedTable.length() > 1024 ||
            qualifiedTable.indexOf(0) >= 0)
            throw new SQLException("Caché 表维护目标无效。");
        try (Binding binding = open(connection)) {
            if (action == 10) {
                Object status = binding.run("%SYSTEM.OBJ", "ValidateIndices", new int[0],
                    owner, "", false, 1, false)[0];
                int result = (int) call(binding.dbType().getMethod("parseStatus", binding.holderType()),
                    binding.database(), status);
                if (result != 1) throw new SQLException("Caché 索引校验未通过，状态 " + result);
                return new IrisSources.Result("", "", true, true, false, "", "");
            }
            Object[] result = binding.run("%SYSTEM.SQL", "TuneTable", new int[]{4},
                qualifiedTable, true, false, "", false);
            Method string = binding.holderType().getMethod("getString");
            String message = result[1] == null ? "" : (String) call(string, result[1]);
            if (message != null && !message.isBlank())
                throw new SQLException("Caché 统计分析反馈：" + bounded(message));
            String details = (String) call(string, result[0]);
            return new IrisSources.Result(details == null ? "" : bounded(details), "", true, true, false, "", "");
        }
    }

    private static String bounded(String text) {
        return text.length() > 32768 ? text.substring(0, 32768) + "…" : text;
    }
}
