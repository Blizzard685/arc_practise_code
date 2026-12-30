package org.json;

import java.util.ArrayList;
import java.util.List;

/** 主机侧最小 JSON 数组：与 {@link JSONObject} 共用一套解析/序列化。 */
public class JSONArray {
    private final List<Object> list;

    public JSONArray() { list = new ArrayList<>(); }

    public JSONArray(String s) {
        final Object v = new JSONObject.Parser(s).value();
        if (!(v instanceof List)) throw new IllegalArgumentException("这段文本不是 JSON 数组");
        //noinspection unchecked
        list = new ArrayList<>((List<Object>) v);
    }

    JSONArray(List<Object> l) { list = l; }

    List<Object> raw() { return list; }

    public int length() { return list.size(); }

    public Object get(int i) {
        if (i < 0 || i >= list.size()) throw new IllegalArgumentException("下标越界 " + i);
        return list.get(i);
    }

    public JSONObject getJSONObject(int i) {
        final Object v = get(i);
        if (!(v instanceof java.util.Map)) throw new IllegalArgumentException("下标 " + i + " 不是 JSON 对象");
        //noinspection unchecked
        return new JSONObject((java.util.Map<String, Object>) v);
    }

    public String getString(int i) {
        final Object v = get(i);
        if (v instanceof String) return (String) v;
        if (v instanceof Number || v instanceof Boolean) return String.valueOf(v);
        throw new IllegalArgumentException("下标 " + i + " 不是字符串");
    }

    public String optString(int i) { return optString(i, ""); }

    public String optString(int i, String def) {
        if (i < 0 || i >= list.size()) return def;
        final Object v = list.get(i);
        if (v instanceof String) return (String) v;
        if (v instanceof Number || v instanceof Boolean) return String.valueOf(v);
        return def;
    }

    public int optInt(int i) { return optInt(i, 0); }

    public int optInt(int i, int def) {
        if (i < 0 || i >= list.size()) return def;
        final Object v = list.get(i);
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

    public JSONArray put(Object v) { list.add(v); return this; }

    public JSONArray put(JSONObject v) { list.add(v == null ? null : v.raw()); return this; }

    @Override public String toString() { return JSONObject.write(list); }
}
