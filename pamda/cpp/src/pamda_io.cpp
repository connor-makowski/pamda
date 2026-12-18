#include "pamda_io.hpp"

#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

#if defined(_MSC_VER)
template <typename T>
static inline T __builtin_expect(T val, long) noexcept {
    return val;
}
#endif

namespace pamda_cpp {

// ----------------------------------------------------------------------------
// Portable locale-independent float parse/format helpers
// (Apple libc++ restricts floating-point std::from_chars/to_chars on macOS < 26/13.3)
// ----------------------------------------------------------------------------
static inline bool parse_double_exact(const char* first, const char* last, double& out) {
#if !defined(__APPLE__)
    auto res = std::from_chars(first, last, out);
    return res.ec == std::errc() && res.ptr == last;
#else
    char stack_buf[64];
    size_t len = (size_t)(last - first);
    std::string heap_buf;
    const char* cstr;
    if (len < sizeof(stack_buf)) {
        std::memcpy(stack_buf, first, len);
        stack_buf[len] = '\0';
        cstr = stack_buf;
    } else {
        heap_buf.assign(first, len);
        cstr = heap_buf.c_str();
    }
    char* endptr = nullptr;
    double val = PyOS_string_to_double(cstr, &endptr, nullptr);
    if (val == -1.0 && PyErr_Occurred()) {
        PyErr_Clear();
        return false;
    }
    if (endptr != cstr + len) return false;
    out = val;
    return true;
#endif
}

static inline void append_double_repr(std::string& out, double d) {
#if !defined(__APPLE__)
    char buf[32];
    auto res = std::to_chars(buf, buf + sizeof(buf), d);
    size_t len = (size_t)(res.ptr - buf);
    out.append(buf, len);
    bool has_dot_or_exp = false;
    for (size_t i = 0; i < len; ++i) {
        if (buf[i] == '.' || buf[i] == 'e' || buf[i] == 'E') {
            has_dot_or_exp = true;
            break;
        }
    }
    if (!has_dot_or_exp) out.append(".0", 2);
#else
    char* s = PyOS_double_to_string(d, 'r', 0, Py_DTSF_ADD_DOT_0, nullptr);
    if (s) {
        out.append(s);
        PyMem_Free(s);
    }
#endif
}

static inline PyObject* io_new_presized_dict(Py_ssize_t minused) {
#if !defined(Py_LIMITED_API)
    return _PyDict_NewPresized(minused);
#else
    (void)minused;
    return PyDict_New();
#endif
}

static inline PyObject* io_list_get(PyObject* list, Py_ssize_t i) {
#if !defined(Py_LIMITED_API)
    return PyList_GET_ITEM(list, i);
#else
    return PyList_GetItem(list, i);
#endif
}

static inline Py_ssize_t io_list_size(PyObject* list) {
#if !defined(Py_LIMITED_API)
    return PyList_GET_SIZE(list);
#else
    return PyList_Size(list);
#endif
}

static inline void io_list_set_steal(PyObject* list, Py_ssize_t i, PyObject* item) {
#if !defined(Py_LIMITED_API)
    PyList_SET_ITEM(list, i, item);
#else
    PyList_SetItem(list, i, item);
#endif
}

// ============================================================================
// 1. read_json(filename) — Zero-dep C++ UTF-8 JSON parser -> PyObject*
// ============================================================================
namespace fast_json {

struct KeyCacheEntry {
    uint64_t fnv_hash;
    uint32_t len;
    PyObject* py_str;
    char inline_buf[48];
};

static constexpr size_t KEY_CACHE_SIZE = 256;
static constexpr size_t KEY_CACHE_MASK = KEY_CACHE_SIZE - 1;

static inline uint64_t fnv1a(const char* p, size_t len) noexcept {
    uint64_t h = 14695981039346656037ULL;
    for (size_t i = 0; i < len; ++i) {
        h ^= (unsigned char)p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static inline bool has_special_in_chunk(uint64_t w) noexcept {
    if (w & 0x8080808080808080ULL) return true;
    uint64_t xq = w ^ 0x2222222222222222ULL;
    if ((xq - 0x0101010101010101ULL) & ~xq & 0x8080808080808080ULL) return true;
    uint64_t xb = w ^ 0x5C5C5C5C5C5C5C5CULL;
    if ((xb - 0x0101010101010101ULL) & ~xb & 0x8080808080808080ULL) return true;
    return false;
}

struct Parser {
    const char* p;
    const char* end;
    Py_ssize_t last_dict_size = 8;
    KeyCacheEntry key_cache[KEY_CACHE_SIZE];

    Parser(const char* data, size_t len) : p(data), end(data + len) {
        std::memset(key_cache, 0, sizeof(key_cache));
    }

    ~Parser() {
        for (size_t i = 0; i < KEY_CACHE_SIZE; ++i) {
            Py_XDECREF(key_cache[i].py_str);
        }
    }

    inline void skip_ws() noexcept {
        while (p < end && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t')) {
            ++p;
        }
    }

    inline void scan_ascii_fast() noexcept {
        while (p + 8 <= end) {
            uint64_t w;
            std::memcpy(&w, p, 8);
            if (has_special_in_chunk(w)) break;
            p += 8;
        }
    }

    PyObject* parse_string_slow(const char* start) {
        std::string buf(start, (size_t)(p - start));
        while (p < end) {
            unsigned char c = (unsigned char)*p++;
            if (c == '"') {
                return PyUnicode_DecodeUTF8(buf.data(), (Py_ssize_t)buf.size(), "strict");
            }
            if (c == '\\') {
                if (p >= end) {
                    PyErr_SetString(PyExc_ValueError, "Unterminated escape in JSON string");
                    return nullptr;
                }
                char esc = *p++;
                switch (esc) {
                    case '"': buf.push_back('"'); break;
                    case '\\': buf.push_back('\\'); break;
                    case '/': buf.push_back('/'); break;
                    case 'b': buf.push_back('\b'); break;
                    case 'f': buf.push_back('\f'); break;
                    case 'n': buf.push_back('\n'); break;
                    case 'r': buf.push_back('\r'); break;
                    case 't': buf.push_back('\t'); break;
                    case 'u': {
                        if (p + 4 > end) {
                            PyErr_SetString(PyExc_ValueError, "Invalid \\u escape");
                            return nullptr;
                        }
                        uint32_t cp = 0;
                        for (int i = 0; i < 4; ++i) {
                            char ch = *p++;
                            cp <<= 4;
                            if (ch >= '0' && ch <= '9') cp |= (uint32_t)(ch - '0');
                            else if (ch >= 'a' && ch <= 'f') cp |= (uint32_t)(ch - 'a' + 10);
                            else if (ch >= 'A' && ch <= 'F') cp |= (uint32_t)(ch - 'A' + 10);
                            else {
                                PyErr_SetString(PyExc_ValueError, "Invalid hex digit in \\u escape");
                                return nullptr;
                            }
                        }
                        if (cp >= 0xD800 && cp <= 0xDBFF && p + 6 <= end && p[0] == '\\' && p[1] == 'u') {
                            p += 2;
                            uint32_t low = 0;
                            for (int i = 0; i < 4; ++i) {
                                char ch = *p++;
                                low <<= 4;
                                if (ch >= '0' && ch <= '9') low |= (uint32_t)(ch - '0');
                                else if (ch >= 'a' && ch <= 'f') low |= (uint32_t)(ch - 'a' + 10);
                                else if (ch >= 'A' && ch <= 'F') low |= (uint32_t)(ch - 'A' + 10);
                                else {
                                    PyErr_SetString(PyExc_ValueError, "Invalid hex digit in surrogate");
                                    return nullptr;
                                }
                            }
                            cp = 0x10000u + (((cp - 0xD800u) << 10) | (low - 0xDC00u));
                        }
                        if (cp < 0x80) {
                            buf.push_back((char)cp);
                        } else if (cp < 0x800) {
                            buf.push_back((char)(0xC0 | (cp >> 6)));
                            buf.push_back((char)(0x80 | (cp & 0x3F)));
                        } else if (cp < 0x10000) {
                            buf.push_back((char)(0xE0 | (cp >> 12)));
                            buf.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
                            buf.push_back((char)(0x80 | (cp & 0x3F)));
                        } else {
                            buf.push_back((char)(0xF0 | (cp >> 18)));
                            buf.push_back((char)(0x80 | ((cp >> 12) & 0x3F)));
                            buf.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
                            buf.push_back((char)(0x80 | (cp & 0x3F)));
                        }
                        break;
                    }
                    default:
                        PyErr_SetString(PyExc_ValueError, "Invalid escape character in JSON string");
                        return nullptr;
                }
            } else {
                buf.push_back((char)c);
            }
        }
        PyErr_SetString(PyExc_ValueError, "Unterminated JSON string");
        return nullptr;
    }

    inline PyObject* parse_string() {
        ++p;
        const char* start = p;
        scan_ascii_fast();
        while (p < end) {
            unsigned char c = (unsigned char)*p;
            if (__builtin_expect(c == '"', 0)) {
                Py_ssize_t len = (Py_ssize_t)(p - start);
                ++p;
                return PyUnicode_FromStringAndSize(start, len);
            }
            if (__builtin_expect(c == '\\' || c >= 0x80, 0)) {
                return parse_string_slow(start);
            }
            ++p;
        }
        PyErr_SetString(PyExc_ValueError, "Unterminated JSON string");
        return nullptr;
    }

    inline PyObject* parse_key(bool& out_owned) {
        ++p;
        const char* start = p;
        scan_ascii_fast();
        while (p < end) {
            unsigned char c = (unsigned char)*p;
            if (__builtin_expect(c == '"', 0)) {
                size_t len = (size_t)(p - start);
                ++p;
                if (__builtin_expect(len <= 48, 1)) {
                    uint64_t h = fnv1a(start, len);
                    KeyCacheEntry& entry = key_cache[h & KEY_CACHE_MASK];
                    if (__builtin_expect(
                            entry.py_str != nullptr &&
                            entry.fnv_hash == h &&
                            entry.len == len &&
                            std::memcmp(entry.inline_buf, start, len) == 0, 1)) {
                        out_owned = false;
                        return entry.py_str;
                    }
                    PyObject* s = PyUnicode_FromStringAndSize(start, (Py_ssize_t)len);
                    if (!s) return nullptr;
                    if (PyObject_Hash(s) == -1) { Py_DECREF(s); return nullptr; }
                    Py_XDECREF(entry.py_str);
                    entry.fnv_hash = h;
                    entry.len = (uint32_t)len;
                    entry.py_str = s;
                    std::memcpy(entry.inline_buf, start, len);
                    out_owned = false;
                    return s;
                }
                out_owned = true;
                return PyUnicode_FromStringAndSize(start, (Py_ssize_t)len);
            }
            if (__builtin_expect(c == '\\' || c >= 0x80, 0)) {
                out_owned = true;
                return parse_string_slow(start);
            }
            ++p;
        }
        PyErr_SetString(PyExc_ValueError, "Unterminated JSON key");
        return nullptr;
    }

    inline PyObject* parse_number() {
        const char* start = p;
        bool neg = false;
        if (*p == '-') {
            neg = true;
            ++p;
            if (p + 8 <= end && std::memcmp(p, "Infinity", 8) == 0) {
                p += 8;
                return PyFloat_FromDouble(-std::numeric_limits<double>::infinity());
            }
        }
        const char* digits_start = p;
        uint64_t val = 0;
        while (p < end && *p >= '0' && *p <= '9') {
            val = val * 10 + (uint64_t)(*p - '0');
            ++p;
        }
        size_t n_digits = (size_t)(p - digits_start);
        bool is_float = false;
        if (p < end && (*p == '.' || *p == 'e' || *p == 'E')) {
            is_float = true;
            if (*p == '.') {
                ++p;
                const char* frac_start = p;
                while (p < end && *p >= '0' && *p <= '9') ++p;
                if (p == frac_start) {
                    PyErr_SetString(PyExc_ValueError, "Invalid JSON float: missing digits after '.'");
                    return nullptr;
                }
            }
            if (p < end && (*p == 'e' || *p == 'E')) {
                ++p;
                if (p < end && (*p == '+' || *p == '-')) ++p;
                const char* exp_start = p;
                while (p < end && *p >= '0' && *p <= '9') ++p;
                if (p == exp_start) {
                    PyErr_SetString(PyExc_ValueError, "Invalid JSON float: missing exponent digits");
                    return nullptr;
                }
            }
        }

        if (!is_float) {
            if (__builtin_expect(n_digits > 0 && n_digits <= 18, 1)) {
                long long signed_val = neg ? -(long long)val : (long long)val;
                return PyLong_FromLongLong(signed_val);
            }
            if (n_digits == 0) {
                PyErr_SetString(PyExc_ValueError, "Invalid JSON number");
                return nullptr;
            }
            std::string tmp(start, (size_t)(p - start));
            return PyLong_FromString(tmp.c_str(), nullptr, 10);
        }

        double d = 0.0;
        if (__builtin_expect(parse_double_exact(start, p, d), 1)) {
            return PyFloat_FromDouble(d);
        }
        PyErr_SetString(PyExc_ValueError, "Invalid JSON float");
        return nullptr;
    }

    int depth = 0;
    static constexpr int MAX_JSON_DEPTH = 256;

    PyObject* parse_array() {
        if (++depth > MAX_JSON_DEPTH) {
            --depth;
            PyErr_SetString(PyExc_ValueError, "Maximum JSON nesting depth exceeded");
            return nullptr;
        }
        ++p;
        skip_ws();
        if (p < end && *p == ']') {
            ++p;
            --depth;
            return PyList_New(0);
        }
        PyObject* stack_buf[32];
        std::vector<PyObject*> heap_buf;
        size_t count = 0;

        auto cleanup = [&]() {
            --depth;
            if (heap_buf.empty()) {
                for (size_t i = 0; i < count; ++i) Py_DECREF(stack_buf[i]);
            } else {
                for (PyObject* o : heap_buf) Py_DECREF(o);
            }
        };

        while (true) {
            PyObject* item = parse_value();
            if (!item) { cleanup(); return nullptr; }
            if (heap_buf.empty()) {
                if (count < 32) {
                    stack_buf[count++] = item;
                } else {
                    heap_buf.reserve(64);
                    heap_buf.assign(stack_buf, stack_buf + 32);
                    heap_buf.push_back(item);
                    count = 33;
                }
            } else {
                heap_buf.push_back(item);
                ++count;
            }
            skip_ws();
            if (p < end && *p == ',') { ++p; skip_ws(); continue; }
            if (p < end && *p == ']') {
                ++p;
                PyObject* list = PyList_New((Py_ssize_t)count);
                if (!list) { cleanup(); return nullptr; }
                PyObject** src = heap_buf.empty() ? stack_buf : heap_buf.data();
                for (size_t i = 0; i < count; ++i) {
                    io_list_set_steal(list, (Py_ssize_t)i, src[i]);
                }
                --depth;
                return list;
            }
            cleanup();
            PyErr_SetString(PyExc_ValueError, "Expected ',' or ']' in JSON array");
            return nullptr;
        }
    }

    PyObject* parse_object() {
        if (++depth > MAX_JSON_DEPTH) {
            --depth;
            PyErr_SetString(PyExc_ValueError, "Maximum JSON nesting depth exceeded");
            return nullptr;
        }
        ++p;
        skip_ws();
        if (p < end && *p == '}') { ++p; --depth; return PyDict_New(); }
        PyObject* dict = io_new_presized_dict(last_dict_size);
        if (!dict) { --depth; return nullptr; }
        Py_ssize_t count = 0;

        while (true) {
            if (p >= end || *p != '"') {
                Py_DECREF(dict);
                --depth;
                PyErr_SetString(PyExc_ValueError, "Expected string key in JSON object");
                return nullptr;
            }
            bool key_owned = false;
            PyObject* key = parse_key(key_owned);
            if (!key) { Py_DECREF(dict); --depth; return nullptr; }
            skip_ws();
            if (p >= end || *p != ':') {
                if (key_owned) Py_DECREF(key);
                Py_DECREF(dict);
                --depth;
                PyErr_SetString(PyExc_ValueError, "Expected ':' in JSON object");
                return nullptr;
            }
            ++p;
            skip_ws();
            PyObject* val = parse_value();
            if (!val) {
                if (key_owned) Py_DECREF(key);
                Py_DECREF(dict);
                --depth;
                return nullptr;
            }
            int rc = PyDict_SetItem(dict, key, val);
            Py_DECREF(val);
            if (key_owned) Py_DECREF(key);
            if (rc < 0) { Py_DECREF(dict); --depth; return nullptr; }
            ++count;
            skip_ws();
            if (p < end && *p == ',') { ++p; skip_ws(); continue; }
            if (p < end && *p == '}') {
                ++p;
                if (count > 0 && count <= 64) last_dict_size = count;
                --depth;
                return dict;
            }
            Py_DECREF(dict);
            --depth;
            PyErr_SetString(PyExc_ValueError, "Expected ',' or '}' in JSON object");
            return nullptr;
        }
    }

    PyObject* parse_value() {
        skip_ws();
        if (p >= end) {
            PyErr_SetString(PyExc_ValueError, "Unexpected end of JSON");
            return nullptr;
        }
        char c = *p;
        if (c == '"') return parse_string();
        if (c == '{') return parse_object();
        if (c == '[') return parse_array();
        if ((c >= '0' && c <= '9') || c == '-') return parse_number();
        if (c == 't' && p + 4 <= end && std::memcmp(p, "true", 4) == 0) { p += 4; Py_RETURN_TRUE; }
        if (c == 'f' && p + 5 <= end && std::memcmp(p, "false", 5) == 0) { p += 5; Py_RETURN_FALSE; }
        if (c == 'n' && p + 4 <= end && std::memcmp(p, "null", 4) == 0) { p += 4; Py_RETURN_NONE; }
        if (c == 'N' && p + 3 <= end && std::memcmp(p, "NaN", 3) == 0) { p += 3; Py_RETURN_NONE; }
        if (c == 'I' && p + 8 <= end && std::memcmp(p, "Infinity", 8) == 0) {
            p += 8;
            return PyFloat_FromDouble(std::numeric_limits<double>::infinity());
        }
        PyErr_SetString(PyExc_ValueError, "Unexpected character in JSON");
        return nullptr;
    }
};

// ============================================================================
// 2. write_json(filename, data, pretty) — Zero-dep C++ PyObject* serializer
// ============================================================================
struct Serializer {
    std::string out;
    bool pretty;

    explicit Serializer(bool pretty_) : pretty(pretty_) {
        out.reserve(4096);
    }

    inline void write_indent(int depth) {
        out.push_back('\n');
        out.append((size_t)(depth * 4), ' ');
    }

    void write_escaped_str(const char* s, Py_ssize_t len) {
        out.push_back('"');
        const char* p = s;
        const char* end = s + len;
        const char* chunk = p;
        while (p < end) {
            unsigned char c = (unsigned char)*p;
            if (__builtin_expect(c >= 0x20 && c != '"' && c != '\\', 1)) {
                ++p;
                continue;
            }
            if (p > chunk) out.append(chunk, (size_t)(p - chunk));
            switch (c) {
                case '"':  out.append("\\\"", 2); break;
                case '\\': out.append("\\\\", 2); break;
                case '\b': out.append("\\b", 2); break;
                case '\f': out.append("\\f", 2); break;
                case '\n': out.append("\\n", 2); break;
                case '\r': out.append("\\r", 2); break;
                case '\t': out.append("\\t", 2); break;
                default: {
                    static constexpr char hex[] = "0123456789abcdef";
                    char esc[6] = {'\\', 'u', '0', '0', hex[c >> 4], hex[c & 0xF]};
                    out.append(esc, 6);
                    break;
                }
            }
            ++p;
            chunk = p;
        }
        if (p > chunk) out.append(chunk, (size_t)(p - chunk));
        out.push_back('"');
    }

    bool write_key(PyObject* key) {
        if (__builtin_expect(PyUnicode_Check(key), 1)) {
            Py_ssize_t len = 0;
            const char* s = PyUnicode_AsUTF8AndSize(key, &len);
            if (!s) return false;
            write_escaped_str(s, len);
            return true;
        }
        if (key == Py_None) { out.append("\"null\"", 6); return true; }
        if (PyBool_Check(key)) {
            if (key == Py_True) out.append("\"true\"", 6);
            else out.append("\"false\"", 7);
            return true;
        }
        if (PyLong_Check(key) || PyFloat_Check(key)) {
            PyObject* s_obj = PyObject_Str(key);
            if (!s_obj) return false;
            Py_ssize_t len = 0;
            const char* s = PyUnicode_AsUTF8AndSize(s_obj, &len);
            if (!s) { Py_DECREF(s_obj); return false; }
            write_escaped_str(s, len);
            Py_DECREF(s_obj);
            return true;
        }
        PyErr_SetString(PyExc_TypeError, "keys must be str, int, float, bool or None");
        return false;
    }

    bool write_value(PyObject* obj, int depth) {
        if (__builtin_expect(depth > 256, 0)) {
            PyErr_SetString(PyExc_ValueError, "Circular reference detected or maximum JSON nesting depth exceeded");
            return false;
        }
        if (obj == Py_None) {
            out.append("null", 4);
            return true;
        }
        if (PyBool_Check(obj)) {
            if (obj == Py_True) out.append("true", 4);
            else out.append("false", 5);
            return true;
        }
        if (PyUnicode_Check(obj)) {
            Py_ssize_t len = 0;
            const char* s = PyUnicode_AsUTF8AndSize(obj, &len);
            if (!s) return false;
            write_escaped_str(s, len);
            return true;
        }
        if (PyLong_Check(obj)) {
            int overflow = 0;
            long long v = PyLong_AsLongLongAndOverflow(obj, &overflow);
            if (__builtin_expect(overflow == 0 && !(v == -1 && PyErr_Occurred()), 1)) {
                char buf[32];
                auto res = std::to_chars(buf, buf + sizeof(buf), v);
                out.append(buf, (size_t)(res.ptr - buf));
                return true;
            }
            if (PyErr_Occurred()) return false;
            PyObject* s_obj = PyObject_Str(obj);
            if (!s_obj) return false;
            Py_ssize_t len = 0;
            const char* s = PyUnicode_AsUTF8AndSize(s_obj, &len);
            if (!s) { Py_DECREF(s_obj); return false; }
            out.append(s, (size_t)len);
            Py_DECREF(s_obj);
            return true;
        }
        if (PyFloat_Check(obj)) {
            double d = PyFloat_AsDouble(obj);
            if (std::isnan(d)) { out.append("NaN", 3); return true; }
            if (std::isinf(d)) {
                if (d < 0) out.append("-Infinity", 9);
                else out.append("Infinity", 8);
                return true;
            }
            append_double_repr(out, d);
            return true;
        }
        if (PyDict_Check(obj)) {
            Py_ssize_t sz = PyDict_Size(obj);
            if (sz == 0) { out.append("{}", 2); return true; }
            out.push_back('{');
            Py_ssize_t pos = 0;
            PyObject *k = nullptr, *v = nullptr;
            bool first = true;
            while (PyDict_Next(obj, &pos, &k, &v)) {
                if (!first) {
                    out.push_back(',');
                    if (!pretty) out.push_back(' ');
                }
                first = false;
                if (pretty) write_indent(depth + 1);
                if (!write_key(k)) return false;
                out.append(": ", 2);
                if (!write_value(v, depth + 1)) return false;
            }
            if (pretty) write_indent(depth);
            out.push_back('}');
            return true;
        }
        if (PyList_Check(obj)) {
            Py_ssize_t sz = io_list_size(obj);
            if (sz == 0) { out.append("[]", 2); return true; }
            out.push_back('[');
            for (Py_ssize_t i = 0; i < sz; ++i) {
                if (i > 0) {
                    out.push_back(',');
                    if (!pretty) out.push_back(' ');
                }
                if (pretty) write_indent(depth + 1);
                if (!write_value(io_list_get(obj, i), depth + 1)) return false;
            }
            if (pretty) write_indent(depth);
            out.push_back(']');
            return true;
        }
        if (PyTuple_Check(obj)) {
            Py_ssize_t sz = PyTuple_Size(obj);
            if (sz == 0) { out.append("[]", 2); return true; }
            out.push_back('[');
            for (Py_ssize_t i = 0; i < sz; ++i) {
                if (i > 0) {
                    out.push_back(',');
                    if (!pretty) out.push_back(' ');
                }
                if (pretty) write_indent(depth + 1);
                if (!write_value(PyTuple_GetItem(obj, i), depth + 1)) return false;
            }
            if (pretty) write_indent(depth);
            out.push_back(']');
            return true;
        }
        PyErr_Format(PyExc_TypeError, "Object of type %s is not JSON serializable", Py_TYPE(obj)->tp_name);
        return false;
    }
};

} // namespace fast_json

// ============================================================================
// 3. read_csv — Zero-dep C++ RFC-4180 CSV parser + fast auto-caster
// ============================================================================
namespace fast_csv {

static inline bool eq_ci(const char* s, size_t len, const char* target, size_t tlen) noexcept {
    if (len != tlen) return false;
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (c >= 'A' && c <= 'Z') c = (unsigned char)(c - 'A' + 'a');
        if (c != (unsigned char)target[i]) return false;
    }
    return true;
}

static inline PyObject* cast_cell(const char* s, size_t len) {
    if (len == 0) Py_RETURN_NONE;
    if (len == 4) {
        if (eq_ci(s, 4, "none", 4) || eq_ci(s, 4, "null", 4)) Py_RETURN_NONE;
        if (eq_ci(s, 4, "true", 4)) Py_RETURN_TRUE;
    } else if (len == 5 && eq_ci(s, 5, "false", 5)) {
        Py_RETURN_FALSE;
    }

    // Quick reject for non-numeric first char
    char c0 = s[0];
    if ((c0 >= '0' && c0 <= '9') || c0 == '-' || c0 == '+' || c0 == '.' || c0 == ' ') {
        // Trim surrounding whitespace for float()/int() parity
        const char* a = s;
        const char* b = s + len;
        while (a < b && (*a == ' ' || *a == '\t')) ++a;
        while (b > a && (b[-1] == ' ' || b[-1] == '\t')) --b;
        size_t tlen = (size_t)(b - a);
        if (tlen > 0) {
            // Fast int check
            const char* q = a;
            bool neg = false;
            if (*q == '-' || *q == '+') { neg = (*q == '-'); ++q; }
            const char* ds = q;
            uint64_t ival = 0;
            while (q < b && *q >= '0' && *q <= '9') {
                ival = ival * 10 + (uint64_t)(*q - '0');
                ++q;
            }
            if (q == b && q > ds && (size_t)(q - ds) <= 18) {
                long long sv = neg ? -(long long)ival : (long long)ival;
                return PyLong_FromLongLong(sv);
            }
            // Float check
            double d = 0.0;
            const char* fa = (*a == '+') ? (a + 1) : a;
            if (parse_double_exact(fa, b, d) && std::isfinite(d)) {
                double tr = std::trunc(d);
                if (tr == d && d >= -9007199254740992.0 && d <= 9007199254740992.0) {
                    return PyLong_FromLongLong((long long)d);
                }
                return PyFloat_FromDouble(d);
            }
        }
    }

    return PyUnicode_DecodeUTF8(s, (Py_ssize_t)len, "strict");
}

struct CsvRow {
    // Store parsed fields as (offset, len) into either original buffer or unescaped_buf
    std::vector<std::pair<const char*, size_t>> fields;
};

static bool parse_csv_buffer(
    const char* data,
    size_t len,
    std::vector<std::vector<std::string>>& rows_out,
    bool& used_fast_views,
    std::vector<std::vector<std::pair<const char*, size_t>>>& view_rows
) {
    // Fast check: if no '"' in buffer, we can parse zero-copy slices directly!
    if (std::memchr(data, '"', len) == nullptr) {
        used_fast_views = true;
        const char* p = data;
        const char* end = data + len;
        while (p < end) {
            // Skip empty trailing line
            if (*p == '\r' || *p == '\n') {
                if (*p == '\r' && p + 1 < end && p[1] == '\n') p += 2;
                else ++p;
                continue;
            }
            view_rows.emplace_back();
            auto& row = view_rows.back();
            while (true) {
                const char* start = p;
                while (p < end && *p != ',' && *p != '\n' && *p != '\r') ++p;
                row.emplace_back(start, (size_t)(p - start));
                if (p >= end) break;
                if (*p == ',') { ++p; continue; }
                if (*p == '\r' && p + 1 < end && p[1] == '\n') p += 2;
                else ++p;
                break;
            }
        }
        return true;
    }

    // General RFC-4180 parser with quote handling
    used_fast_views = false;
    const char* p = data;
    const char* end = data + len;
    while (p < end) {
        if (*p == '\r' || *p == '\n') {
            if (*p == '\r' && p + 1 < end && p[1] == '\n') p += 2;
            else ++p;
            continue;
        }
        rows_out.emplace_back();
        auto& row = rows_out.back();
        while (true) {
            std::string field;
            if (p < end && *p == '"') {
                ++p;
                while (p < end) {
                    if (*p == '"') {
                        if (p + 1 < end && p[1] == '"') {
                            field.push_back('"');
                            p += 2;
                        } else {
                            ++p;
                            break;
                        }
                    } else if (*p == '\r' && p + 1 < end && p[1] == '\n') {
                        field.push_back('\n');
                        p += 2;
                    } else {
                        field.push_back(*p++);
                    }
                }
                while (p < end && *p != ',' && *p != '\n' && *p != '\r') {
                    field.push_back(*p++);
                }
            } else {
                const char* start = p;
                while (p < end && *p != ',' && *p != '\n' && *p != '\r') ++p;
                field.assign(start, (size_t)(p - start));
            }
            row.push_back(std::move(field));
            if (p >= end) break;
            if (*p == ',') { ++p; continue; }
            if (*p == '\r' && p + 1 < end && p[1] == '\n') p += 2;
            else ++p;
            break;
        }
    }
    return true;
}

} // namespace fast_csv

// ============================================================================
// Python C API entrypoints
// ============================================================================
static PyObject* py_read_json(PyObject*, PyObject* const* args, Py_ssize_t nargs) {
    if (__builtin_expect(nargs != 1, 0)) {
        PyErr_SetString(PyExc_TypeError, "read_json expects 1 positional argument");
        return nullptr;
    }
    Py_ssize_t fname_len = 0;
    const char* filename = PyUnicode_AsUTF8AndSize(args[0], &fname_len);
    if (!filename) return nullptr;

    FILE* fp = std::fopen(filename, "rb");
    if (!fp) {
        PyErr_SetFromErrnoWithFilenameObject(PyExc_OSError, args[0]);
        return nullptr;
    }
    if (std::fseek(fp, 0, SEEK_END) != 0) {
        std::fclose(fp);
        PyErr_SetFromErrnoWithFilenameObject(PyExc_OSError, args[0]);
        return nullptr;
    }
    long fsize = std::ftell(fp);
    std::fseek(fp, 0, SEEK_SET);
    if (fsize < 0) {
        std::fclose(fp);
        PyErr_SetString(PyExc_OSError, "Failed to determine file size");
        return nullptr;
    }
    std::string buf((size_t)fsize, '\0');
    size_t nread = std::fread(buf.data(), 1, (size_t)fsize, fp);
    std::fclose(fp);

    fast_json::Parser parser(buf.data(), nread);
    PyObject* res = parser.parse_value();
    if (!res) return nullptr;
    parser.skip_ws();
    if (parser.p != parser.end) {
        Py_DECREF(res);
        PyErr_SetString(PyExc_ValueError, "Extra data after JSON document");
        return nullptr;
    }
    return res;
}

static PyObject* py_write_json(PyObject*, PyObject* const* args, Py_ssize_t nargs) {
    if (__builtin_expect(nargs != 3, 0)) {
        PyErr_SetString(PyExc_TypeError, "write_json expects 3 positional arguments");
        return nullptr;
    }
    Py_ssize_t fname_len = 0;
    const char* filename = PyUnicode_AsUTF8AndSize(args[0], &fname_len);
    if (!filename) return nullptr;
    bool pretty = PyObject_IsTrue(args[2]) == 1;

    fast_json::Serializer ser(pretty);
    if (!ser.write_value(args[1], 0)) return nullptr;

    FILE* fp = std::fopen(filename, "wb");
    if (!fp) {
        PyErr_SetFromErrnoWithFilenameObject(PyExc_OSError, args[0]);
        return nullptr;
    }
    size_t written = std::fwrite(ser.out.data(), 1, ser.out.size(), fp);
    std::fclose(fp);
    if (written != ser.out.size()) {
        PyErr_SetString(PyExc_OSError, "Failed to write complete JSON file");
        return nullptr;
    }
    Py_RETURN_NONE;
}

static PyObject* py_read_csv(PyObject*, PyObject* const* args, Py_ssize_t nargs) {
    // args: (filename, cast_items: bool, cast_dict: dict|None, return_type: str)
    if (__builtin_expect(nargs != 4, 0)) {
        PyErr_SetString(PyExc_TypeError, "read_csv expects 4 positional arguments");
        return nullptr;
    }
    Py_ssize_t fname_len = 0;
    const char* filename = PyUnicode_AsUTF8AndSize(args[0], &fname_len);
    if (!filename) return nullptr;

    bool cast_items = PyObject_IsTrue(args[1]) == 1;
    PyObject* cast_dict = (args[2] == Py_None) ? nullptr : args[2];
    const char* ret_type = PyUnicode_AsUTF8(args[3]);
    if (!ret_type) return nullptr;

    FILE* fp = std::fopen(filename, "rb");
    if (!fp) {
        PyErr_SetFromErrnoWithFilenameObject(PyExc_OSError, args[0]);
        return nullptr;
    }
    if (std::fseek(fp, 0, SEEK_END) != 0) {
        std::fclose(fp);
        PyErr_SetFromErrnoWithFilenameObject(PyExc_OSError, args[0]);
        return nullptr;
    }
    long fsize = std::ftell(fp);
    std::fseek(fp, 0, SEEK_SET);
    if (fsize < 0) {
        std::fclose(fp);
        PyErr_SetString(PyExc_OSError, "Failed to determine file size");
        return nullptr;
    }
    std::string buf((size_t)fsize, '\0');
    size_t nread = std::fread(buf.data(), 1, (size_t)fsize, fp);
    std::fclose(fp);

    std::vector<std::vector<std::string>> owned_rows;
    std::vector<std::vector<std::pair<const char*, size_t>>> view_rows;
    bool used_views = false;
    fast_csv::parse_csv_buffer(buf.data(), nread, owned_rows, used_views, view_rows);

    size_t total_rows = used_views ? view_rows.size() : owned_rows.size();
    if (total_rows == 0) {
        PyErr_SetString(PyExc_StopIteration, "CSV file is empty");
        return nullptr;
    }

    size_t n_cols = used_views ? view_rows[0].size() : owned_rows[0].size();
    size_t n_data_rows = total_rows - 1;

    // Build header PyUnicode objects once (and warm their hashes)
    std::vector<PyObject*> headers(n_cols, nullptr);
    std::vector<PyObject*> cast_fns(n_cols, nullptr);
    auto decref_headers = [&]() {
        for (PyObject* h : headers) Py_XDECREF(h);
    };

    for (size_t c = 0; c < n_cols; ++c) {
        const char* s = used_views ? view_rows[0][c].first : owned_rows[0][c].data();
        size_t l = used_views ? view_rows[0][c].second : owned_rows[0][c].size();
        PyObject* h = PyUnicode_DecodeUTF8(s, (Py_ssize_t)l, "strict");
        if (!h) { decref_headers(); return nullptr; }
        PyObject_Hash(h);
        headers[c] = h;
        if (cast_items && cast_dict && PyDict_Check(cast_dict)) {
            cast_fns[c] = PyDict_GetItemWithError(cast_dict, h); // borrowed
            if (!cast_fns[c] && PyErr_Occurred()) { decref_headers(); return nullptr; }
        }
    }

    auto make_cell = [&](size_t r, size_t c) -> PyObject* {
        const char* s;
        size_t l;
        if (used_views) {
            if (c >= view_rows[r].size()) { s = ""; l = 0; }
            else { s = view_rows[r][c].first; l = view_rows[r][c].second; }
        } else {
            if (c >= owned_rows[r].size()) { s = ""; l = 0; }
            else { s = owned_rows[r][c].data(); l = owned_rows[r][c].size(); }
        }
        if (cast_items) {
            if (cast_dict) {
                PyObject* str_obj = PyUnicode_DecodeUTF8(s, (Py_ssize_t)l, "strict");
                if (!str_obj) return nullptr;
                if (cast_fns[c]) {
                    PyObject* res = PyObject_Vectorcall(cast_fns[c], &str_obj, 1, nullptr);
                    Py_DECREF(str_obj);
                    return res;
                }
                return str_obj;
            }
            return fast_csv::cast_cell(s, l);
        }
        return PyUnicode_DecodeUTF8(s, (Py_ssize_t)l, "strict");
    };

    PyObject* result = nullptr;

    if (std::strcmp(ret_type, "list_of_dicts") == 0) {
        result = PyList_New((Py_ssize_t)n_data_rows);
        if (!result) { decref_headers(); return nullptr; }
        for (size_t i = 0; i < n_data_rows; ++i) {
            PyObject* row_dict = io_new_presized_dict((Py_ssize_t)n_cols);
            if (!row_dict) { Py_DECREF(result); decref_headers(); return nullptr; }
            for (size_t c = 0; c < n_cols; ++c) {
                PyObject* val = make_cell(i + 1, c);
                if (!val) { Py_DECREF(row_dict); Py_DECREF(result); decref_headers(); return nullptr; }
                int rc = PyDict_SetItem(row_dict, headers[c], val);
                Py_DECREF(val);
                if (rc < 0) { Py_DECREF(row_dict); Py_DECREF(result); decref_headers(); return nullptr; }
            }
            io_list_set_steal(result, (Py_ssize_t)i, row_dict);
        }
    } else if (std::strcmp(ret_type, "dict_of_lists") == 0) {
        result = io_new_presized_dict((Py_ssize_t)n_cols);
        if (!result) { decref_headers(); return nullptr; }
        for (size_t c = 0; c < n_cols; ++c) {
            PyObject* col = PyList_New((Py_ssize_t)n_data_rows);
            if (!col) { Py_DECREF(result); decref_headers(); return nullptr; }
            for (size_t i = 0; i < n_data_rows; ++i) {
                PyObject* val = make_cell(i + 1, c);
                if (!val) { Py_DECREF(col); Py_DECREF(result); decref_headers(); return nullptr; }
                io_list_set_steal(col, (Py_ssize_t)i, val);
            }
            int rc = PyDict_SetItem(result, headers[c], col);
            Py_DECREF(col);
            if (rc < 0) { Py_DECREF(result); decref_headers(); return nullptr; }
        }
    } else if (std::strcmp(ret_type, "list_of_row_lists") == 0) {
        result = PyList_New((Py_ssize_t)(n_data_rows + 1));
        if (!result) { decref_headers(); return nullptr; }
        PyObject* hlist = PyList_New((Py_ssize_t)n_cols);
        if (!hlist) { Py_DECREF(result); decref_headers(); return nullptr; }
        for (size_t c = 0; c < n_cols; ++c) {
            Py_INCREF(headers[c]);
            io_list_set_steal(hlist, (Py_ssize_t)c, headers[c]);
        }
        io_list_set_steal(result, 0, hlist);
        for (size_t i = 0; i < n_data_rows; ++i) {
            PyObject* rlist = PyList_New((Py_ssize_t)n_cols);
            if (!rlist) { Py_DECREF(result); decref_headers(); return nullptr; }
            for (size_t c = 0; c < n_cols; ++c) {
                PyObject* val = make_cell(i + 1, c);
                if (!val) { Py_DECREF(rlist); Py_DECREF(result); decref_headers(); return nullptr; }
                io_list_set_steal(rlist, (Py_ssize_t)c, val);
            }
            io_list_set_steal(result, (Py_ssize_t)(i + 1), rlist);
        }
    } else if (std::strcmp(ret_type, "list_of_col_lists") == 0) {
        result = PyList_New((Py_ssize_t)n_cols);
        if (!result) { decref_headers(); return nullptr; }
        for (size_t c = 0; c < n_cols; ++c) {
            PyObject* col = PyList_New((Py_ssize_t)(n_data_rows + 1));
            if (!col) { Py_DECREF(result); decref_headers(); return nullptr; }
            Py_INCREF(headers[c]);
            io_list_set_steal(col, 0, headers[c]);
            for (size_t i = 0; i < n_data_rows; ++i) {
                PyObject* val = make_cell(i + 1, c);
                if (!val) { Py_DECREF(col); Py_DECREF(result); decref_headers(); return nullptr; }
                io_list_set_steal(col, (Py_ssize_t)(i + 1), val);
            }
            io_list_set_steal(result, (Py_ssize_t)c, col);
        }
    } else {
        PyErr_Format(PyExc_AssertionError, "Invalid return_type: %s", ret_type);
    }

    decref_headers();
    return result;
}

// ============================================================================
// 4. write_csv(filename, data) — Zero-dep single-buffer C++ RFC-4180 writer
// ============================================================================
static inline void csv_append_field(std::string& out, const char* s, size_t len) {
    bool needs_quote = false;
    for (size_t i = 0; i < len; ++i) {
        char c = s[i];
        if (c == ',' || c == '"' || c == '\n' || c == '\r') {
            needs_quote = true;
            break;
        }
    }
    if (!needs_quote) {
        out.append(s, len);
        return;
    }
    out.push_back('"');
    const char* p = s;
    const char* end = s + len;
    const char* chunk = p;
    while (p < end) {
        if (*p == '"') {
            if (p > chunk) out.append(chunk, (size_t)(p - chunk));
            out.append("\"\"", 2);
            ++p;
            chunk = p;
        } else {
            ++p;
        }
    }
    if (p > chunk) out.append(chunk, (size_t)(p - chunk));
    out.push_back('"');
}

static bool csv_append_pyobj(std::string& out, PyObject* obj) {
    if (obj == Py_None) return true;
    if (PyUnicode_Check(obj)) {
        Py_ssize_t len = 0;
        const char* s = PyUnicode_AsUTF8AndSize(obj, &len);
        if (!s) return false;
        csv_append_field(out, s, (size_t)len);
        return true;
    }
    if (PyBool_Check(obj)) {
        if (obj == Py_True) out.append("True", 4);
        else out.append("False", 5);
        return true;
    }
    if (PyLong_Check(obj)) {
        int overflow = 0;
        long long v = PyLong_AsLongLongAndOverflow(obj, &overflow);
        if (__builtin_expect(overflow == 0 && !(v == -1 && PyErr_Occurred()), 1)) {
            char buf[32];
            auto res = std::to_chars(buf, buf + sizeof(buf), v);
            out.append(buf, (size_t)(res.ptr - buf));
            return true;
        }
        if (PyErr_Occurred()) return false;
    }
    if (PyFloat_Check(obj)) {
        double d = PyFloat_AS_DOUBLE(obj);
        if (std::isfinite(d)) {
            append_double_repr(out, d);
            return true;
        }
    }
    PyObject* s_obj = PyObject_Str(obj);
    if (!s_obj) return false;
    Py_ssize_t len = 0;
    const char* s = PyUnicode_AsUTF8AndSize(s_obj, &len);
    if (!s) { Py_DECREF(s_obj); return false; }
    csv_append_field(out, s, (size_t)len);
    Py_DECREF(s_obj);
    return true;
}

static PyObject* py_write_csv(PyObject*, PyObject* const* args, Py_ssize_t nargs) {
    if (__builtin_expect(nargs != 2, 0)) {
        PyErr_SetString(PyExc_TypeError, "write_csv expects 2 positional arguments");
        return nullptr;
    }
    Py_ssize_t fname_len = 0;
    const char* filename = PyUnicode_AsUTF8AndSize(args[0], &fname_len);
    if (!filename) return nullptr;

    PyObject* data = args[1];
    if (!PyList_Check(data) || io_list_size(data) == 0) {
        PyErr_SetString(PyExc_IndexError, "list index out of range");
        return nullptr;
    }

    Py_ssize_t n_rows = io_list_size(data);
    PyObject* first = io_list_get(data, 0);

    std::string out;
    out.reserve((size_t)n_rows * 64);

    if (PyDict_Check(first)) {
        Py_ssize_t n_cols = PyDict_Size(first);
        std::vector<PyObject*> keys;
        std::vector<Py_hash_t> hashes;
        keys.reserve((size_t)n_cols);
        hashes.reserve((size_t)n_cols);

        Py_ssize_t pos = 0;
        PyObject *k = nullptr, *v = nullptr;
        bool first_col = true;
        while (PyDict_Next(first, &pos, &k, &v)) {
            if (!first_col) out.push_back(',');
            first_col = false;
            if (!csv_append_pyobj(out, k)) return nullptr;
            Py_hash_t h = PyObject_Hash(k);
            if (h == -1) return nullptr;
            keys.push_back(k);
            hashes.push_back(h);
        }
        out.append("\r\n", 2);

        PyObject** k_ptrs = keys.data();
        Py_hash_t* h_ptrs = hashes.data();

        for (Py_ssize_t i = 0; i < n_rows; ++i) {
            PyObject* row = io_list_get(data, i);
            if (__builtin_expect(PyDict_CheckExact(row), 1)) {
                for (Py_ssize_t j = 0; j < n_cols; ++j) {
                    if (j > 0) out.push_back(',');
                    PyObject* val = _PyDict_GetItem_KnownHash(row, k_ptrs[j], h_ptrs[j]);
                    if (!val) {
                        if (PyErr_Occurred()) return nullptr;
                        // Missing key -> empty field (matches csv.DictWriter restval='')
                    } else if (!csv_append_pyobj(out, val)) {
                        return nullptr;
                    }
                }
            } else {
                for (Py_ssize_t j = 0; j < n_cols; ++j) {
                    if (j > 0) out.push_back(',');
                    PyObject* val = PyObject_GetItem(row, k_ptrs[j]);
                    if (!val) {
                        if (PyErr_ExceptionMatches(PyExc_KeyError)) {
                            PyErr_Clear();
                        } else {
                            return nullptr;
                        }
                    } else {
                        bool ok = csv_append_pyobj(out, val);
                        Py_DECREF(val);
                        if (!ok) return nullptr;
                    }
                }
            }
            out.append("\r\n", 2);
        }
    } else if (PyList_Check(first)) {
        for (Py_ssize_t i = 0; i < n_rows; ++i) {
            PyObject* row = io_list_get(data, i);
            if (!PyList_Check(row)) {
                PyErr_SetString(PyExc_TypeError, "Expected list row in write_csv");
                return nullptr;
            }
            Py_ssize_t n_cols = io_list_size(row);
            for (Py_ssize_t j = 0; j < n_cols; ++j) {
                if (j > 0) out.push_back(',');
                if (!csv_append_pyobj(out, io_list_get(row, j))) return nullptr;
            }
            out.append("\r\n", 2);
        }
    } else {
        PyErr_SetString(PyExc_Exception, "`write_csv` takes in list of lists or list of dicts only.");
        return nullptr;
    }

    FILE* fp = std::fopen(filename, "wb");
    if (!fp) {
        PyErr_SetFromErrnoWithFilenameObject(PyExc_OSError, args[0]);
        return nullptr;
    }
    size_t written = std::fwrite(out.data(), 1, out.size(), fp);
    std::fclose(fp);
    if (written != out.size()) {
        PyErr_SetString(PyExc_OSError, "Failed to write complete CSV file");
        return nullptr;
    }
    Py_RETURN_NONE;
}

static PyMethodDef IoMethods[] = {
    {"read_json", (PyCFunction)py_read_json, METH_FASTCALL, "C++ read_json"},
    {"write_json", (PyCFunction)py_write_json, METH_FASTCALL, "C++ write_json"},
    {"read_csv", (PyCFunction)py_read_csv, METH_FASTCALL, "C++ read_csv"},
    {"write_csv", (PyCFunction)py_write_csv, METH_FASTCALL, "C++ write_csv"},
    {nullptr, nullptr, 0, nullptr}
};

void register_io(nb::module_& m) {
    PyModule_AddFunctions(m.ptr(), IoMethods);
}

} // namespace pamda_cpp
