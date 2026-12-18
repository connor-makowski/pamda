import types
from functools import update_wrapper
import type_enforced
from pamda._cpp import HAS_CPP, cpp
from pamda.pamda_curry import make_curry

# Methods on `pamda` that bypass the Python trampoline frame and dispatch
# directly from C++ FastCurry -> C++ type validation -> C++ impl.
_DIRECT_CPP_METHODS = (
    {
        "path": cpp.path,
        "pathOr": cpp.pathOr,
        "hasPath": cpp.hasPath,
        "assocPath": cpp.assocPath,
        "dissocPath": cpp.dissocPath,
        "project": cpp.project,
        "pivot": cpp.pivot,
        "flatten": cpp.flatten,
        "unnest": cpp.unnest,
        "mergeDeep": cpp.mergeDeep,
        "pluck": cpp.pluck,
        "groupKeys": cpp.groupKeys,
        "nest": cpp.nest,
        "nestItem": cpp.nestItem,
        "props": cpp.props,
        "zip": cpp.zip,
        "zipObj": cpp.zipObj,
        "mean": cpp.mean,
        "median": cpp.median,
    }
    if HAS_CPP
    else {}
)


def typed_curry_wrap(clsFnMethod, direct_cpp_fn=None):
    """
    Function:

    - Wraps a function, method, staticmethod, classmethod, or all callable attributes of a class with currying and `type_enforced` runtime validation
    - When C++ acceleration is active, binds direct C++ targets for methods listed in `_DIRECT_CPP_METHODS`

    Requires:

    - `clsFnMethod`:
        - Type: class | function | method | staticmethod | classmethod
        - What: The target class or callable to wrap

    Optional:

    - `direct_cpp_fn`:
        - Type: callable | None
        - What: Optional direct C++ implementation to attach to the wrapped callable
        - Default: None
    """
    if isinstance(clsFnMethod, staticmethod):
        return staticmethod(
            make_curry(
                clsFnMethod.__func__,
                is_classmethod=False,
                is_type_enforced=True,
                direct_cpp_fn=direct_cpp_fn,
            )
        )
    elif isinstance(clsFnMethod, classmethod):
        return make_curry(
            clsFnMethod.__func__,
            is_classmethod=True,
            is_type_enforced=True,
            direct_cpp_fn=direct_cpp_fn,
        )
    elif isinstance(clsFnMethod, (types.FunctionType, types.MethodType)):
        return make_curry(
            clsFnMethod,
            is_classmethod=False,
            is_type_enforced=True,
            direct_cpp_fn=direct_cpp_fn,
        )
    else:
        for key, value in clsFnMethod.__dict__.items():
            if hasattr(value, "__call__") or isinstance(
                value, (classmethod, staticmethod)
            ):
                setattr(
                    clsFnMethod,
                    key,
                    typed_curry_wrap(
                        value, direct_cpp_fn=_DIRECT_CPP_METHODS.get(key)
                    ),
                )
        return clsFnMethod


def bind_cpp_utils(cls):
    """
    Function:

    - Binds C++ accelerated static methods onto `pamda_utils` once at import time when the C++ extension is active
    - Leaves `pamda_utils` untouched when running in pure-Python fallback mode

    Requires:

    - `cls`:
        - Type: class
        - What: The `pamda_utils` class to bind C++ implementations onto

    Returns:

    - Type: class
    - What: The updated `pamda_utils` class
    """
    if not HAS_CPP:
        return cls

    # 1. Zero-Python-frame direct C++ bindings for non-default static methods
    for name, cpp_fn in (
        ("read_json", cpp.read_json),
        ("write_csv", cpp.write_csv),
        ("getForceDict", cpp.getForceDict),
    ):
        orig = cls.__dict__.get(name)
        if orig is None:
            continue
        raw_fn = orig.__func__ if isinstance(orig, staticmethod) else orig
        # Unwrap FunctionMethodEnforcer if already wrapped by type_enforced
        py_fn = getattr(raw_fn, "__fn__", raw_fn)
        fast_obj = make_curry(
            py_fn,
            is_classmethod=False,
            is_type_enforced=True,
            direct_cpp_fn=cpp_fn,
            allow_partial=False,
        )
        setattr(cls, name, staticmethod(fast_obj))

    # 2. Import-time C++ bindings for static methods with optional defaults
    _cpp_write_json = cpp.write_json
    _cpp_read_csv = cpp.read_csv

    def write_json(filename: str, data, pretty: bool = False):
        _cpp_write_json(filename, data, pretty)

    orig_wj = cls.__dict__.get("write_json")
    if orig_wj is not None:
        raw_wj = (
            orig_wj.__func__ if isinstance(orig_wj, staticmethod) else orig_wj
        )
        update_wrapper(write_json, getattr(raw_wj, "__fn__", raw_wj))
    setattr(cls, "write_json", staticmethod(type_enforced.Enforcer(write_json)))

    def read_csv(
        filename: str,
        return_dict: bool = True,
        cast_items: bool = True,
        cast_dict: dict | str | None = None,
        return_type: str | None = None,
    ):
        assert return_type in [
            None,
            "list_of_dicts",
            "dict_of_lists",
            "list_of_row_lists",
            "list_of_col_lists",
        ], f"Invalid return_type: {return_type}"
        resolved = (
            ("list_of_dicts" if return_dict else "list_of_row_lists")
            if return_type is None
            else return_type
        )
        return _cpp_read_csv(filename, cast_items, cast_dict, resolved)

    orig_rc = cls.__dict__.get("read_csv")
    if orig_rc is not None:
        raw_rc = (
            orig_rc.__func__ if isinstance(orig_rc, staticmethod) else orig_rc
        )
        update_wrapper(read_csv, getattr(raw_rc, "__fn__", raw_rc))
    setattr(cls, "read_csv", staticmethod(type_enforced.Enforcer(read_csv)))

    return cls


def staticmethod_wrap(clsFnMethod):
    if isinstance(clsFnMethod, (types.FunctionType, types.MethodType)):
        return staticmethod(clsFnMethod)
    else:
        for key, value in clsFnMethod.__dict__.items():
            if hasattr(value, "__call__"):
                setattr(clsFnMethod, key, staticmethod_wrap(value))
        return clsFnMethod


def classmethod_wrap(clsFnMethod):
    if isinstance(clsFnMethod, (types.FunctionType, types.MethodType)):
        return classmethod(clsFnMethod)
    else:
        for key, value in clsFnMethod.__dict__.items():
            if hasattr(value, "__call__"):
                setattr(clsFnMethod, key, classmethod_wrap(value))
        return clsFnMethod
