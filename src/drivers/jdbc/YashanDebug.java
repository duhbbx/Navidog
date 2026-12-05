package app.navidog.jdbc;

import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Method;
import java.sql.CallableStatement;
import java.sql.Connection;
import java.sql.JDBCType;
import java.sql.SQLException;
import java.util.ArrayList;
import java.util.HexFormat;
import java.util.List;
import java.util.Set;

final class YashanDebug {
    record Frame(String scope, String method, int line, int block) {}
    record Variable(String name, String type, String value, boolean isNull) {}
    record State(boolean active, long objectId, int subprogram, int line,
                 List<Frame> frames, List<Variable> variables) {}

    private CallableStatement statement;
    private Class<?> debugger, frameType, variableType;
    private long targetId;
    private int targetSubprogram;
    private Set<Integer> installed = Set.of();

    CallableStatement statement() { return statement; }

    void inspect(Connection connection, ClassLoader loader) throws ReflectiveOperationException, SQLException {
        prepareMethod(connection, loader);
        debugger = Class.forName("com.yashandb.jdbc.Debugger", false, loader);
        frameType = Class.forName("com.yashandb.jdbc.DebugFrame", false, loader);
        variableType = Class.forName("com.yashandb.jdbc.DebugVar", false, loader);
        debugger.getMethod("pdbgStart");
        debugger.getMethod("isDebugOn");
        debugger.getMethod("pdbgShowFrames");
        debugger.getMethod("pdbgShowFrameVariables");
    }
    private Method prepareMethod(Connection connection, ClassLoader loader)
        throws ReflectiveOperationException, SQLException {
        Class<?> type = Class.forName("com.yashandb.jdbc.YasConnection", false, loader);
        if (!type.isInstance(connection) && !connection.isWrapperFor(type))
            throw new SQLException("连接未提供崖山 JDBC 调试接口");
        return type.getMethod("createDebugStatement", String.class, long.class, int.class, int.class);
    }
    void prepare(Connection connection, ClassLoader loader, String invocation, long objectId,
                 int subprogram, int version) throws Exception {
        if (statement != null || invocation.isBlank() || objectId <= 0)
            throw new SQLException("例程调试目标无效");
        inspect(connection, loader);
        Method prepare = prepareMethod(connection, loader);
        Class<?> type = prepare.getDeclaringClass();
        Object nativeConnection = type.isInstance(connection) ? connection : connection.unwrap(type);
        statement = (CallableStatement) invoke(prepare, nativeConnection, invocation, objectId, subprogram, version);
        targetId = objectId;
        targetSubprogram = subprogram;
    }
    void start(Set<Integer> lines) throws Exception {
        updateBreakpoints(lines);
        debug("pdbgStart");
    }
    void advance(int action, Set<Integer> lines) throws Exception {
        if (!active()) throw new SQLException("调试会话已结束");
        updateBreakpoints(lines);
        switch (action) {
            case 2 -> { }
            case 3 -> debug("pdbgContinue");
            case 4 -> debug("pdbgStepInto");
            case 5 -> debug("pdbgStepNext");
            case 6 -> debug("pdbgStepOut");
            default -> throw new SQLException("无效的调试命令");
        }
    }
    private void updateBreakpoints(Set<Integer> lines) throws Exception {
        if (lines.equals(installed)) return;
        if (!installed.isEmpty()) debug("pdbgDeleteAllBreakpoints");
        Method add = debugger.getMethod("pdbgAddBreakpoint", long.class, int.class, int.class);
        for (int line : lines) invoke(add, statement, targetId, targetSubprogram, line);
        installed = Set.copyOf(lines);
    }
    private boolean active() throws Exception {
        return statement != null && Boolean.TRUE.equals(debug("isDebugOn"));
    }
    State state() throws Exception {
        if (!active()) {
            close();
            return new State(false, 0, 0, 0, List.of(), List.of());
        }
        var frames = new ArrayList<Frame>();
        for (Object item : (List<?>) debug("pdbgShowFrames")) {
            if (frames.size() == 128) break;
            frames.add(new Frame(text(member(frameType, item, "getClassInfo"), 512),
                text(member(frameType, item, "getMethodInfo"), 512),
                ((Number) member(frameType, item, "getLineNum")).intValue(),
                ((Number) member(frameType, item, "getBlockNo")).intValue()));
        }
        var variables = new ArrayList<Variable>();
        for (Object item : (List<?>) debug("pdbgShowFrameVariables")) {
            if (variables.size() == 512) break;
            int code = ((Number) member(variableType, item, "getDataType")).intValue();
            String type;
            try { type = JDBCType.valueOf(code).getName(); }
            catch (IllegalArgumentException custom) { type = Integer.toString(code); }
            Object value = member(variableType, item, "getVar");
            String display = value instanceof byte[] bytes ? HexFormat.of().formatHex(bytes, 0, Math.min(bytes.length, 2048))
                : text(value, 4096);
            variables.add(new Variable(text(member(variableType, item, "getName"), 512),
                type, display, value == null));
        }
        return new State(true, ((Number) debug("getRunObjectId")).longValue(),
            ((Number) debug("getRunSubprogramId")).intValue(),
            ((Number) debug("getRunLineNum")).intValue(), frames, variables);
    }
    void close() throws SQLException {
        if (statement == null) return;
        try (var closing = statement) {
            if (active()) debug("pdbgAbort");
        } catch (Exception error) {
            if (error instanceof SQLException sql) throw sql;
            throw new SQLException("崖山调试会话关闭失败", error);
        } finally {
            statement = null;
            installed = Set.of();
        }
    }
    private Object debug(String method) throws Exception {
        return member(debugger, statement, method);
    }
    private static Object member(Class<?> type, Object owner, String method) throws Exception {
        return invoke(type.getMethod(method), owner);
    }
    private static Object invoke(Method method, Object owner, Object... arguments) throws Exception {
        try {
            return method.invoke(owner, arguments);
        } catch (InvocationTargetException error) {
            if (error.getCause() instanceof Exception cause) throw cause;
            throw error;
        }
    }
    private static String text(Object value, int limit) {
        if (value == null) return "";
        var result = value.toString();
        if (result.length() <= limit) return result;
        int end = Character.isHighSurrogate(result.charAt(limit - 1)) ? limit - 1 : limit;
        return result.substring(0, end) + "…";
    }
}
