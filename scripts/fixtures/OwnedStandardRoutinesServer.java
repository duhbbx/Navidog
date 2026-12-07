import java.net.InetAddress;
import java.sql.DriverManager;

/** Loopback-only, in-memory servers owned by test-standard-routines.py. */
class OwnedStandardRoutinesServer {
    public static void main(String[] args) throws Exception {
        String password = System.getenv("QUESAIL_OWNED_STANDARD_PASSWORD");
        int port = Integer.parseInt(System.getenv("QUESAIL_OWNED_STANDARD_PORT"));
        if (password == null || password.length() < 24) throw new IllegalArgumentException("Missing ephemeral fixture credential");
        if (args[0].equals("derby")) {
            System.setProperty("derby.stream.error.file", System.getenv("QUESAIL_OWNED_STANDARD_LOG"));
            System.setProperty("derby.connection.requireAuthentication", "true");
            System.setProperty("derby.authentication.provider", "BUILTIN");
            System.setProperty("derby.user.APP", password);
            System.setProperty("derby.database.sqlAuthorization", "true");
            Class<?> api = Class.forName("org.apache.derby.drda.NetworkServerControl");
            Object server = api.getConstructor(InetAddress.class, int.class, String.class, String.class)
                .newInstance(InetAddress.getByName("127.0.0.1"), port, "APP", password);
            api.getMethod("start", java.io.PrintWriter.class).invoke(server, new Object[]{null});
            for (int i = 0; ; i++) {
                try { api.getMethod("ping").invoke(server); break; }
                catch (ReflectiveOperationException e) { if (i == 99) throw e; Thread.sleep(100); }
            }
        } else {
            Class.forName("org.hsqldb.jdbc.JDBCDriver");
            try (var connection = DriverManager.getConnection("jdbc:hsqldb:mem:owned", "SA", "");
                 var statement = connection.createStatement()) {
                statement.execute("ALTER USER SA SET PASSWORD '" + password.replace("'", "''") + "'");
            }
            Class<?> api = Class.forName("org.hsqldb.server.Server");
            Object server = api.getConstructor().newInstance();
            api.getMethod("setLogWriter", java.io.PrintWriter.class).invoke(server, new Object[]{null});
            api.getMethod("setErrWriter", java.io.PrintWriter.class).invoke(server, new Object[]{null});
            api.getMethod("setAddress", String.class).invoke(server, "127.0.0.1");
            api.getMethod("setPort", int.class).invoke(server, port);
            api.getMethod("setDatabaseName", int.class, String.class).invoke(server, 0, "owned");
            api.getMethod("setDatabasePath", int.class, String.class).invoke(server, 0, "mem:owned");
            api.getMethod("setSilent", boolean.class).invoke(server, true);
            api.getMethod("start").invoke(server);
        }
        System.out.println("READY");
        System.out.flush();
        while (true) Thread.sleep(1000);
    }
}
