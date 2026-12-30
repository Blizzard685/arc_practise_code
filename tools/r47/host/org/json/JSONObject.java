package org.json;

import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

/**
 * 主机侧最小 JSON 实现：官方 `songs/songlist`（1 MB）要真解析，`songlistJson` 写产物时
 * `toString()` 也要出合法 JSON。
 *
 * <p>只实现 `PracticeGenerator` 实际用到的那十几个方法（查于 2026-12-09）。取值一律按
 * org.json 的口径：缺键返回 default；`getXxx` 缺键或类型不对就抛（这里是
 * {@link IllegalArgumentException}，不声明受检异常 —— 源码里没有 `catch (JSONException)`，
 * 声明受检异常反而会逼着改生产代码）。
 */
public class JSONObject {
    private final Map<String, Object> map = new LinkedHashMap<>();

    public JSONObject() {}

    public JSONObject(String s) {
        final Object v = new Parser(s).value();
        if (!(v instanceof Map)) throw new IllegalArgumentException("这段文本不是 JSON 对象");
        //noinspection unchecked
        map.putAll((Map<String, Object>) v);
    }

    JSONObject(Map<String, Object> m) { map.putAll(m); }

    Map<String, Object> raw() { return map; }

    // ------------------------------------------------------------ 取值

    public Object opt(String k) { return map.get(k); }

    public boolean has(String k) { return map.containsKey(k); }

    public int length() { return map.size(); }

    public String getString(String k) {
        final Object v = need(k);
        if (v instanceof String) return (String) v;
        if (v instanceof Number || v instanceof Boolean) return String.valueOf(v);
        throw new IllegalArgumentException("键 " + k + " 不是字符串");
    }

    public String optString(String k) { return optString(k, ""); }

    public String optString(String k, String def) {
        final Object v = map.get(k);
        if (v instanceof String) return (String) v;
        if (v instanceof Number || v instanceof Boolean) return String.valueOf(v);
        return def;
    }

    public int optInt(String k) { return optInt(k, 0); }

    public int optInt(String k, int def) {
        final Object v = map.get(k);
        if (v instanceof Number) return ((Number) v).intValue();
        if (v instanceof String) {
            try {
                return (int) Double.parseDouble(((String) v).trim());
            } catch (NumberFormatException ignored) {
                return def;
            }
        }
        return def;
    }

    public double optDouble(String k) { return optDouble(k, 0.0); }

    public double optDouble(String k, double def) {
        final Object v = map.get(k);
        if (v instanceof Number) return ((Number) v).doubleValue();
        if (v instanceof String) {
            try {
                return Double.parseDouble(((String) v).trim());
            } catch (NumberFormatException ignored) {
                return def;
            }
        }
        return def;
    }

    public boolean optBoolean(String k) { return optBoolean(k, false); }

    public boolean optBoolean(String k, boolean def) {
        final Object v = map.get(k);
        if (v instanceof Boolean) return (Boolean) v;
        if (v instanceof String) {
            final String s = ((String) v).trim();
            if (s.equalsIgnoreCase("true")) return true;
            if (s.equalsIgnoreCase("false")) return false;
        }
        return def;
    }

    public JSONObject getJSONObject(String k) {
        final Object v = need(k);
        if (!(v instanceof Map)) throw new IllegalArgumentException("键 " + k + " 不是 JSON 对象");
        //noinspection unchecked
        return new JSONObject((Map<String, Object>) v);
    }

    public JSONObject optJSONObject(String k) {
        final Object v = map.get(k);
        //noinspection unchecked
        return v instanceof Map ? new JSONObject((Map<String, Object>) v) : null;
    }

    public JSONArray getJSONArray(String k) {
        final Object v = need(k);
        if (!(v instanceof List)) throw new IllegalArgumentException("键 " + k + " 不是 JSON 数组");
        //noinspection unchecked
        return new JSONArray((List<Object>) v);
    }

    public JSONArray optJSONArray(String k) {
        final Object v = map.get(k);
        //noinspection unchecked
        return v instanceof List ? new JSONArray((List<Object>) v) : null;
    }

    private Object need(String k) {
        if (!map.containsKey(k)) throw new IllegalArgumentException("没有键 " + k);
        return map.get(k);
    }

    // ------------------------------------------------------------ 写入

    public JSONObject put(String k, Object v) { map.put(k, v); return this; }
    public JSONObject put(String k, int v) { map.put(k, (long) v); return this; }
    public JSONObject put(String k, long v) { map.put(k, v); return this; }
    public JSONObject put(String k, double v) { map.put(k, v); return this; }
    public JSONObject put(String k, boolean v) { map.put(k, v); return this; }
    public JSONObject put(String k, JSONObject v) { map.put(k, v == null ? null : v.raw()); return this; }
    public JSONObject put(String k, JSONArray v) { map.put(k, v == null ? null : v.raw()); return this; }

    // ------------------------------------------------------------ 序列化

    @Override public String toString() { return write(map); }

    static String write(Object v) {
        final StringBuilder sb = new StringBuilder();
        writeTo(sb, v);
        return sb.toString();
    }

    private static void writeTo(StringBuilder sb, Object v) {
        if (v == null) {
            sb.append("null");
        } else if (v instanceof String) {
            quote(sb, (String) v);
        } else if (v instanceof Boolean) {
            sb.append(v.toString());
        } else if (v instanceof Double || v instanceof Float) {
            final double d = ((Number) v).doubleValue();
            // JSON 没有 NaN / Infinity；写出去会让游戏侧解析炸掉。
            sb.append(Double.isNaN(d) || Double.isInfinite(d) ? "null" : Double.toString(d));
        } else if (v instanceof Number) {
            sb.append(v.toString());
        } else if (v instanceof Map) {
            sb.append('{');
            boolean first = true;
            //noinspection unchecked
            for (Map.Entry<String, Object> e : ((Map<String, Object>) v).entrySet()) {
                if (!first) sb.append(',');
                first = false;
                quote(sb, e.getKey());
                sb.append(':');
                writeTo(sb, e.getValue());
            }
            sb.append('}');
        } else if (v instanceof List) {
            sb.append('[');
            boolean first = true;
            for (Object o : (List<?>) v) {
                if (!first) sb.append(',');
                first = false;
                writeTo(sb, o);
            }
            sb.append(']');
        } else {
            quote(sb, String.valueOf(v));
        }
    }

    private static void quote(StringBuilder sb, String s) {
        sb.append('"');
        for (int i = 0; i < s.length(); i++) {
            final char c = s.charAt(i);
            switch (c) {
                case '"': sb.append("\\\""); break;
                case '\\': sb.append("\\\\"); break;
                case '\n': sb.append("\\n"); break;
                case '\r': sb.append("\\r"); break;
                case '\t': sb.append("\\t"); break;
                case '\b': sb.append("\\b"); break;
                case '\f': sb.append("\\f"); break;
                default:
                    if (c < 0x20) sb.append(String.format("\\u%04x", (int) c));
                    else sb.append(c);
            }
        }
        sb.append('"');
    }

    // ------------------------------------------------------------ 解析

    static final class Parser {
        private final String s;
        private int i = 0;

        Parser(String s) { this.s = s; }

        Object value() {
            ws();
            if (i >= s.length()) throw new IllegalArgumentException("JSON 意外结束 @" + i);
            final char c = s.charAt(i);
            if (c == '{') return object();
            if (c == '[') return array();
            if (c == '"') return string();
            if (s.startsWith("true", i)) { i += 4; return Boolean.TRUE; }
            if (s.startsWith("false", i)) { i += 5; return Boolean.FALSE; }
            if (s.startsWith("null", i)) { i += 4; return null; }
            return number();
        }

        private void ws() {
            while (i < s.length() && Character.isWhitespace(s.charAt(i))) i++;
        }

        private Map<String, Object> object() {
            final Map<String, Object> m = new LinkedHashMap<>();
            i++; // {
            ws();
            if (i < s.length() && s.charAt(i) == '}') { i++; return m; }
            while (true) {
                ws();
                if (i >= s.length() || s.charAt(i) != '"') throw new IllegalArgumentException("要键名 @" + i);
                final String k = string();
                ws();
                if (i >= s.length() || s.charAt(i) != ':') throw new IllegalArgumentException("要冒号 @" + i);
                i++;
                m.put(k, value());
                ws();
                if (i >= s.length()) throw new IllegalArgumentException("对象没闭合");
                final char c = s.charAt(i);
                if (c == ',') { i++; continue; }
                if (c == '}') { i++; return m; }
                throw new IllegalArgumentException("对象里出现意外字符 '" + c + "' @" + i);
            }
        }

        private List<Object> array() {
            final List<Object> l = new ArrayList<>();
            i++; // [
            ws();
            if (i < s.length() && s.charAt(i) == ']') { i++; return l; }
            while (true) {
                l.add(value());
                ws();
                if (i >= s.length()) throw new IllegalArgumentException("数组没闭合");
                final char c = s.charAt(i);
                if (c == ',') { i++; continue; }
                if (c == ']') { i++; return l; }
                throw new IllegalArgumentException("数组里出现意外字符 '" + c + "' @" + i);
            }
        }

        private String string() {
            i++; // 开头的引号
            final StringBuilder sb = new StringBuilder();
            while (i < s.length()) {
                final char c = s.charAt(i++);
                if (c == '"') return sb.toString();
                if (c != '\\') { sb.append(c); continue; }
                if (i >= s.length()) break;
                final char e = s.charAt(i++);
                switch (e) {
                    case '"': sb.append('"'); break;
                    case '\\': sb.append('\\'); break;
                    case '/': sb.append('/'); break;
                    case 'b': sb.append('\b'); break;
                    case 'f': sb.append('\f'); break;
                    case 'n': sb.append('\n'); break;
                    case 'r': sb.append('\r'); break;
                    case 't': sb.append('\t'); break;
                    case 'u':
                        if (i + 4 > s.length()) throw new IllegalArgumentException("\\u 不完整");
                        sb.append((char) Integer.parseInt(s.substring(i, i + 4), 16));
                        i += 4;
                        break;
                    default: throw new IllegalArgumentException("未知转义 \\" + e);
                }
            }
            throw new IllegalArgumentException("字符串没闭合");
        }

        private Object number() {
            final int start = i;
            if (i < s.length() && (s.charAt(i) == '-' || s.charAt(i) == '+')) i++;
            boolean fp = false;
            while (i < s.length()) {
                final char c = s.charAt(i);
                if (c >= '0' && c <= '9') { i++; continue; }
                if (c == '.' || c == 'e' || c == 'E' || c == '-' || c == '+') { fp |= (c == '.' || c == 'e' || c == 'E'); i++; continue; }
                break;
            }
            if (start == i) throw new IllegalArgumentException("数字为空 @" + i);
            final String t = s.substring(start, i);
            return fp ? (Object) Double.valueOf(t) : (Object) Long.valueOf(t);
        }
    }
}
