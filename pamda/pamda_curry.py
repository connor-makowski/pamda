import types, threading, ctypes
from functools import update_wrapper
import type_enforced
from pamda._cpp import HAS_CPP, cpp


class curry_obj:
    def __init__(
        self,
        __fn__,
        *__args__,
        __flips__=(),
        __fnExecute__=None,
        __isThunk__=False,
        __isTypeEnforced__=False,
        **__kwargs__,
    ):
        update_wrapper(self, __fn__)
        self.__fn__ = __fn__
        self.__fnExecute__ = (
            __fnExecute__ if __fnExecute__ is not None else __fn__
        )
        self.__args__ = __args__
        self.__kwargs__ = __kwargs__
        self.__isCurried__ = True
        self.__isThunk__ = __isThunk__
        self.__isTypeEnforced__ = __isTypeEnforced__
        self.__flips__ = list(__flips__) if __flips__ else []
        self.__fnArity__ = self.__getFnArity__()
        self.__arity__ = self.__getArity__(__args__, __kwargs__)
        self.__thread__ = None
        self.__thread_results__ = None
        self.__get_fn_arg_default_keys__()
        self.__required_arity__ = self.__fnArity__ - len(
            self.__fn_arg_default_keys__
        )
        self.__has_defaults__ = len(self.__fn_arg_default_keys__) > 0
        self.__fast_eligible__ = (
            not self.__isThunk__ and not self.__flips__ and not self.__kwargs__
        )

    def __call__(self, *args, **kwargs):
        # Fast path: no kwargs, no flips, no thunk, no pre-bound kwargs
        if self.__fast_eligible__ and not kwargs:
            new_args = self.__args__ + args if self.__args__ else args
            n = len(new_args)
            req = self.__required_arity__
            if n == req or (
                self.__has_defaults__ and req < n <= self.__fnArity__
            ):
                return self.__fnExecute__(*new_args)
            if n < req:
                return curry_obj(
                    self.__fn__,
                    *new_args,
                    __isTypeEnforced__=self.__isTypeEnforced__,
                    __fnExecute__=self.__fnExecute__,
                )
            self.__exception__("Too many arguments were supplied")

        new_args = self.__args__ + args if self.__args__ else args
        if self.__kwargs__:
            new_kwargs = (
                {**self.__kwargs__, **kwargs}
                if kwargs
                else dict(self.__kwargs__)
            )
        else:
            new_kwargs = kwargs

        # Create a comprehensive set of assigned variable names to determine arity
        assigned_vars = set(self.__fn_arg_default_keys__)
        assigned_vars.update(self.__fn_arg_keys__[: len(new_args)])
        if new_kwargs:
            assigned_vars.update(new_kwargs.keys())
        arity = self.__fnArity__ - len(assigned_vars)
        if arity < 0:
            self.__exception__("Too many arguments were supplied")
        elif arity == 0:
            if self.__flips__:
                new_args = self.__unflipArgs__(new_args)
            if (not self.__isThunk__) or (len(args) + len(kwargs) == 0):
                results = self.__fnExecute__(*new_args, **new_kwargs)
                if self.__thread__ is not None:
                    self.__thread_results__ = results
                return results
        return curry_obj(
            self.__fn__,
            *new_args,
            __flips__=self.__flips__,
            __isThunk__=self.__isThunk__,
            __isTypeEnforced__=self.__isTypeEnforced__,
            __fnExecute__=self.__fnExecute__,
            **new_kwargs,
        )

    def __get__(self, instance, owner):
        def bind(*args, **kwargs):
            if instance is not None and self.__arity__ == self.__fnArity__:
                return self.__call__(instance, *args, **kwargs)
            else:
                return self.__call__(*args, **kwargs)

        update_wrapper(bind, self)
        return bind

    def __repr__(self):
        return f"<curried {self.__fn__.__module__}.{self.__fn__.__qualname__} object at {hex(id(self))}>"

    def __getArity__(self, args, kwargs):
        return self.__fnArity__ - (len(args) + len(kwargs))

    def __getFnArity__(self):
        if not isinstance(self.__fn__, (types.MethodType, types.FunctionType)):
            self.__exception__(
                "A non function was passed as a function and does not have any arity. See the stack trace above for more information."
            )
        extra_method_input_count = (
            1 if isinstance(self.__fn__, (types.MethodType)) else 0
        )
        return self.__fn__.__code__.co_argcount - extra_method_input_count

    def __get_fn_arg_default_keys__(self):
        """
        Get the default values of the passed function or method and store them in `self.__fn_defaults__`.
        """
        code = self.__fn__.__code__
        self.__fn_var_keys__ = list(code.co_varnames)
        self.__fn_arg_keys__ = self.__fn_var_keys__[: code.co_argcount]
        if self.__fn__.__defaults__ is not None:
            self.__fn_arg_default_keys__ = self.__fn_arg_keys__[
                -len(self.__fn__.__defaults__) :
            ]
        else:
            self.__fn_arg_default_keys__ = []
        if self.__fn__.__kwdefaults__ is not None:
            self.__fn_arg_default_keys__.extend(
                list(self.__fn__.__kwdefaults__.keys())
            )

    def thunkify(self):
        self.__isThunk__ = True
        self.__fast_eligible__ = False
        return self

    def flip(self):
        if self.__arity__ < 2:
            self.__exception__(
                "To `flip` a function, it  must have an arity of at least 2 (take two or more inputs)"
            )
        self.__flips__ = [len(self.__args__)] + self.__flips__
        self.__fast_eligible__ = False
        return self

    def __unflipArgs__(self, args):
        args = list(args)
        for flip in self.__flips__:
            arg = args.pop(flip + 1)
            args.insert(flip, arg)
        return tuple(args)

    def __exception__(self, message):
        pre_message = (
            f"({self.__fn__.__module__}.{self.__fn__.__qualname__}_curried): "
        )
        raise Exception(pre_message + message)

    def typeEnforce(self):
        if not self.__isTypeEnforced__:
            self.__fnExecute__ = type_enforced.Enforcer(self.__fnExecute__)
            self.__isTypeEnforced__ = True
        return self

    def asyncRun(self, daemon=False):
        if not self.__isThunk__ and self.__arity__ == 0:
            self.__exception__(
                f"To `asyncRun` a Function, it must be a thunk with arity 0"
            )
        if self.__thread__ is not None:
            self.__exception__(
                "`asyncRun` has already been executed on this thunk"
            )
        self.__thread_completed__ = False

        def _run():
            try:
                self()
            except SystemExit:
                pass

        self.__thread__ = threading.Thread(target=_run)
        self.__thread__.daemon = daemon
        self.__thread__.start()
        return self

    def asyncWait(self):
        if self.__thread__ == None:
            self.__exception__(
                f"To `asyncWait` a Function, it must be `asyncRun` first"
            )
        if not self.__thread_completed__:
            self.__thread__.join()
            self.__thread_completed__ = True
        return self.__thread_results__

    def asyncKill(self):
        if self.__thread__ == None:
            self.__exception__(
                f"To `asyncKill` a Function, it must be `asyncRun` first"
            )
        if self.__thread_completed__:
            return self.__thread_results__

        thread_id = self.__thread__.ident
        if thread_id is None:
            self.__exception__(
                f"Cannot `asyncKill` a Function that does not have a thread id"
            )

        # Use ctypes to set the async exception
        try:
            res = ctypes.pythonapi.PyThreadState_SetAsyncExc(
                ctypes.c_long(thread_id), ctypes.py_object(SystemExit)
            )
        except:
            self.__exception__(
                f"Failed to `asyncKill`: Something failed when seting the Exit state for thread id ({thread_id})"
            )
        if res == 0:
            self.__exception__(
                f"Failed to `asyncKill`: Thread id not found ({thread_id})"
            )
        elif res == 1:
            # Success, thread killed join the thread to clean up resources
            self.__thread_completed__ = True
            self.__thread__.join()
            return self.__thread_results__
        elif res > 1:
            # Something is wrong, set it back to 0
            ctypes.pythonapi.PyThreadState_SetAsyncExc(thread_id, 0)
            self.__exception__(
                f"Failed to `asyncKill`: ctypes returned multiple results for thread id ({thread_id}). This should not happen. Returned thread state back to normal."
            )


def _build_fast_validators(fn, fn_execute, drop_first: bool):
    """
    Function:

    - Builds per-parameter C++ FastCurry validators from a function's type annotations
    - Uses direct CPython type checks for simple/union built-in types and `type_enforced`'s C++ `Validator` for generic annotations

    Requires:

    - `fn`:
        - Type: function
        - What: The original Python function whose type hints should be inspected
    - `fn_execute`:
        - Type: callable
        - What: The fallback callable wrapped with `type_enforced`
    - `drop_first`:
        - Type: bool
        - What: Whether to skip the first parameter (`self` / `cls`) when matching parameters to a direct C++ target

    Returns:

    - Type: list | None
    - What: List of per-parameter validators (`None`, `type`, `tuple[type, ...]`, or `type_enforced.cpp.Validator`), or `None` if direct validation is not applicable
    """
    import typing

    try:
        hints = typing.get_type_hints(fn)
    except Exception:
        return None
    if "return" in hints:
        # Let type_enforced handle return-type validation
        return None

    code = fn.__code__
    start = 1 if drop_first else 0
    param_names = code.co_varnames[start : code.co_argcount]
    validators = []

    te_cpp = None
    te_enforcer = None

    for name in param_names:
        ann = hints.get(name, None)
        if ann is None or ann is typing.Any:
            validators.append(None)
            continue
        if isinstance(ann, type):
            validators.append(ann)
            continue
        origin = typing.get_origin(ann)
        if origin in (typing.Union, types.UnionType):
            uargs = typing.get_args(ann)
            if all(isinstance(a, type) for a in uargs):
                validators.append(tuple(uargs))
                continue
        # Complex/generic annotation (e.g. list[str], list[dict]): use type_enforced's C++ Validator!
        if te_cpp is None:
            try:
                from type_enforced import cpp as _te_cpp
                from type_enforced.enforcer import FunctionMethodEnforcer

                te_cpp = _te_cpp
                te_enforcer = FunctionMethodEnforcer(fn)
                te_enforcer.__get_checkable_types__()
            except Exception:
                return None
        try:
            spec = te_enforcer.__checkable_types__.get(name)
            if spec is None:
                return None
            v = te_cpp.create_validator(spec, None)
            if v is None:
                return None
            validators.append(v)
        except Exception:
            return None

    return validators


def make_curry(
    fn,
    is_classmethod: bool = False,
    is_type_enforced: bool = False,
    direct_cpp_fn=None,
    allow_partial: bool = True,
):
    """
    Function:

    - Creates a C++ PEP 590 vectorcall `FastCurry` object when the C++ extension is active, falling back to pure-Python `curry_obj` otherwise

    Requires:

    - `fn`:
        - Type: function | method
        - What: The callable to wrap

    Optional:

    - `is_classmethod`:
        - Type: bool
        - What: Whether to bind the owning class via descriptor access (equivalent to `@classmethod`)
        - Default: False
    - `is_type_enforced`:
        - Type: bool
        - What: Whether to enable runtime type enforcement via `type_enforced`
        - Default: False
    - `direct_cpp_fn`:
        - Type: callable | None
        - What: Optional direct C++ `METH_FASTCALL` target to bypass the Python wrapper frame on the hot path
        - Default: None
    - `allow_partial`:
        - Type: bool
        - What: Whether supplying fewer than the required arguments returns a partially applied callable
        - Default: True

    Returns:

    - Type: FastCurry | curry_obj | classmethod
    - What: The wrapped callable ready for direct or curried invocation
    """
    if HAS_CPP and isinstance(fn, (types.FunctionType, types.MethodType)):
        extra = 1 if isinstance(fn, types.MethodType) else 0
        fn_arity = fn.__code__.co_argcount - extra
        n_defaults = len(fn.__defaults__) if fn.__defaults__ else 0
        n_kwdefaults = len(fn.__kwdefaults__) if fn.__kwdefaults__ else 0
        has_defaults = (n_defaults + n_kwdefaults) > 0
        required_arity = fn_arity - n_defaults - n_kwdefaults
        fn_execute = type_enforced.Enforcer(fn) if is_type_enforced else fn

        validators = None
        use_direct = None
        if direct_cpp_fn is not None and not has_defaults:
            if is_type_enforced:
                validators = _build_fast_validators(
                    fn, fn_execute, drop_first=is_classmethod
                )
                if validators is not None:
                    use_direct = direct_cpp_fn
            else:
                use_direct = direct_cpp_fn

        return cpp.create_fast_curry(
            fn,
            fn_execute,
            curry_obj,
            fn_arity,
            required_arity,
            is_classmethod,
            is_type_enforced,
            has_defaults,
            use_direct,
            is_classmethod,
            validators,
            allow_partial,
        )
    obj = curry_obj(fn)
    if is_type_enforced:
        obj.typeEnforce()
    return classmethod(obj) if is_classmethod else obj
