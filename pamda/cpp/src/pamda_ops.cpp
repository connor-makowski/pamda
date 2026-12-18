#include "pamda_ops.hpp"

#include <algorithm>
#include <cstdint>
#include <vector>

#if defined(_MSC_VER)
template <typename T>
static inline T __builtin_expect(T val, long) noexcept {
    return val;
}
#endif

namespace pamda_cpp {

// ----------------------------------------------------------------------------
// Fast CPython C-API helpers
// ----------------------------------------------------------------------------
static inline PyObject* new_presized_dict(Py_ssize_t minused) {
    return _PyDict_NewPresized(minused);
}

static inline PyObject* fast_dict_get(PyObject* d, PyObject* key, Py_hash_t hash) {
    return _PyDict_GetItem_KnownHash(d, key, hash);
}

static inline PyObject* fast_list_get(PyObject* list, Py_ssize_t i) {
    return PyList_GET_ITEM(list, i);
}

static inline Py_ssize_t fast_list_size(PyObject* list) {
    return PyList_GET_SIZE(list);
}

static inline void fast_list_set_steal(PyObject* list, Py_ssize_t i, PyObject* item) {
    PyList_SET_ITEM(list, i, item);
}

// ----------------------------------------------------------------------------
// 1. getForceDict(object, key)
// ----------------------------------------------------------------------------
static inline PyObject* impl_getForceDict(PyObject* obj, PyObject* key) {
    if (__builtin_expect(PyDict_CheckExact(obj), 1)) {
        PyObject* val = PyDict_GetItemWithError(obj, key);
        if (val) {
            if (__builtin_expect(PyDict_Check(val) || PyList_Check(val), 1)) {
                Py_INCREF(val);
                return val;
            }
        } else if (PyErr_Occurred()) {
            return nullptr;
        }
        PyObject* new_dict = PyDict_New();
        if (!new_dict) return nullptr;
        if (PyDict_SetItem(obj, key, new_dict) < 0) {
            Py_DECREF(new_dict);
            return nullptr;
        }
        return new_dict;
    }

    if (PyList_CheckExact(obj) && PyLong_Check(key)) {
        Py_ssize_t idx = PyLong_AsSsize_t(key);
        if (idx == -1 && PyErr_Occurred()) return nullptr;
        Py_ssize_t sz = fast_list_size(obj);
        if (idx < 0) idx += sz;
        if (idx < 0 || idx >= sz) {
            PyErr_SetString(PyExc_IndexError, "list assignment index out of range");
            return nullptr;
        }
        PyObject* val = fast_list_get(obj, idx);
        if (PyDict_Check(val) || PyList_Check(val)) {
            Py_INCREF(val);
            return val;
        }
        PyObject* new_dict = PyDict_New();
        if (!new_dict) return nullptr;
        Py_INCREF(new_dict);
        if (PyList_SetItem(obj, idx, new_dict) < 0) {
            Py_DECREF(new_dict);
            return nullptr;
        }
        return new_dict;
    }

    PyObject* val = PyObject_GetItem(obj, key);
    if (val) {
        if (PyDict_Check(val) || PyList_Check(val)) return val;
        Py_DECREF(val);
    } else if (PyErr_ExceptionMatches(PyExc_KeyError) ||
               PyErr_ExceptionMatches(PyExc_IndexError)) {
        PyErr_Clear();
    } else {
        return nullptr;
    }
    PyObject* new_dict = PyDict_New();
    if (!new_dict) return nullptr;
    if (PyObject_SetItem(obj, key, new_dict) < 0) {
        Py_DECREF(new_dict);
        return nullptr;
    }
    return new_dict;
}

// ----------------------------------------------------------------------------
// 2. pathOr(default, path, data), path(path, data), hasPath(path, data)
// ----------------------------------------------------------------------------
static inline PyObject* impl_pathOr(PyObject* default_val, PyObject* path, PyObject* data) {
    if (PyUnicode_Check(path)) {
        if (__builtin_expect(PyDict_CheckExact(data), 1)) {
            PyObject* res = PyDict_GetItemWithError(data, path);
            if (res) { Py_INCREF(res); return res; }
            if (PyErr_Occurred()) PyErr_Clear();
            Py_INCREF(default_val);
            return default_val;
        }
        PyObject* res = PyObject_GetItem(data, path);
        if (res) return res;
        if (PyErr_ExceptionMatches(PyExc_KeyError) ||
            PyErr_ExceptionMatches(PyExc_IndexError) ||
            PyErr_ExceptionMatches(PyExc_TypeError)) {
            PyErr_Clear();
            Py_INCREF(default_val);
            return default_val;
        }
        return nullptr;
    }

    if (!PyList_Check(path)) {
        PyErr_SetString(PyExc_TypeError, "path must be list or str");
        return nullptr;
    }

    Py_ssize_t n = fast_list_size(path);
    PyObject* cur = data;
    Py_INCREF(cur);

    for (Py_ssize_t i = 0; i < n; ++i) {
        PyObject* key = fast_list_get(path, i);

        if (__builtin_expect(PyDict_CheckExact(cur), 1)) {
            PyObject* next = PyDict_GetItemWithError(cur, key);
            if (next) {
                Py_INCREF(next);
                Py_DECREF(cur);
                cur = next;
                continue;
            }
            if (PyErr_Occurred()) {
                if (PyErr_ExceptionMatches(PyExc_TypeError)) {
                    PyErr_Clear();
                } else {
                    Py_DECREF(cur);
                    return nullptr;
                }
            }
            Py_DECREF(cur);
            Py_INCREF(default_val);
            return default_val;
        } else if (PyList_CheckExact(cur) && PyLong_Check(key)) {
            Py_ssize_t idx = PyLong_AsSsize_t(key);
            if (idx == -1 && PyErr_Occurred()) {
                PyErr_Clear();
                Py_DECREF(cur);
                Py_INCREF(default_val);
                return default_val;
            }
            Py_ssize_t sz = fast_list_size(cur);
            if (idx < 0) idx += sz;
            if (idx < 0 || idx >= sz) {
                Py_DECREF(cur);
                Py_INCREF(default_val);
                return default_val;
            }
            PyObject* next = fast_list_get(cur, idx);
            Py_INCREF(next);
            Py_DECREF(cur);
            cur = next;
            continue;
        } else {
            PyObject* next = PyObject_GetItem(cur, key);
            Py_DECREF(cur);
            if (!next) {
                if (PyErr_ExceptionMatches(PyExc_KeyError) ||
                    PyErr_ExceptionMatches(PyExc_IndexError) ||
                    PyErr_ExceptionMatches(PyExc_TypeError)) {
                    PyErr_Clear();
                    Py_INCREF(default_val);
                    return default_val;
                }
                return nullptr;
            }
            cur = next;
        }
    }
    return cur;
}

static PyObject* g_missing_sentinel = nullptr;

static inline PyObject* impl_hasPath(PyObject* path, PyObject* data) {
    PyObject* res = impl_pathOr(g_missing_sentinel, path, data);
    if (!res) return nullptr;
    if (res == g_missing_sentinel) {
        Py_DECREF(res);
        Py_RETURN_FALSE;
    }
    Py_DECREF(res);
    Py_RETURN_TRUE;
}

// ----------------------------------------------------------------------------
// 3. assocPath, assocPathSeq, assocPathComplex, dissocPath
// ----------------------------------------------------------------------------
static inline PyObject* impl_assocPath_tuple(PyObject* path, PyObject* value, PyObject* data) {
    Py_ssize_t n = PyTuple_GET_SIZE(path);
    if (n == 0) {
        PyErr_SetString(PyExc_IndexError, "tuple index out of range");
        return nullptr;
    }
    PyObject* cur = data;
    Py_INCREF(cur);
    for (Py_ssize_t i = 0; i < n - 1; ++i) {
        PyObject* key = PyTuple_GET_ITEM(path, i);
        PyObject* next = impl_getForceDict(cur, key);
        Py_DECREF(cur);
        if (!next) return nullptr;
        cur = next;
    }
    PyObject* last_key = PyTuple_GET_ITEM(path, n - 1);
    int rc = __builtin_expect(PyDict_CheckExact(cur), 1)
        ? PyDict_SetItem(cur, last_key, value)
        : PyObject_SetItem(cur, last_key, value);
    Py_DECREF(cur);
    if (rc < 0) return nullptr;
    Py_INCREF(data);
    return data;
}

static inline PyObject* impl_assocPath(PyObject* path, PyObject* value, PyObject* data) {
    if (!PyList_Check(path)) {
        int rc = PyDict_CheckExact(data)
            ? PyDict_SetItem(data, path, value)
            : PyObject_SetItem(data, path, value);
        if (rc < 0) return nullptr;
        Py_INCREF(data);
        return data;
    }

    Py_ssize_t n = fast_list_size(path);
    if (n == 0) {
        PyErr_SetString(PyExc_IndexError, "list index out of range");
        return nullptr;
    }

    PyObject* cur = data;
    Py_INCREF(cur);

    for (Py_ssize_t i = 0; i < n - 1; ++i) {
        PyObject* key = fast_list_get(path, i);
        PyObject* next = impl_getForceDict(cur, key);
        Py_DECREF(cur);
        if (!next) return nullptr;
        cur = next;
    }

    PyObject* last_key = fast_list_get(path, n - 1);
    int rc = __builtin_expect(PyDict_CheckExact(cur), 1)
        ? PyDict_SetItem(cur, last_key, value)
        : PyObject_SetItem(cur, last_key, value);
    Py_DECREF(cur);
    if (rc < 0) return nullptr;

    Py_INCREF(data);
    return data;
}

static inline PyObject* impl_assocPathSeq(PyObject* path, PyObject* value, PyObject* data) {
    if (PyTuple_Check(path)) return impl_assocPath_tuple(path, value, data);
    return impl_assocPath(path, value, data);
}

static inline PyObject* impl_assocPathComplex(
    PyObject* default_val, PyObject* default_fn, PyObject* path, PyObject* data
) {
    PyObject* target = data;
    PyObject* last_key = path;
    Py_INCREF(target);

    if (PyList_Check(path)) {
        Py_ssize_t n = fast_list_size(path);
        if (n == 0) {
            Py_DECREF(target);
            PyErr_SetString(PyExc_IndexError, "list index out of range");
            return nullptr;
        }
        for (Py_ssize_t i = 0; i < n - 1; ++i) {
            PyObject* key = fast_list_get(path, i);
            PyObject* next = impl_getForceDict(target, key);
            Py_DECREF(target);
            if (!next) return nullptr;
            target = next;
        }
        last_key = fast_list_get(path, n - 1);
    }

    PyObject* existing = nullptr;
    bool owned_existing = false;
    if (__builtin_expect(PyDict_CheckExact(target), 1)) {
        existing = PyDict_GetItemWithError(target, last_key);
        if (!existing) {
            if (PyErr_Occurred()) { Py_DECREF(target); return nullptr; }
            existing = default_val;
        }
    } else {
        existing = PyObject_CallMethod(target, "get", "OO", last_key, default_val);
        if (!existing) { Py_DECREF(target); return nullptr; }
        owned_existing = true;
    }

    PyObject* new_val = PyObject_Vectorcall(default_fn, &existing, 1, nullptr);
    if (owned_existing) Py_DECREF(existing);
    if (!new_val) { Py_DECREF(target); return nullptr; }

    int rc = __builtin_expect(PyDict_CheckExact(target), 1)
        ? PyDict_SetItem(target, last_key, new_val)
        : PyObject_SetItem(target, last_key, new_val);
    Py_DECREF(new_val);
    Py_DECREF(target);
    if (rc < 0) return nullptr;

    Py_INCREF(data);
    return data;
}

static inline PyObject* impl_dissocPath(PyObject* path, PyObject* data) {
    PyObject* cur = data;
    PyObject* last_key = path;
    Py_INCREF(cur);

    if (PyList_Check(path)) {
        Py_ssize_t n = fast_list_size(path);
        if (n == 0) {
            Py_DECREF(cur);
            PyErr_SetString(PyExc_Exception, "Path does not exist");
            return nullptr;
        }
        for (Py_ssize_t i = 0; i < n - 1; ++i) {
            PyObject* key = fast_list_get(path, i);
            PyObject* next = nullptr;
            if (__builtin_expect(PyDict_CheckExact(cur), 1)) {
                next = PyDict_GetItemWithError(cur, key);
                if (!next) {
                    if (PyErr_Occurred()) PyErr_Clear();
                    Py_DECREF(cur);
                    PyErr_SetString(PyExc_Exception, "Path does not exist");
                    return nullptr;
                }
                Py_INCREF(next);
            } else if (PyList_CheckExact(cur) && PyLong_Check(key)) {
                Py_ssize_t idx = PyLong_AsSsize_t(key);
                if (idx == -1 && PyErr_Occurred()) {
                    PyErr_Clear();
                    Py_DECREF(cur);
                    PyErr_SetString(PyExc_Exception, "Path does not exist");
                    return nullptr;
                }
                Py_ssize_t sz = fast_list_size(cur);
                if (idx < 0) idx += sz;
                if (idx < 0 || idx >= sz) {
                    Py_DECREF(cur);
                    PyErr_SetString(PyExc_Exception, "Path does not exist");
                    return nullptr;
                }
                next = fast_list_get(cur, idx);
                Py_INCREF(next);
            } else {
                next = PyObject_GetItem(cur, key);
                if (!next) {
                    if (PyErr_ExceptionMatches(PyExc_KeyError) ||
                        PyErr_ExceptionMatches(PyExc_IndexError) ||
                        PyErr_ExceptionMatches(PyExc_TypeError)) {
                        PyErr_Clear();
                        Py_DECREF(cur);
                        PyErr_SetString(PyExc_Exception, "Path does not exist");
                        return nullptr;
                    }
                    Py_DECREF(cur);
                    return nullptr;
                }
            }
            Py_DECREF(cur);
            cur = next;
        }
        last_key = fast_list_get(path, n - 1);
    }

    if (__builtin_expect(PyDict_CheckExact(cur), 1)) {
        if (PyDict_DelItem(cur, last_key) < 0) {
            if (PyErr_ExceptionMatches(PyExc_KeyError) || PyErr_ExceptionMatches(PyExc_TypeError)) {
                PyErr_Clear();
                Py_DECREF(cur);
                PyErr_SetString(PyExc_Exception, "Path does not exist");
                return nullptr;
            }
            Py_DECREF(cur);
            return nullptr;
        }
    } else if (PyList_CheckExact(cur) && PyLong_Check(last_key)) {
        Py_ssize_t idx = PyLong_AsSsize_t(last_key);
        if (idx == -1 && PyErr_Occurred()) {
            PyErr_Clear();
            Py_DECREF(cur);
            PyErr_SetString(PyExc_Exception, "Path does not exist");
            return nullptr;
        }
        Py_ssize_t sz = fast_list_size(cur);
        if (idx < 0) idx += sz;
        if (idx < 0 || idx >= sz) {
            Py_DECREF(cur);
            PyErr_SetString(PyExc_Exception, "Path does not exist");
            return nullptr;
        }
        if (PySequence_DelItem(cur, idx) < 0) {
            Py_DECREF(cur);
            return nullptr;
        }
    } else {
        if (PyObject_DelItem(cur, last_key) < 0) {
            if (PyErr_ExceptionMatches(PyExc_KeyError) ||
                PyErr_ExceptionMatches(PyExc_IndexError) ||
                PyErr_ExceptionMatches(PyExc_TypeError)) {
                PyErr_Clear();
                Py_DECREF(cur);
                PyErr_SetString(PyExc_Exception, "Path does not exist");
                return nullptr;
            }
            Py_DECREF(cur);
            return nullptr;
        }
    }

    Py_DECREF(cur);
    Py_INCREF(data);
    return data;
}

// ----------------------------------------------------------------------------
// 4. project(keys, data) — pre-hashed keys + _PyDict_GetItem_KnownHash + presized dicts
// ----------------------------------------------------------------------------
static inline PyObject* impl_project(PyObject* keys, PyObject* data) {
    Py_ssize_t n_keys = fast_list_size(keys);
    Py_ssize_t n_rows = fast_list_size(data);

    PyObject* stack_keys[32];
    Py_hash_t stack_hashes[32];
    std::vector<PyObject*> heap_keys;
    std::vector<Py_hash_t> heap_hashes;
    PyObject** k_ptrs = stack_keys;
    Py_hash_t* h_ptrs = stack_hashes;
    if (n_keys > 32) {
        heap_keys.resize((size_t)n_keys);
        heap_hashes.resize((size_t)n_keys);
        k_ptrs = heap_keys.data();
        h_ptrs = heap_hashes.data();
    }

    for (Py_ssize_t j = 0; j < n_keys; ++j) {
        PyObject* k = fast_list_get(keys, j);
        Py_hash_t h = PyObject_Hash(k);
        if (h == -1) return nullptr;
        k_ptrs[j] = k;
        h_ptrs[j] = h;
    }

    PyObject* result = PyList_New(n_rows);
    if (!result) return nullptr;

    PyObject* const* rows = PySequence_Fast_ITEMS(data);

    for (Py_ssize_t i = 0; i < n_rows; ++i) {
        PyObject* row = rows[i];
        PyObject* out_dict = new_presized_dict(n_keys);
        if (!out_dict) { Py_DECREF(result); return nullptr; }
        if (__builtin_expect(PyDict_CheckExact(row), 1)) {
            for (Py_ssize_t j = 0; j < n_keys; ++j) {
                PyObject* k = k_ptrs[j];
                PyObject* val = fast_dict_get(row, k, h_ptrs[j]);
                if (__builtin_expect(!val, 0)) {
                    Py_DECREF(out_dict);
                    Py_DECREF(result);
                    if (!PyErr_Occurred()) PyErr_SetObject(PyExc_KeyError, k);
                    return nullptr;
                }
                if (__builtin_expect(PyDict_SetItem(out_dict, k, val) < 0, 0)) {
                    Py_DECREF(out_dict);
                    Py_DECREF(result);
                    return nullptr;
                }
            }
        } else {
            for (Py_ssize_t j = 0; j < n_keys; ++j) {
                PyObject* k = k_ptrs[j];
                PyObject* val = PyObject_GetItem(row, k);
                if (!val) { Py_DECREF(out_dict); Py_DECREF(result); return nullptr; }
                int rc = PyDict_SetItem(out_dict, k, val);
                Py_DECREF(val);
                if (rc < 0) { Py_DECREF(out_dict); Py_DECREF(result); return nullptr; }
            }
        }
        fast_list_set_steal(result, i, out_dict);
    }
    return result;
}

// ----------------------------------------------------------------------------
// 5. pivot(data) — pre-hashed keys + presized dicts + direct item arrays
// ----------------------------------------------------------------------------
static inline PyObject* impl_pivot(PyObject* data) {
    if (PyList_Check(data)) {
        Py_ssize_t n_rows = fast_list_size(data);
        if (n_rows == 0) {
            PyErr_SetString(PyExc_IndexError, "list index out of range");
            return nullptr;
        }
        PyObject* const* rows = PySequence_Fast_ITEMS(data);
        PyObject* first = rows[0];
        if (!PyDict_Check(first)) {
            PyErr_SetString(PyExc_TypeError, "data must be list[dict]");
            return nullptr;
        }

        Py_ssize_t n_cols = PyDict_Size(first);
        PyObject* out_dict = new_presized_dict(n_cols);
        if (!out_dict) return nullptr;

        std::vector<PyObject*> keys;
        std::vector<Py_hash_t> hashes;
        std::vector<PyObject*> col_lists;
        keys.reserve((size_t)n_cols);
        hashes.reserve((size_t)n_cols);
        col_lists.reserve((size_t)n_cols);

        Py_ssize_t pos = 0;
        PyObject *k = nullptr, *v = nullptr;
        while (PyDict_Next(first, &pos, &k, &v)) {
            Py_hash_t h = PyObject_Hash(k);
            if (h == -1) { Py_DECREF(out_dict); return nullptr; }
            PyObject* col = PyList_New(n_rows);
            if (!col) { Py_DECREF(out_dict); return nullptr; }
            Py_INCREF(v);
            fast_list_set_steal(col, 0, v);
            if (PyDict_SetItem(out_dict, k, col) < 0) {
                Py_DECREF(col);
                Py_DECREF(out_dict);
                return nullptr;
            }
            Py_DECREF(col);
            keys.push_back(k);
            hashes.push_back(h);
            col_lists.push_back(col);
        }

        PyObject** k_ptrs = keys.data();
        Py_hash_t* h_ptrs = hashes.data();
        PyObject** c_ptrs = col_lists.data();

        for (Py_ssize_t i = 1; i < n_rows; ++i) {
            PyObject* row = rows[i];
            if (__builtin_expect(PyDict_CheckExact(row), 1)) {
                for (Py_ssize_t j = 0; j < n_cols; ++j) {
                    PyObject* val = fast_dict_get(row, k_ptrs[j], h_ptrs[j]);
                    if (__builtin_expect(!val, 0)) {
                        Py_DECREF(out_dict);
                        if (!PyErr_Occurred()) PyErr_SetObject(PyExc_KeyError, k_ptrs[j]);
                        return nullptr;
                    }
                    Py_INCREF(val);
                    fast_list_set_steal(c_ptrs[j], i, val);
                }
            } else {
                for (Py_ssize_t j = 0; j < n_cols; ++j) {
                    PyObject* val = PyObject_GetItem(row, k_ptrs[j]);
                    if (!val) { Py_DECREF(out_dict); return nullptr; }
                    fast_list_set_steal(c_ptrs[j], i, val);
                }
            }
        }
        return out_dict;
    }

    if (PyDict_Check(data)) {
        Py_ssize_t n_cols = PyDict_Size(data);
        if (n_cols == 0) {
            PyErr_SetString(PyExc_IndexError, "list index out of range");
            return nullptr;
        }

        std::vector<PyObject*> keys;
        std::vector<PyObject* const*> col_items;
        keys.reserve((size_t)n_cols);
        col_items.reserve((size_t)n_cols);

        Py_ssize_t n_rows = -1;
        Py_ssize_t pos = 0;
        PyObject *k = nullptr, *v = nullptr;
        while (PyDict_Next(data, &pos, &k, &v)) {
            if (!PyList_Check(v)) {
                PyErr_SetString(PyExc_TypeError, "data must be dict[Any, list]");
                return nullptr;
            }
            Py_ssize_t col_len = fast_list_size(v);
            if (n_rows < 0) n_rows = col_len;
            else if (col_len < n_rows) {
                PyErr_SetString(PyExc_IndexError, "list index out of range");
                return nullptr;
            }
            if (PyObject_Hash(k) == -1) return nullptr;
            keys.push_back(k);
            col_items.push_back(PySequence_Fast_ITEMS(v));
        }

        PyObject* result = PyList_New(n_rows);
        if (!result) return nullptr;

        PyObject** k_ptrs = keys.data();
        PyObject* const** ci_ptrs = col_items.data();

        for (Py_ssize_t i = 0; i < n_rows; ++i) {
            PyObject* row = new_presized_dict(n_cols);
            if (!row) { Py_DECREF(result); return nullptr; }
            for (Py_ssize_t j = 0; j < n_cols; ++j) {
                if (__builtin_expect(PyDict_SetItem(row, k_ptrs[j], ci_ptrs[j][i]) < 0, 0)) {
                    Py_DECREF(row);
                    Py_DECREF(result);
                    return nullptr;
                }
            }
            fast_list_set_steal(result, i, row);
        }
        return result;
    }

    PyErr_SetString(PyExc_TypeError, "pivot expects list[dict] or dict[Any, list]");
    return nullptr;
}

// ----------------------------------------------------------------------------
// 6. flatten(data) & 7. unnest(data)
// ----------------------------------------------------------------------------
static PyObject* impl_flatten(PyObject* data) {
    struct Frame {
        PyObject* const* items;
        Py_ssize_t idx;
        Py_ssize_t size;
    };
    std::vector<Frame> stack;
    stack.reserve(16);
    stack.push_back({PySequence_Fast_ITEMS(data), 0, fast_list_size(data)});

    std::vector<PyObject*> out;
    out.reserve((size_t)fast_list_size(data));

    while (!stack.empty()) {
        Frame& top = stack.back();
        if (top.idx >= top.size) {
            stack.pop_back();
            continue;
        }
        PyObject* item = top.items[top.idx++];
        if (PyList_Check(item)) {
            Py_ssize_t sz = fast_list_size(item);
            if (sz > 0) stack.push_back({PySequence_Fast_ITEMS(item), 0, sz});
        } else {
            out.push_back(item);
        }
    }

    Py_ssize_t n = (Py_ssize_t)out.size();
    PyObject* res = PyList_New(n);
    if (!res) return nullptr;
    for (Py_ssize_t i = 0; i < n; ++i) {
        PyObject* item = out[(size_t)i];
        Py_INCREF(item);
        fast_list_set_steal(res, i, item);
    }
    return res;
}

static PyObject* impl_unnest(PyObject* data) {
    Py_ssize_t n = fast_list_size(data);
    if (n == 0) {
        PyErr_SetString(PyExc_Exception, "Attempting to call `unnest` on an empty list");
        return nullptr;
    }
    PyObject* const* items = PySequence_Fast_ITEMS(data);
    Py_ssize_t total = 0;
    for (Py_ssize_t i = 0; i < n; ++i) {
        PyObject* item = items[i];
        if (PyList_Check(item)) total += fast_list_size(item);
        else total += 1;
    }

    PyObject* res = PyList_New(total);
    if (!res) return nullptr;

    Py_ssize_t pos = 0;
    for (Py_ssize_t i = 0; i < n; ++i) {
        PyObject* item = items[i];
        if (PyList_Check(item)) {
            Py_ssize_t sub_n = fast_list_size(item);
            PyObject* const* sub_items = PySequence_Fast_ITEMS(item);
            for (Py_ssize_t j = 0; j < sub_n; ++j) {
                PyObject* sub = sub_items[j];
                Py_INCREF(sub);
                fast_list_set_steal(res, pos++, sub);
            }
        } else {
            Py_INCREF(item);
            fast_list_set_steal(res, pos++, item);
        }
    }
    return res;
}

// ----------------------------------------------------------------------------
// 8. mergeDeep(update_data, data)
// ----------------------------------------------------------------------------
static PyObject* impl_mergeDeep(PyObject* update_data, PyObject* data) {
    if (!PyDict_Check(data) || !PyDict_Check(update_data)) {
        Py_INCREF(update_data);
        return update_data;
    }
    PyObject* output = PyDict_Copy(data);
    if (!output) return nullptr;

    Py_ssize_t pos = 0;
    PyObject *k = nullptr, *uv = nullptr;
    while (PyDict_Next(update_data, &pos, &k, &uv)) {
        PyObject* dv = PyDict_GetItemWithError(output, k);
        if (dv) {
            if (PyDict_Check(dv) && PyDict_Check(uv)) {
                PyObject* merged = impl_mergeDeep(uv, dv);
                if (!merged) { Py_DECREF(output); return nullptr; }
                int rc = PyDict_SetItem(output, k, merged);
                Py_DECREF(merged);
                if (rc < 0) { Py_DECREF(output); return nullptr; }
            } else {
                if (PyDict_SetItem(output, k, uv) < 0) { Py_DECREF(output); return nullptr; }
            }
        } else {
            if (PyErr_Occurred()) { Py_DECREF(output); return nullptr; }
            if (PyDict_SetItem(output, k, uv) < 0) { Py_DECREF(output); return nullptr; }
        }
    }
    return output;
}

// ----------------------------------------------------------------------------
// 9. pluck(path, data) & pluckIf(fn, path, data)
// ----------------------------------------------------------------------------
static PyObject* impl_pluck(PyObject* path, PyObject* data) {
    Py_ssize_t n = fast_list_size(data);
    if (n == 0) {
        PyErr_SetString(PyExc_Exception, "Attempting to pluck from an empty list");
        return nullptr;
    }
    PyObject* res = PyList_New(n);
    if (!res) return nullptr;
    PyObject* const* rows = PySequence_Fast_ITEMS(data);

    PyObject* single_key = nullptr;
    if (PyUnicode_Check(path)) {
        single_key = path;
    } else if (PyList_Check(path) && fast_list_size(path) == 1) {
        single_key = fast_list_get(path, 0);
    }

    if (single_key) {
        Py_hash_t h = PyObject_Hash(single_key);
        if (h == -1) { Py_DECREF(res); return nullptr; }
        for (Py_ssize_t i = 0; i < n; ++i) {
            PyObject* row = rows[i];
            PyObject* val = nullptr;
            if (__builtin_expect(PyDict_CheckExact(row), 1)) {
                val = fast_dict_get(row, single_key, h);
                if (val) {
                    Py_INCREF(val);
                } else if (PyErr_Occurred()) {
                    Py_DECREF(res);
                    return nullptr;
                } else {
                    Py_INCREF(Py_None);
                    val = Py_None;
                }
            } else {
                val = impl_pathOr(Py_None, path, row);
                if (!val) { Py_DECREF(res); return nullptr; }
            }
            fast_list_set_steal(res, i, val);
        }
        return res;
    }

    for (Py_ssize_t i = 0; i < n; ++i) {
        PyObject* val = impl_pathOr(Py_None, path, rows[i]);
        if (!val) { Py_DECREF(res); return nullptr; }
        fast_list_set_steal(res, i, val);
    }
    return res;
}

static PyObject* impl_pluckIf(PyObject* fn, PyObject* path, PyObject* data) {
    Py_ssize_t n = fast_list_size(data);
    PyObject* const* rows = PySequence_Fast_ITEMS(data);
    PyObject* res = PyList_New(0);
    if (!res) return nullptr;

    PyObject* single_key = nullptr;
    Py_hash_t single_hash = 0;
    if (PyUnicode_Check(path)) {
        single_key = path;
    } else if (PyList_Check(path) && fast_list_size(path) == 1) {
        single_key = fast_list_get(path, 0);
    }
    if (single_key) {
        single_hash = PyObject_Hash(single_key);
        if (single_hash == -1) { Py_DECREF(res); return nullptr; }
    }

    for (Py_ssize_t i = 0; i < n; ++i) {
        PyObject* row = rows[i];
        PyObject* pred = PyObject_Vectorcall(fn, &row, 1, nullptr);
        if (!pred) { Py_DECREF(res); return nullptr; }
        int truthy = PyObject_IsTrue(pred);
        Py_DECREF(pred);
        if (truthy < 0) { Py_DECREF(res); return nullptr; }
        if (!truthy) continue;

        if (single_key && __builtin_expect(PyDict_CheckExact(row), 1)) {
            PyObject* val = fast_dict_get(row, single_key, single_hash);
            if (!val) {
                if (PyErr_Occurred()) { Py_DECREF(res); return nullptr; }
                val = Py_None;
            }
            if (PyList_Append(res, val) < 0) { Py_DECREF(res); return nullptr; }
        } else {
            PyObject* val = impl_pathOr(Py_None, path, row);
            if (!val) { Py_DECREF(res); return nullptr; }
            int rc = PyList_Append(res, val);
            Py_DECREF(val);
            if (rc < 0) { Py_DECREF(res); return nullptr; }
        }
    }
    return res;
}

// ----------------------------------------------------------------------------
// 10. groupKeys, groupByHashable, groupWith
// ----------------------------------------------------------------------------
static PyObject* impl_groupKeys(PyObject* keys, PyObject* data) {
    Py_ssize_t n_keys = fast_list_size(keys);
    Py_ssize_t n_rows = fast_list_size(data);
    PyObject* const* rows = PySequence_Fast_ITEMS(data);

    PyObject* stack_keys[32];
    Py_hash_t stack_hashes[32];
    std::vector<PyObject*> heap_keys;
    std::vector<Py_hash_t> heap_hashes;
    PyObject** k_ptrs = stack_keys;
    Py_hash_t* h_ptrs = stack_hashes;
    if (n_keys > 32) {
        heap_keys.resize((size_t)n_keys);
        heap_hashes.resize((size_t)n_keys);
        k_ptrs = heap_keys.data();
        h_ptrs = heap_hashes.data();
    }
    for (Py_ssize_t j = 0; j < n_keys; ++j) {
        PyObject* k = fast_list_get(keys, j);
        Py_hash_t h = PyObject_Hash(k);
        if (h == -1) return nullptr;
        k_ptrs[j] = k;
        h_ptrs[j] = h;
    }

    PyObject* groups = PyDict_New();
    if (!groups) return nullptr;

    if (n_keys == 1) {
        PyObject* k0 = k_ptrs[0];
        Py_hash_t h0 = h_ptrs[0];
        for (Py_ssize_t i = 0; i < n_rows; ++i) {
            PyObject* row = rows[i];
            PyObject* gkey = nullptr;
            bool owned_gkey = false;
            if (__builtin_expect(PyDict_CheckExact(row), 1)) {
                gkey = fast_dict_get(row, k0, h0);
                if (!gkey) {
                    Py_DECREF(groups);
                    if (!PyErr_Occurred()) PyErr_SetObject(PyExc_KeyError, k0);
                    return nullptr;
                }
            } else {
                gkey = PyObject_GetItem(row, k0);
                if (!gkey) { Py_DECREF(groups); return nullptr; }
                owned_gkey = true;
            }
            PyObject* bucket = PyDict_GetItemWithError(groups, gkey);
            if (!bucket) {
                if (PyErr_Occurred()) { if (owned_gkey) Py_DECREF(gkey); Py_DECREF(groups); return nullptr; }
                bucket = PyList_New(1);
                if (!bucket) { if (owned_gkey) Py_DECREF(gkey); Py_DECREF(groups); return nullptr; }
                Py_INCREF(row);
                fast_list_set_steal(bucket, 0, row);
                int rc = PyDict_SetItem(groups, gkey, bucket);
                Py_DECREF(bucket);
                if (owned_gkey) Py_DECREF(gkey);
                if (rc < 0) { Py_DECREF(groups); return nullptr; }
            } else {
                if (owned_gkey) Py_DECREF(gkey);
                if (PyList_Append(bucket, row) < 0) { Py_DECREF(groups); return nullptr; }
            }
        }
    } else {
        for (Py_ssize_t i = 0; i < n_rows; ++i) {
            PyObject* row = rows[i];
            PyObject* gkey = PyTuple_New(n_keys);
            if (!gkey) { Py_DECREF(groups); return nullptr; }
            if (__builtin_expect(PyDict_CheckExact(row), 1)) {
                for (Py_ssize_t j = 0; j < n_keys; ++j) {
                    PyObject* v = fast_dict_get(row, k_ptrs[j], h_ptrs[j]);
                    if (__builtin_expect(!v, 0)) {
                        Py_DECREF(gkey);
                        Py_DECREF(groups);
                        if (!PyErr_Occurred()) PyErr_SetObject(PyExc_KeyError, k_ptrs[j]);
                        return nullptr;
                    }
                    Py_INCREF(v);
                    PyTuple_SET_ITEM(gkey, j, v);
                }
            } else {
                for (Py_ssize_t j = 0; j < n_keys; ++j) {
                    PyObject* v = PyObject_GetItem(row, k_ptrs[j]);
                    if (!v) { Py_DECREF(gkey); Py_DECREF(groups); return nullptr; }
                    PyTuple_SET_ITEM(gkey, j, v);
                }
            }
            PyObject* bucket = PyDict_GetItemWithError(groups, gkey);
            if (!bucket) {
                if (PyErr_Occurred()) { Py_DECREF(gkey); Py_DECREF(groups); return nullptr; }
                bucket = PyList_New(1);
                if (!bucket) { Py_DECREF(gkey); Py_DECREF(groups); return nullptr; }
                Py_INCREF(row);
                fast_list_set_steal(bucket, 0, row);
                int rc = PyDict_SetItem(groups, gkey, bucket);
                Py_DECREF(bucket);
                Py_DECREF(gkey);
                if (rc < 0) { Py_DECREF(groups); return nullptr; }
            } else {
                Py_DECREF(gkey);
                if (PyList_Append(bucket, row) < 0) { Py_DECREF(groups); return nullptr; }
            }
        }
    }

    PyObject* result = PyDict_Values(groups);
    Py_DECREF(groups);
    return result;
}

static PyObject* impl_groupByHashable(PyObject* fn, PyObject* data) {
    Py_ssize_t n = fast_list_size(data);
    PyObject* const* items = PySequence_Fast_ITEMS(data);
    PyObject* output = PyDict_New();
    if (!output) return nullptr;

    for (Py_ssize_t i = 0; i < n; ++i) {
        PyObject* item = items[i];
        PyObject* key = PyObject_Vectorcall(fn, &item, 1, nullptr);
        if (!key) { Py_DECREF(output); return nullptr; }
        PyObject* bucket = PyDict_GetItemWithError(output, key);
        if (!bucket) {
            if (PyErr_Occurred()) { Py_DECREF(key); Py_DECREF(output); return nullptr; }
            bucket = PyList_New(1);
            if (!bucket) { Py_DECREF(key); Py_DECREF(output); return nullptr; }
            Py_INCREF(item);
            fast_list_set_steal(bucket, 0, item);
            int rc = PyDict_SetItem(output, key, bucket);
            Py_DECREF(bucket);
            Py_DECREF(key);
            if (rc < 0) { Py_DECREF(output); return nullptr; }
        } else {
            Py_DECREF(key);
            if (PyList_Append(bucket, item) < 0) { Py_DECREF(output); return nullptr; }
        }
    }
    return output;
}

static PyObject* impl_groupWith(PyObject* fn, PyObject* data) {
    Py_ssize_t n = fast_list_size(data);
    if (n == 0) {
        PyErr_SetString(PyExc_IndexError, "list index out of range");
        return nullptr;
    }
    PyObject* const* items = PySequence_Fast_ITEMS(data);
    PyObject* output = PyList_New(0);
    if (!output) return nullptr;

    PyObject* previous = items[0];
    PyObject* sublist = PyList_New(1);
    if (!sublist) { Py_DECREF(output); return nullptr; }
    Py_INCREF(previous);
    fast_list_set_steal(sublist, 0, previous);

    for (Py_ssize_t i = 1; i < n; ++i) {
        PyObject* cur = items[i];
        PyObject* pair[2] = {cur, previous};
        PyObject* pred = PyObject_Vectorcall(fn, pair, 2, nullptr);
        if (!pred) { Py_DECREF(sublist); Py_DECREF(output); return nullptr; }
        int truthy = PyObject_IsTrue(pred);
        Py_DECREF(pred);
        if (truthy < 0) { Py_DECREF(sublist); Py_DECREF(output); return nullptr; }

        if (truthy) {
            if (PyList_Append(sublist, cur) < 0) {
                Py_DECREF(sublist);
                Py_DECREF(output);
                return nullptr;
            }
        } else {
            if (PyList_Append(output, sublist) < 0) {
                Py_DECREF(sublist);
                Py_DECREF(output);
                return nullptr;
            }
            Py_DECREF(sublist);
            sublist = PyList_New(1);
            if (!sublist) { Py_DECREF(output); return nullptr; }
            Py_INCREF(cur);
            fast_list_set_steal(sublist, 0, cur);
        }
        previous = cur;
    }
    int rc = PyList_Append(output, sublist);
    Py_DECREF(sublist);
    if (rc < 0) { Py_DECREF(output); return nullptr; }
    return output;
}

// ----------------------------------------------------------------------------
// 11. nest & nestItem (single-pass direct nesting with known key hashes)
// ----------------------------------------------------------------------------
static PyObject* impl_nest_common(PyObject* path_keys, PyObject* value_key, PyObject* data) {
    Py_ssize_t n_keys = fast_list_size(path_keys);
    Py_ssize_t n_rows = fast_list_size(data);
    if (n_rows == 0) {
        PyErr_SetString(PyExc_Exception, "Attempting to `nest` from an empty list");
        return nullptr;
    }
    if (n_keys == 0) {
        PyErr_SetString(PyExc_IndexError, "path_keys cannot be empty");
        return nullptr;
    }
    PyObject* const* rows = PySequence_Fast_ITEMS(data);

    PyObject* stack_keys[32];
    Py_hash_t stack_hashes[32];
    std::vector<PyObject*> heap_keys;
    std::vector<Py_hash_t> heap_hashes;
    PyObject** k_ptrs = stack_keys;
    Py_hash_t* h_ptrs = stack_hashes;
    if (n_keys > 32) {
        heap_keys.resize((size_t)n_keys);
        heap_hashes.resize((size_t)n_keys);
        k_ptrs = heap_keys.data();
        h_ptrs = heap_hashes.data();
    }
    for (Py_ssize_t j = 0; j < n_keys; ++j) {
        PyObject* k = fast_list_get(path_keys, j);
        Py_hash_t h = PyObject_Hash(k);
        if (h == -1) return nullptr;
        k_ptrs[j] = k;
        h_ptrs[j] = h;
    }
    Py_hash_t val_hash = 0;
    if (value_key) {
        val_hash = PyObject_Hash(value_key);
        if (val_hash == -1) return nullptr;
    }

    PyObject* root = PyDict_New();
    if (!root) return nullptr;

    for (Py_ssize_t i = 0; i < n_rows; ++i) {
        PyObject* row = rows[i];
        PyObject* cur = root;

        for (Py_ssize_t j = 0; j < n_keys - 1; ++j) {
            PyObject* kv = nullptr;
            bool owned_kv = false;
            if (__builtin_expect(PyDict_CheckExact(row), 1)) {
                kv = fast_dict_get(row, k_ptrs[j], h_ptrs[j]);
                if (!kv) {
                    Py_DECREF(root);
                    if (!PyErr_Occurred()) PyErr_SetObject(PyExc_KeyError, k_ptrs[j]);
                    return nullptr;
                }
            } else {
                kv = PyObject_GetItem(row, k_ptrs[j]);
                if (!kv) { Py_DECREF(root); return nullptr; }
                owned_kv = true;
            }

            PyObject* nxt = PyDict_GetItemWithError(cur, kv);
            if (!nxt || !PyDict_Check(nxt)) {
                if (!nxt && PyErr_Occurred()) {
                    if (owned_kv) Py_DECREF(kv);
                    Py_DECREF(root);
                    return nullptr;
                }
                PyObject* new_d = PyDict_New();
                if (!new_d) { if (owned_kv) Py_DECREF(kv); Py_DECREF(root); return nullptr; }
                int rc = PyDict_SetItem(cur, kv, new_d);
                Py_DECREF(new_d);
                if (owned_kv) Py_DECREF(kv);
                if (rc < 0) { Py_DECREF(root); return nullptr; }
                cur = new_d;
            } else {
                if (owned_kv) Py_DECREF(kv);
                cur = nxt;
            }
        }

        PyObject* last_kv = nullptr;
        bool owned_last = false;
        if (__builtin_expect(PyDict_CheckExact(row), 1)) {
            last_kv = fast_dict_get(row, k_ptrs[n_keys - 1], h_ptrs[n_keys - 1]);
            if (!last_kv) {
                Py_DECREF(root);
                if (!PyErr_Occurred()) PyErr_SetObject(PyExc_KeyError, k_ptrs[n_keys - 1]);
                return nullptr;
            }
        } else {
            last_kv = PyObject_GetItem(row, k_ptrs[n_keys - 1]);
            if (!last_kv) { Py_DECREF(root); return nullptr; }
            owned_last = true;
        }

        PyObject* append_val = nullptr;
        bool owned_val = false;
        if (value_key) {
            if (__builtin_expect(PyDict_CheckExact(row), 1)) {
                append_val = fast_dict_get(row, value_key, val_hash);
                if (!append_val) {
                    if (PyErr_Occurred()) {
                        if (owned_last) Py_DECREF(last_kv);
                        Py_DECREF(root);
                        return nullptr;
                    }
                    append_val = Py_None;
                }
            } else {
                append_val = PyObject_CallMethod(row, "get", "O", value_key);
                if (!append_val) {
                    if (owned_last) Py_DECREF(last_kv);
                    Py_DECREF(root);
                    return nullptr;
                }
                owned_val = true;
            }
        } else {
            append_val = row;
        }

        PyObject* leaf_list = PyDict_GetItemWithError(cur, last_kv);
        if (!leaf_list) {
            if (PyErr_Occurred()) {
                if (owned_val) Py_DECREF(append_val);
                if (owned_last) Py_DECREF(last_kv);
                Py_DECREF(root);
                return nullptr;
            }
            leaf_list = PyList_New(1);
            if (!leaf_list) {
                if (owned_val) Py_DECREF(append_val);
                if (owned_last) Py_DECREF(last_kv);
                Py_DECREF(root);
                return nullptr;
            }
            Py_INCREF(append_val);
            fast_list_set_steal(leaf_list, 0, append_val);
            int rc = PyDict_SetItem(cur, last_kv, leaf_list);
            Py_DECREF(leaf_list);
            if (owned_val) Py_DECREF(append_val);
            if (owned_last) Py_DECREF(last_kv);
            if (rc < 0) { Py_DECREF(root); return nullptr; }
        } else {
            if (owned_last) Py_DECREF(last_kv);
            int rc = PyList_Append(leaf_list, append_val);
            if (owned_val) Py_DECREF(append_val);
            if (rc < 0) { Py_DECREF(root); return nullptr; }
        }
    }
    return root;
}

// ----------------------------------------------------------------------------
// 12. props, zip, zipObj, mean, median
// ----------------------------------------------------------------------------
static PyObject* impl_props(PyObject* keys, PyObject* data) {
    Py_ssize_t n = fast_list_size(keys);
    PyObject* const* k_items = PySequence_Fast_ITEMS(keys);
    PyObject* res = PyList_New(n);
    if (!res) return nullptr;

    if (__builtin_expect(PyDict_CheckExact(data), 1)) {
        for (Py_ssize_t i = 0; i < n; ++i) {
            PyObject* k = k_items[i];
            PyObject* v = PyDict_GetItemWithError(data, k);
            if (__builtin_expect(!v, 0)) {
                Py_DECREF(res);
                if (!PyErr_Occurred()) PyErr_SetObject(PyExc_KeyError, k);
                return nullptr;
            }
            Py_INCREF(v);
            fast_list_set_steal(res, i, v);
        }
    } else {
        for (Py_ssize_t i = 0; i < n; ++i) {
            PyObject* v = PyObject_GetItem(data, k_items[i]);
            if (!v) { Py_DECREF(res); return nullptr; }
            fast_list_set_steal(res, i, v);
        }
    }
    return res;
}

static PyObject* impl_zip(PyObject* a, PyObject* b) {
    Py_ssize_t na = fast_list_size(a);
    Py_ssize_t nb = fast_list_size(b);
    Py_ssize_t n = na < nb ? na : nb;
    PyObject* const* ia = PySequence_Fast_ITEMS(a);
    PyObject* const* ib = PySequence_Fast_ITEMS(b);

    PyObject* res = PyList_New(n);
    if (!res) return nullptr;
    for (Py_ssize_t i = 0; i < n; ++i) {
        PyObject* pair = PyList_New(2);
        if (!pair) { Py_DECREF(res); return nullptr; }
        Py_INCREF(ia[i]);
        Py_INCREF(ib[i]);
        fast_list_set_steal(pair, 0, ia[i]);
        fast_list_set_steal(pair, 1, ib[i]);
        fast_list_set_steal(res, i, pair);
    }
    return res;
}

static PyObject* impl_zipObj(PyObject* a, PyObject* b) {
    Py_ssize_t na = fast_list_size(a);
    Py_ssize_t nb = fast_list_size(b);
    Py_ssize_t n = na < nb ? na : nb;
    PyObject* const* ia = PySequence_Fast_ITEMS(a);
    PyObject* const* ib = PySequence_Fast_ITEMS(b);

    PyObject* res = new_presized_dict(n);
    if (!res) return nullptr;
    for (Py_ssize_t i = 0; i < n; ++i) {
        if (__builtin_expect(PyDict_SetItem(res, ia[i], ib[i]) < 0, 0)) {
            Py_DECREF(res);
            return nullptr;
        }
    }
    return res;
}

static PyObject* impl_mean(PyObject* data) {
    Py_ssize_t n = fast_list_size(data);
    if (n == 0) Py_RETURN_NONE;
    PyObject* const* items = PySequence_Fast_ITEMS(data);

    double sum = 0.0;
    for (Py_ssize_t i = 0; i < n; ++i) {
        PyObject* x = items[i];
        if (PyFloat_CheckExact(x)) {
            sum += PyFloat_AS_DOUBLE(x);
        } else if (PyLong_CheckExact(x)) {
            double v = PyLong_AsDouble(x);
            if (v == -1.0 && PyErr_Occurred()) return nullptr;
            sum += v;
        } else {
            double v = PyFloat_AsDouble(x);
            if (v == -1.0 && PyErr_Occurred()) return nullptr;
            sum += v;
        }
    }
    return PyFloat_FromDouble(sum / (double)n);
}

static PyObject* impl_median(PyObject* data) {
    Py_ssize_t n = fast_list_size(data);
    if (n == 0) Py_RETURN_NONE;
    PyObject* const* items = PySequence_Fast_ITEMS(data);

    struct Entry {
        double val;
        PyObject* obj;
    };
    std::vector<Entry> buf((size_t)n);
    bool needs_exact_fallback = false;
    for (Py_ssize_t i = 0; i < n; ++i) {
        PyObject* x = items[i];
        double v;
        if (PyFloat_CheckExact(x)) {
            v = PyFloat_AS_DOUBLE(x);
        } else if (PyLong_CheckExact(x)) {
            int overflow = 0;
            long long lv = PyLong_AsLongLongAndOverflow(x, &overflow);
            if (__builtin_expect(overflow != 0 || lv > 9007199254740992LL || lv < -9007199254740992LL, 0)) {
                needs_exact_fallback = true;
                break;
            }
            v = (double)lv;
        } else {
            needs_exact_fallback = true;
            break;
        }
        buf[(size_t)i] = {v, x};
    }

    if (__builtin_expect(needs_exact_fallback, 0)) {
        PyObject* copy = PyList_GetSlice(data, 0, n);
        if (!copy) return nullptr;
        if (PyList_Sort(copy) < 0) { Py_DECREF(copy); return nullptr; }
        Py_ssize_t mid = n / 2;
        PyObject* res = nullptr;
        if (n % 2 == 1) {
            res = fast_list_get(copy, mid);
            Py_INCREF(res);
        } else {
            PyObject* a = fast_list_get(copy, mid - 1);
            PyObject* b = fast_list_get(copy, mid);
            PyObject* sum = PyNumber_Add(a, b);
            if (sum) {
                PyObject* two = PyLong_FromLong(2);
                res = PyNumber_TrueDivide(sum, two);
                Py_DECREF(two);
                Py_DECREF(sum);
            }
        }
        Py_DECREF(copy);
        return res;
    }

    auto cmp = [](const Entry& a, const Entry& b) noexcept { return a.val < b.val; };
    size_t mid = (size_t)(n / 2);
    std::nth_element(buf.begin(), buf.begin() + mid, buf.end(), cmp);

    if (n % 2 == 1) {
        PyObject* obj = buf[mid].obj;
        Py_INCREF(obj);
        return obj;
    }

    auto left_max = std::max_element(buf.begin(), buf.begin() + mid, cmp);
    return PyFloat_FromDouble((left_max->val + buf[mid].val) * 0.5);
}

// ----------------------------------------------------------------------------
// Raw METH_FASTCALL Python C API wrappers
// ----------------------------------------------------------------------------
static PyObject* py_getForceDict(PyObject*, PyObject* const* args, Py_ssize_t nargs) {
    if (__builtin_expect(nargs != 2, 0)) { PyErr_SetString(PyExc_TypeError, "getForceDict expects 2 args"); return nullptr; }
    return impl_getForceDict(args[0], args[1]);
}
static PyObject* py_path(PyObject*, PyObject* const* args, Py_ssize_t nargs) {
    if (__builtin_expect(nargs != 2, 0)) { PyErr_SetString(PyExc_TypeError, "path expects 2 args"); return nullptr; }
    return impl_pathOr(Py_None, args[0], args[1]);
}
static PyObject* py_pathOr(PyObject*, PyObject* const* args, Py_ssize_t nargs) {
    if (__builtin_expect(nargs != 3, 0)) { PyErr_SetString(PyExc_TypeError, "pathOr expects 3 args"); return nullptr; }
    return impl_pathOr(args[0], args[1], args[2]);
}
static PyObject* py_hasPath(PyObject*, PyObject* const* args, Py_ssize_t nargs) {
    if (__builtin_expect(nargs != 2, 0)) { PyErr_SetString(PyExc_TypeError, "hasPath expects 2 args"); return nullptr; }
    return impl_hasPath(args[0], args[1]);
}
static PyObject* py_assocPath(PyObject*, PyObject* const* args, Py_ssize_t nargs) {
    if (__builtin_expect(nargs != 3, 0)) { PyErr_SetString(PyExc_TypeError, "assocPath expects 3 args"); return nullptr; }
    return impl_assocPath(args[0], args[1], args[2]);
}
static PyObject* py_assocPathSeq(PyObject*, PyObject* const* args, Py_ssize_t nargs) {
    if (__builtin_expect(nargs != 3, 0)) { PyErr_SetString(PyExc_TypeError, "assocPathSeq expects 3 args"); return nullptr; }
    return impl_assocPathSeq(args[0], args[1], args[2]);
}
static PyObject* py_assocPathComplex(PyObject*, PyObject* const* args, Py_ssize_t nargs) {
    if (__builtin_expect(nargs != 4, 0)) { PyErr_SetString(PyExc_TypeError, "assocPathComplex expects 4 args"); return nullptr; }
    return impl_assocPathComplex(args[0], args[1], args[2], args[3]);
}
static PyObject* py_dissocPath(PyObject*, PyObject* const* args, Py_ssize_t nargs) {
    if (__builtin_expect(nargs != 2, 0)) { PyErr_SetString(PyExc_TypeError, "dissocPath expects 2 args"); return nullptr; }
    return impl_dissocPath(args[0], args[1]);
}
static PyObject* py_project(PyObject*, PyObject* const* args, Py_ssize_t nargs) {
    if (__builtin_expect(nargs != 2, 0)) { PyErr_SetString(PyExc_TypeError, "project expects 2 args"); return nullptr; }
    return impl_project(args[0], args[1]);
}
static PyObject* py_pivot(PyObject*, PyObject* const* args, Py_ssize_t nargs) {
    if (__builtin_expect(nargs != 1, 0)) { PyErr_SetString(PyExc_TypeError, "pivot expects 1 arg"); return nullptr; }
    return impl_pivot(args[0]);
}
static PyObject* py_flatten(PyObject*, PyObject* const* args, Py_ssize_t nargs) {
    if (__builtin_expect(nargs != 1, 0)) { PyErr_SetString(PyExc_TypeError, "flatten expects 1 arg"); return nullptr; }
    return impl_flatten(args[0]);
}
static PyObject* py_unnest(PyObject*, PyObject* const* args, Py_ssize_t nargs) {
    if (__builtin_expect(nargs != 1, 0)) { PyErr_SetString(PyExc_TypeError, "unnest expects 1 arg"); return nullptr; }
    return impl_unnest(args[0]);
}
static PyObject* py_mergeDeep(PyObject*, PyObject* const* args, Py_ssize_t nargs) {
    if (__builtin_expect(nargs != 2, 0)) { PyErr_SetString(PyExc_TypeError, "mergeDeep expects 2 args"); return nullptr; }
    return impl_mergeDeep(args[0], args[1]);
}
static PyObject* py_pluck(PyObject*, PyObject* const* args, Py_ssize_t nargs) {
    if (__builtin_expect(nargs != 2, 0)) { PyErr_SetString(PyExc_TypeError, "pluck expects 2 args"); return nullptr; }
    return impl_pluck(args[0], args[1]);
}
static PyObject* py_pluckIf(PyObject*, PyObject* const* args, Py_ssize_t nargs) {
    if (__builtin_expect(nargs != 3, 0)) { PyErr_SetString(PyExc_TypeError, "pluckIf expects 3 args"); return nullptr; }
    return impl_pluckIf(args[0], args[1], args[2]);
}
static PyObject* py_groupKeys(PyObject*, PyObject* const* args, Py_ssize_t nargs) {
    if (__builtin_expect(nargs != 2, 0)) { PyErr_SetString(PyExc_TypeError, "groupKeys expects 2 args"); return nullptr; }
    return impl_groupKeys(args[0], args[1]);
}
static PyObject* py_groupByHashable(PyObject*, PyObject* const* args, Py_ssize_t nargs) {
    if (__builtin_expect(nargs != 2, 0)) { PyErr_SetString(PyExc_TypeError, "groupByHashable expects 2 args"); return nullptr; }
    return impl_groupByHashable(args[0], args[1]);
}
static PyObject* py_groupWith(PyObject*, PyObject* const* args, Py_ssize_t nargs) {
    if (__builtin_expect(nargs != 2, 0)) { PyErr_SetString(PyExc_TypeError, "groupWith expects 2 args"); return nullptr; }
    return impl_groupWith(args[0], args[1]);
}
static PyObject* py_nest(PyObject*, PyObject* const* args, Py_ssize_t nargs) {
    if (__builtin_expect(nargs != 3, 0)) { PyErr_SetString(PyExc_TypeError, "nest expects 3 args"); return nullptr; }
    return impl_nest_common(args[0], args[1], args[2]);
}
static PyObject* py_nestItem(PyObject*, PyObject* const* args, Py_ssize_t nargs) {
    if (__builtin_expect(nargs != 2, 0)) { PyErr_SetString(PyExc_TypeError, "nestItem expects 2 args"); return nullptr; }
    return impl_nest_common(args[0], nullptr, args[1]);
}
static PyObject* py_props(PyObject*, PyObject* const* args, Py_ssize_t nargs) {
    if (__builtin_expect(nargs != 2, 0)) { PyErr_SetString(PyExc_TypeError, "props expects 2 args"); return nullptr; }
    return impl_props(args[0], args[1]);
}
static PyObject* py_zip(PyObject*, PyObject* const* args, Py_ssize_t nargs) {
    if (__builtin_expect(nargs != 2, 0)) { PyErr_SetString(PyExc_TypeError, "zip expects 2 args"); return nullptr; }
    return impl_zip(args[0], args[1]);
}
static PyObject* py_zipObj(PyObject*, PyObject* const* args, Py_ssize_t nargs) {
    if (__builtin_expect(nargs != 2, 0)) { PyErr_SetString(PyExc_TypeError, "zipObj expects 2 args"); return nullptr; }
    return impl_zipObj(args[0], args[1]);
}
static PyObject* py_mean(PyObject*, PyObject* const* args, Py_ssize_t nargs) {
    if (__builtin_expect(nargs != 1, 0)) { PyErr_SetString(PyExc_TypeError, "mean expects 1 arg"); return nullptr; }
    return impl_mean(args[0]);
}
static PyObject* py_median(PyObject*, PyObject* const* args, Py_ssize_t nargs) {
    if (__builtin_expect(nargs != 1, 0)) { PyErr_SetString(PyExc_TypeError, "median expects 1 arg"); return nullptr; }
    return impl_median(args[0]);
}

static PyMethodDef OpsMethods[] = {
    {"getForceDict", (PyCFunction)py_getForceDict, METH_FASTCALL, "C++ getForceDict"},
    {"path", (PyCFunction)py_path, METH_FASTCALL, "C++ path"},
    {"pathOr", (PyCFunction)py_pathOr, METH_FASTCALL, "C++ pathOr"},
    {"hasPath", (PyCFunction)py_hasPath, METH_FASTCALL, "C++ hasPath"},
    {"assocPath", (PyCFunction)py_assocPath, METH_FASTCALL, "C++ assocPath"},
    {"assocPathSeq", (PyCFunction)py_assocPathSeq, METH_FASTCALL, "C++ assocPathSeq"},
    {"assocPathComplex", (PyCFunction)py_assocPathComplex, METH_FASTCALL, "C++ assocPathComplex"},
    {"dissocPath", (PyCFunction)py_dissocPath, METH_FASTCALL, "C++ dissocPath"},
    {"project", (PyCFunction)py_project, METH_FASTCALL, "C++ project"},
    {"pivot", (PyCFunction)py_pivot, METH_FASTCALL, "C++ pivot"},
    {"flatten", (PyCFunction)py_flatten, METH_FASTCALL, "C++ flatten"},
    {"unnest", (PyCFunction)py_unnest, METH_FASTCALL, "C++ unnest"},
    {"mergeDeep", (PyCFunction)py_mergeDeep, METH_FASTCALL, "C++ mergeDeep"},
    {"pluck", (PyCFunction)py_pluck, METH_FASTCALL, "C++ pluck"},
    {"pluckIf", (PyCFunction)py_pluckIf, METH_FASTCALL, "C++ pluckIf"},
    {"groupKeys", (PyCFunction)py_groupKeys, METH_FASTCALL, "C++ groupKeys"},
    {"groupByHashable", (PyCFunction)py_groupByHashable, METH_FASTCALL, "C++ groupByHashable"},
    {"groupWith", (PyCFunction)py_groupWith, METH_FASTCALL, "C++ groupWith"},
    {"nest", (PyCFunction)py_nest, METH_FASTCALL, "C++ nest"},
    {"nestItem", (PyCFunction)py_nestItem, METH_FASTCALL, "C++ nestItem"},
    {"props", (PyCFunction)py_props, METH_FASTCALL, "C++ props"},
    {"zip", (PyCFunction)py_zip, METH_FASTCALL, "C++ zip"},
    {"zipObj", (PyCFunction)py_zipObj, METH_FASTCALL, "C++ zipObj"},
    {"mean", (PyCFunction)py_mean, METH_FASTCALL, "C++ mean"},
    {"median", (PyCFunction)py_median, METH_FASTCALL, "C++ median"},
    {nullptr, nullptr, 0, nullptr}
};

void register_ops(nb::module_& m) {
    if (!g_missing_sentinel) {
        g_missing_sentinel = PyObject_CallNoArgs((PyObject*)&PyBaseObject_Type);
        if (!g_missing_sentinel) throw nb::python_error();
    }
    PyModule_AddFunctions(m.ptr(), OpsMethods);
}

} // namespace pamda_cpp
