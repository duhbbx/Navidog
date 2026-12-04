package app.navidog.jdbc;

import java.lang.reflect.Method;
import java.sql.SQLException;
import java.util.Base64;
import java.util.Map;

final class Neo4jGraph {
    record Encoded(String text, boolean clipped) {}

    private final Class<?> node, relationship, path;
    private final Method elementId, properties, labels, relType, fromNode, toNode, nodes, relationships;

    Neo4jGraph(ClassLoader loader) throws SQLException {
        try {
            node = loader.loadClass("org.neo4j.jdbc.values.Node");
            relationship = loader.loadClass("org.neo4j.jdbc.values.Relationship");
            path = loader.loadClass("org.neo4j.jdbc.values.Path");
            elementId = node.getMethod("elementId");
            properties = node.getMethod("asMap");
            labels = node.getMethod("labels");
            relType = relationship.getMethod("type");
            fromNode = relationship.getMethod("startNodeElementId");
            toNode = relationship.getMethod("endNodeElementId");
            nodes = path.getMethod("nodes");
            relationships = path.getMethod("relationships");
        } catch (ReflectiveOperationException error) {
            throw new SQLException("当前 Neo4j JDBC JAR 缺少图数据类型接口", error);
        }
    }

    Encoded encode(Object value, int limit) throws SQLException {
        var output = new Json(limit);
        try {
            write(output, value, 0);
            return new Encoded(output.data.toString(), false);
        } catch (LimitReached ignored) {
            int end = output.data.length();
            if (end > 0 && Character.isHighSurrogate(output.data.charAt(end - 1))) --end;
            return new Encoded(output.data.substring(0, end) + "…", true);
        } catch (ReflectiveOperationException error) {
            throw new SQLException("无法读取 Neo4j 图结果", error);
        }
    }

    private void write(Json output, Object value, int depth) throws ReflectiveOperationException {
        if (depth >= 12) throw new LimitReached();
        if (value == null) output.add("null");
        else if (node.isInstance(value)) {
            output.add("{\"kind\":\"node\",\"id\":");
            output.string((String) elementId.invoke(value));
            output.add(",\"labels\":");
            write(output, labels.invoke(value), depth + 1);
            output.add(",\"properties\":");
            write(output, properties.invoke(value), depth + 1);
            output.add("}");
        } else if (relationship.isInstance(value)) {
            output.add("{\"kind\":\"relationship\",\"id\":");
            output.string((String) elementId.invoke(value));
            output.add(",\"source\":");
            output.string((String) fromNode.invoke(value));
            output.add(",\"target\":");
            output.string((String) toNode.invoke(value));
            output.add(",\"type\":");
            output.string((String) relType.invoke(value));
            output.add(",\"properties\":");
            write(output, properties.invoke(value), depth + 1);
            output.add("}");
        } else if (path.isInstance(value)) {
            output.add("{\"kind\":\"path\",\"nodes\":");
            write(output, nodes.invoke(value), depth + 1);
            output.add(",\"relationships\":");
            write(output, relationships.invoke(value), depth + 1);
            output.add("}");
        } else if (value instanceof Map<?,?> values) {
            output.add("{");
            boolean first = true;
            for (var entry : values.entrySet()) {
                if (!first) output.add(",");
                output.string(String.valueOf(entry.getKey()));
                output.add(":");
                write(output, entry.getValue(), depth + 1);
                first = false;
            }
            output.add("}");
        } else if (value instanceof Iterable<?> values) {
            output.add("[");
            boolean first = true;
            for (var item : values) {
                if (!first) output.add(",");
                write(output, item, depth + 1);
                first = false;
            }
            output.add("]");
        } else if (value instanceof byte[] bytes) {
            if (bytes.length > output.limit / 2) throw new LimitReached();
            output.string(Base64.getEncoder().encodeToString(bytes));
        } else if (value instanceof Boolean || value instanceof Number) {
            if ((value instanceof Double number && !Double.isFinite(number)) ||
                (value instanceof Float f && !Float.isFinite(f))) output.string(value.toString());
            else output.add(value.toString());
        } else output.string(value.toString());
    }

    private static final class LimitReached extends RuntimeException {
        @Override public synchronized Throwable fillInStackTrace() { return this; }
    }

    private static final class Json {
        private final StringBuilder data = new StringBuilder();
        private final int limit;
        Json(int limit) { this.limit = Math.max(1, limit - 1); }
        void add(String value) {
            if (data.length() + value.length() > limit) throw new LimitReached();
            data.append(value);
        }
        void string(String value) {
            add("\"");
            for (int i = 0; i < value.length(); ++i) {
                char c = value.charAt(i);
                if (c == '"') add("\\\"");
                else if (c == '\\') add("\\\\");
                else if (c < 32) add(String.format("\\u%04x", (int)c));
                else {
                    if (data.length() == limit) throw new LimitReached();
                    data.append(c);
                }
            }
            add("\"");
        }
    }
}
