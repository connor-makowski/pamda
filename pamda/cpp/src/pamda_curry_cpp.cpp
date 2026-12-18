#include "pamda_curry_cpp.hpp"

#include <structmember.h>
#include <cstring>

#if defined(_MSC_VER)
template <typename T>
static inline T __builtin_expect(T val, long) noexcept {
    return val;
}
#endif

namespace pamda_cpp {

static constexpr Py_ssize_t MAX_FAST_BOUND = 8;
static constexpr Py_ssize_t MAX_FAST_TOTAL = 16;

struct PyFastCurryObject {
    PyObject_HEAD
    vectorcallfunc vectorcall;
    PyObject* fn;               // original Python function
    PyObject* fn_execute;       // callable to execute (e.g. type_enforced.Enforcer or fn)
    PyObject* py_curry_cls;     // Python fallback curry_obj class
    PyObject* py_fallback;      // lazily created Python curry_obj (for slow paths / attrs)
    Py_ssize_t fn_arity;        // total positional arg count (co_argcount)
    Py_ssize_t required_arity;  // fn_arity - len(default_keys)
    Py_ssize_t n_bound;         // number of bound positional args
    PyObject* bound_args[MAX_FAST_BOUND];
    bool is_classmethod;
    bool is_type_enforced;
    bool has_defaults;
    bool allow_partial;
    // Direct C++ dispatch (bypasses Python def trampoline while keeping full type validation!)
    PyObject* direct_cpp_fn;    // METH_FASTCALL C++ target (or nullptr)
    bool drop_first_arg;        // drop cls/self when calling direct_cpp_fn
    Py_ssize_t n_validators;    // number of validators (matches direct_cpp_fn arity)
    PyObject* validators[MAX_FAST_TOTAL]; // nullptr (Any), PyTypeObject*, tuple of types, or callable validator
    // Cached classmethod binding for the primary owner class (zero-alloc pamda.fn)
    PyObject* cached_owner;
    PyObject* cached_bound;
};

static PyTypeObject* PyFastCurry_Type = nullptr;

static PyObject* fast_curry_create_internal(
    PyObject* fn,
    PyObject* fn_execute,
    PyObject* py_curry_cls,
    Py_ssize_t fn_arity,
    Py_ssize_t required_arity,
    Py_ssize_t n_bound,
    PyObject* const* bound_args,
    bool is_classmethod,
    bool is_type_enforced,
    bool has_defaults,
    bool allow_partial,
    PyObject* direct_cpp_fn,
    bool drop_first_arg,
    Py_ssize_t n_validators,
    PyObject* const* validators
);

static inline bool validate_arg(PyObject* validator, PyObject* arg) {
    if (!validator) return true; // Any / untyped
    if (PyType_Check(validator)) {
        PyTypeObject* expected = (PyTypeObject*)validator;
        return __builtin_expect(Py_TYPE(arg) == expected, 1) ||
               PyObject_TypeCheck(arg, expected);
    }
    if (PyTuple_CheckExact(validator)) {
        Py_ssize_t n = PyTuple_GET_SIZE(validator);
        PyTypeObject* actual = Py_TYPE(arg);
        for (Py_ssize_t i = 0; i < n; ++i) {
            PyTypeObject* expected = (PyTypeObject*)PyTuple_GET_ITEM(validator, i);
            if (__builtin_expect(actual == expected, 1)) return true;
        }
        for (Py_ssize_t i = 0; i < n; ++i) {
            PyTypeObject* expected = (PyTypeObject*)PyTuple_GET_ITEM(validator, i);
            if (PyObject_TypeCheck(arg, expected)) return true;
        }
        return false;
    }
    // Callable validator (e.g. type_enforced.cpp.Validator)
    PyObject* res = PyObject_Vectorcall(validator, &arg, 1, nullptr);
    if (!res) {
        PyErr_Clear();
        return false;
    }
    bool ok = (res == Py_True) || (PyObject_IsTrue(res) == 1);
    Py_DECREF(res);
    return ok;
}

static PyObject* ensure_py_fallback(PyFastCurryObject* self) {
    if (self->py_fallback) return self->py_fallback;

    PyObject* args = PyTuple_New(1 + self->n_bound);
    if (!args) return nullptr;
    Py_INCREF(self->fn);
    PyTuple_SetItem(args, 0, self->fn);
    for (Py_ssize_t i = 0; i < self->n_bound; ++i) {
        Py_INCREF(self->bound_args[i]);
        PyTuple_SetItem(args, 1 + i, self->bound_args[i]);
    }

    PyObject* kwargs = PyDict_New();
    if (!kwargs) { Py_DECREF(args); return nullptr; }
    PyDict_SetItemString(kwargs, "__fnExecute__", self->fn_execute);
    PyDict_SetItemString(kwargs, "__isTypeEnforced__", self->is_type_enforced ? Py_True : Py_False);

    PyObject* obj = PyObject_Call(self->py_curry_cls, args, kwargs);
    Py_DECREF(args);
    Py_DECREF(kwargs);
    if (!obj) return nullptr;

    self->py_fallback = obj;
    return obj;
}

static PyObject* call_via_fallback(
    PyFastCurryObject* self,
    PyObject* const* args,
    size_t nargsf,
    PyObject* kwnames
) {
    PyObject* fb = ensure_py_fallback(self);
    if (!fb) return nullptr;
    return PyObject_Vectorcall(fb, args, nargsf, kwnames);
}

static PyObject* fast_curry_vectorcall(
    PyObject* self_obj,
    PyObject* const* args,
    size_t nargsf,
    PyObject* kwnames
) {
    PyFastCurryObject* self = (PyFastCurryObject*)self_obj;
    Py_ssize_t n_pos = PyVectorcall_NARGS(nargsf);
    Py_ssize_t n_kw = kwnames ? PyTuple_GET_SIZE(kwnames) : 0;
    Py_ssize_t n_bound = self->n_bound;
    Py_ssize_t total = n_bound + n_pos + n_kw;

    // 1. Ultra-fast path: positional only, full arity
    if (__builtin_expect(n_kw == 0, 1)) {
        if (__builtin_expect(total == self->required_arity || (self->has_defaults && total > self->required_arity && total <= self->fn_arity), 1)) {
            // 1a. ZERO-PYTHON-FRAME direct C++ dispatch!
            if (__builtin_expect(self->direct_cpp_fn != nullptr && !self->has_defaults, 1)) {
                Py_ssize_t skip = self->drop_first_arg ? 1 : 0;
                Py_ssize_t cpp_nargs = total - skip;

                // Zero-copy fast path: e.g. pamda.path(p, d) where n_bound == 1 and skip == 1!
                if (__builtin_expect(n_bound == skip, 1)) {
                    bool all_ok = true;
                    for (Py_ssize_t i = 0; i < self->n_validators; ++i) {
                        if (__builtin_expect(!validate_arg(self->validators[i], args[i]), 0)) {
                            all_ok = false;
                            break;
                        }
                    }
                    if (__builtin_expect(all_ok, 1)) {
                        return PyObject_Vectorcall(self->direct_cpp_fn, args, (size_t)cpp_nargs, nullptr);
                    }
                } else if (__builtin_expect(cpp_nargs <= MAX_FAST_TOTAL, 1)) {
                    // Pre-curried path: e.g. pamda.path(p)(d) where n_bound == 2, skip == 1!
                    PyObject* cpp_args[MAX_FAST_TOTAL];
                    Py_ssize_t out_i = 0;
                    for (Py_ssize_t i = skip; i < n_bound; ++i) cpp_args[out_i++] = self->bound_args[i];
                    for (Py_ssize_t i = 0; i < n_pos; ++i) cpp_args[out_i++] = args[i];
                    bool all_ok = true;
                    for (Py_ssize_t i = 0; i < self->n_validators; ++i) {
                        if (__builtin_expect(!validate_arg(self->validators[i], cpp_args[i]), 0)) {
                            all_ok = false;
                            break;
                        }
                    }
                    if (__builtin_expect(all_ok, 1)) {
                        return PyObject_Vectorcall(self->direct_cpp_fn, cpp_args, (size_t)cpp_nargs, nullptr);
                    }
                }
                // Cold error path: fall through to type_enforced fn_execute for exact exception message!
            }

            if (n_bound == 0) {
                return PyObject_Vectorcall(self->fn_execute, args, (size_t)n_pos, nullptr);
            }
            if (__builtin_expect(total <= MAX_FAST_TOTAL, 1)) {
                PyObject* combined[MAX_FAST_TOTAL];
                for (Py_ssize_t i = 0; i < n_bound; ++i) combined[i] = self->bound_args[i];
                for (Py_ssize_t i = 0; i < n_pos; ++i) combined[n_bound + i] = args[i];
                return PyObject_Vectorcall(self->fn_execute, combined, (size_t)total, nullptr);
            }
        }

        // 2. Fast partial application (positional only)
        if (self->allow_partial && total < self->required_arity && total <= MAX_FAST_BOUND) {
            PyObject* combined[MAX_FAST_BOUND];
            for (Py_ssize_t i = 0; i < n_bound; ++i) combined[i] = self->bound_args[i];
            for (Py_ssize_t i = 0; i < n_pos; ++i) combined[n_bound + i] = args[i];
            return fast_curry_create_internal(
                self->fn,
                self->fn_execute,
                self->py_curry_cls,
                self->fn_arity,
                self->required_arity,
                total,
                combined,
                false,
                self->is_type_enforced,
                self->has_defaults,
                self->allow_partial,
                self->direct_cpp_fn,
                self->drop_first_arg,
                self->n_validators,
                self->validators
            );
        }
        if (!self->allow_partial) {
            return PyObject_Vectorcall(self->fn_execute, args, (size_t)n_pos, nullptr);
        }
        return call_via_fallback(self, args, nargsf, kwnames);
    }

    // 3. Fast keyword-argument full-arity path (no defaults)
    if (!self->has_defaults && total == self->required_arity && total <= MAX_FAST_TOTAL) {
        if (n_bound == 0) {
            return PyObject_Vectorcall(self->fn_execute, args, (size_t)n_pos, kwnames);
        }
        PyObject* combined[MAX_FAST_TOTAL];
        for (Py_ssize_t i = 0; i < n_bound; ++i) combined[i] = self->bound_args[i];
        Py_ssize_t n_call_args = n_pos + n_kw;
        for (Py_ssize_t i = 0; i < n_call_args; ++i) combined[n_bound + i] = args[i];
        return PyObject_Vectorcall(self->fn_execute, combined, (size_t)(n_bound + n_pos), kwnames);
    }

    return call_via_fallback(self, args, nargsf, kwnames);
}

static PyObject* fast_curry_descr_get(PyObject* self_obj, PyObject* instance, PyObject* owner) {
    PyFastCurryObject* self = (PyFastCurryObject*)self_obj;
    if (self->is_classmethod) {
        PyObject* cls = owner ? owner : (instance ? (PyObject*)Py_TYPE(instance) : nullptr);
        if (!cls) {
            Py_INCREF(self_obj);
            return self_obj;
        }
        if (__builtin_expect(cls == self->cached_owner && self->cached_bound != nullptr, 1)) {
            Py_INCREF(self->cached_bound);
            return self->cached_bound;
        }
        PyObject* bound = fast_curry_create_internal(
            self->fn,
            self->fn_execute,
            self->py_curry_cls,
            self->fn_arity,
            self->required_arity,
            1,
            &cls,
            false,
            self->is_type_enforced,
            self->has_defaults,
            self->allow_partial,
            self->direct_cpp_fn,
            self->drop_first_arg,
            self->n_validators,
            self->validators
        );
        if (!bound) return nullptr;
        if (self->cached_owner == nullptr) {
            Py_INCREF(cls);
            self->cached_owner = cls;
            Py_INCREF(bound);
            self->cached_bound = bound;
        }
        return bound;
    }

    if (instance != nullptr && instance != Py_None && self->n_bound == 0) {
        return fast_curry_create_internal(
            self->fn,
            self->fn_execute,
            self->py_curry_cls,
            self->fn_arity,
            self->required_arity,
            1,
            &instance,
            false,
            self->is_type_enforced,
            self->has_defaults,
            self->allow_partial,
            self->direct_cpp_fn,
            self->drop_first_arg,
            self->n_validators,
            self->validators
        );
    }

    Py_INCREF(self_obj);
    return self_obj;
}

static void fast_curry_dealloc(PyObject* self_obj) {
    PyFastCurryObject* self = (PyFastCurryObject*)self_obj;
    Py_XDECREF(self->fn);
    Py_XDECREF(self->fn_execute);
    Py_XDECREF(self->py_curry_cls);
    Py_XDECREF(self->py_fallback);
    for (Py_ssize_t i = 0; i < self->n_bound; ++i) Py_XDECREF(self->bound_args[i]);
    Py_XDECREF(self->direct_cpp_fn);
    for (Py_ssize_t i = 0; i < self->n_validators; ++i) Py_XDECREF(self->validators[i]);
    Py_XDECREF(self->cached_owner);
    Py_XDECREF(self->cached_bound);
    PyTypeObject* tp = Py_TYPE(self_obj);
    ((freefunc)PyType_GetSlot(tp, Py_tp_free))(self_obj);
    Py_DECREF(tp);
}

static PyObject* fast_curry_getattro(PyObject* self_obj, PyObject* name) {
    PyObject* res = PyObject_GenericGetAttr(self_obj, name);
    if (res) return res;
    if (!PyErr_ExceptionMatches(PyExc_AttributeError)) return nullptr;
    PyErr_Clear();

    PyFastCurryObject* self = (PyFastCurryObject*)self_obj;

    const char* attr = PyUnicode_AsUTF8(name);
    if (attr) {
        if (std::strcmp(attr, "__isCurried__") == 0) Py_RETURN_TRUE;
        if (std::strcmp(attr, "__arity__") == 0) return PyLong_FromSsize_t(self->fn_arity - self->n_bound);
        if (std::strcmp(attr, "__fnArity__") == 0) return PyLong_FromSsize_t(self->fn_arity);
        if (std::strcmp(attr, "__fn__") == 0) { Py_INCREF(self->fn); return self->fn; }
        if (std::strcmp(attr, "__fnExecute__") == 0) { Py_INCREF(self->fn_execute); return self->fn_execute; }
        if (std::strcmp(attr, "__isTypeEnforced__") == 0) {
            if (self->is_type_enforced) Py_RETURN_TRUE;
            Py_RETURN_FALSE;
        }
        if (std::strcmp(attr, "__isThunk__") == 0) Py_RETURN_FALSE;
        // Mutating curry_obj methods must not mutate a shared/cached py_fallback!
        if (std::strcmp(attr, "flip") == 0 || std::strcmp(attr, "thunkify") == 0) {
            PyObject* args = PyTuple_New(1 + self->n_bound);
            if (!args) return nullptr;
            Py_INCREF(self->fn);
            PyTuple_SetItem(args, 0, self->fn);
            for (Py_ssize_t i = 0; i < self->n_bound; ++i) {
                Py_INCREF(self->bound_args[i]);
                PyTuple_SetItem(args, 1 + i, self->bound_args[i]);
            }
            PyObject* kwargs = PyDict_New();
            if (!kwargs) { Py_DECREF(args); return nullptr; }
            PyDict_SetItemString(kwargs, "__fnExecute__", self->fn_execute);
            PyDict_SetItemString(kwargs, "__isTypeEnforced__", self->is_type_enforced ? Py_True : Py_False);
            PyObject* fresh = PyObject_Call(self->py_curry_cls, args, kwargs);
            Py_DECREF(args);
            Py_DECREF(kwargs);
            if (!fresh) return nullptr;
            PyObject* method = PyObject_GetAttr(fresh, name);
            Py_DECREF(fresh);
            return method;
        }
    }

    PyObject* fb = ensure_py_fallback(self);
    if (!fb) return nullptr;
    return PyObject_GetAttr(fb, name);
}

static PyObject* fast_curry_repr(PyObject* self_obj) {
    PyFastCurryObject* self = (PyFastCurryObject*)self_obj;
    PyObject* fb = ensure_py_fallback(self);
    if (!fb) return nullptr;
    return PyObject_Repr(fb);
}

static PyObject* fast_curry_typeEnforce(PyObject* self_obj, PyObject*) {
    PyFastCurryObject* self = (PyFastCurryObject*)self_obj;
    if (!self->is_type_enforced) {
        PyObject* te_mod = PyImport_ImportModule("type_enforced");
        if (!te_mod) return nullptr;
        PyObject* enforcer_cls = PyObject_GetAttrString(te_mod, "Enforcer");
        Py_DECREF(te_mod);
        if (!enforcer_cls) return nullptr;
        PyObject* new_exec = PyObject_CallOneArg(enforcer_cls, self->fn_execute);
        Py_DECREF(enforcer_cls);
        if (!new_exec) return nullptr;
        Py_DECREF(self->fn_execute);
        self->fn_execute = new_exec;
        self->is_type_enforced = true;
        Py_CLEAR(self->cached_owner);
        Py_CLEAR(self->cached_bound);
        Py_CLEAR(self->py_fallback);
    }
    Py_INCREF(self_obj);
    return self_obj;
}

static PyMethodDef fast_curry_methods[] = {
    {"typeEnforce", (PyCFunction)fast_curry_typeEnforce, METH_NOARGS, "Enable type_enforced on this curried callable"},
    {nullptr, nullptr, 0, nullptr}
};

static PyMemberDef fast_curry_members[] = {
    {"__vectorcalloffset__", T_PYSSIZET, offsetof(PyFastCurryObject, vectorcall), READONLY, nullptr},
    {nullptr, 0, 0, 0, nullptr}
};

static PyType_Slot fast_curry_slots[] = {
    {Py_tp_dealloc, (void*)fast_curry_dealloc},
    {Py_tp_call, (void*)PyVectorcall_Call},
    {Py_tp_descr_get, (void*)fast_curry_descr_get},
    {Py_tp_getattro, (void*)fast_curry_getattro},
    {Py_tp_repr, (void*)fast_curry_repr},
    {Py_tp_methods, (void*)fast_curry_methods},
    {Py_tp_members, (void*)fast_curry_members},
    {0, nullptr}
};

static PyType_Spec fast_curry_spec = {
    "pamda.cpp.FastCurry",
    sizeof(PyFastCurryObject),
    0,
    Py_TPFLAGS_DEFAULT | Py_TPFLAGS_HAVE_VECTORCALL,
    fast_curry_slots
};

static PyObject* fast_curry_create_internal(
    PyObject* fn,
    PyObject* fn_execute,
    PyObject* py_curry_cls,
    Py_ssize_t fn_arity,
    Py_ssize_t required_arity,
    Py_ssize_t n_bound,
    PyObject* const* bound_args,
    bool is_classmethod,
    bool is_type_enforced,
    bool has_defaults,
    bool allow_partial,
    PyObject* direct_cpp_fn,
    bool drop_first_arg,
    Py_ssize_t n_validators,
    PyObject* const* validators
) {
    PyFastCurryObject* obj = PyObject_New(PyFastCurryObject, PyFastCurry_Type);
    if (!obj) return nullptr;
    obj->vectorcall = fast_curry_vectorcall;
    Py_INCREF(fn);
    obj->fn = fn;
    Py_INCREF(fn_execute);
    obj->fn_execute = fn_execute;
    Py_INCREF(py_curry_cls);
    obj->py_curry_cls = py_curry_cls;
    obj->py_fallback = nullptr;
    obj->fn_arity = fn_arity;
    obj->required_arity = required_arity;
    obj->n_bound = n_bound;
    for (Py_ssize_t i = 0; i < MAX_FAST_BOUND; ++i) {
        if (i < n_bound) {
            Py_INCREF(bound_args[i]);
            obj->bound_args[i] = bound_args[i];
        } else {
            obj->bound_args[i] = nullptr;
        }
    }
    obj->is_classmethod = is_classmethod;
    obj->is_type_enforced = is_type_enforced;
    obj->has_defaults = has_defaults;
    obj->allow_partial = allow_partial;
    Py_XINCREF(direct_cpp_fn);
    obj->direct_cpp_fn = direct_cpp_fn;
    obj->drop_first_arg = drop_first_arg;
    obj->n_validators = n_validators;
    for (Py_ssize_t i = 0; i < MAX_FAST_TOTAL; ++i) {
        if (i < n_validators && validators && validators[i]) {
            Py_INCREF(validators[i]);
            obj->validators[i] = validators[i];
        } else {
            obj->validators[i] = nullptr;
        }
    }
    obj->cached_owner = nullptr;
    obj->cached_bound = nullptr;
    return (PyObject*)obj;
}

static nb::object create_fast_curry(
    nb::handle fn,
    nb::handle fn_execute,
    nb::handle py_curry_cls,
    Py_ssize_t fn_arity,
    Py_ssize_t required_arity,
    bool is_classmethod,
    bool is_type_enforced,
    bool has_defaults,
    nb::handle direct_cpp_fn,
    bool drop_first_arg,
    nb::handle validators_obj,
    bool allow_partial
) {
    PyObject* direct_ptr = (direct_cpp_fn.is_none()) ? nullptr : direct_cpp_fn.ptr();
    PyObject* val_ptrs[MAX_FAST_TOTAL];
    Py_ssize_t n_val = 0;
    if (!validators_obj.is_none() && PyList_Check(validators_obj.ptr())) {
        n_val = PyList_GET_SIZE(validators_obj.ptr());
        if (n_val > MAX_FAST_TOTAL) n_val = MAX_FAST_TOTAL;
        for (Py_ssize_t i = 0; i < n_val; ++i) {
            PyObject* v = PyList_GET_ITEM(validators_obj.ptr(), i);
            val_ptrs[i] = (v == Py_None) ? nullptr : v;
        }
    }
    PyObject* obj = fast_curry_create_internal(
        fn.ptr(),
        fn_execute.ptr(),
        py_curry_cls.ptr(),
        fn_arity,
        required_arity,
        0,
        nullptr,
        is_classmethod,
        is_type_enforced,
        has_defaults,
        allow_partial,
        direct_ptr,
        drop_first_arg,
        n_val,
        val_ptrs
    );
    if (!obj) throw nb::python_error();
    return nb::steal(obj);
}

void init_fast_curry(nb::module_& m) {
    if (!PyFastCurry_Type) {
        PyFastCurry_Type = (PyTypeObject*)PyType_FromSpec(&fast_curry_spec);
        if (!PyFastCurry_Type) throw nb::python_error();
        Py_INCREF(PyFastCurry_Type);
        PyModule_AddObject(m.ptr(), "FastCurry", (PyObject*)PyFastCurry_Type);
    }
    m.def(
        "create_fast_curry",
        &create_fast_curry,
        nb::arg("fn"),
        nb::arg("fn_execute"),
        nb::arg("py_curry_cls"),
        nb::arg("fn_arity"),
        nb::arg("required_arity"),
        nb::arg("is_classmethod") = false,
        nb::arg("is_type_enforced") = false,
        nb::arg("has_defaults") = false,
        nb::arg("direct_cpp_fn") = nb::none(),
        nb::arg("drop_first_arg") = false,
        nb::arg("validators") = nb::none(),
        nb::arg("allow_partial") = true
    );
}

} // namespace pamda_cpp
