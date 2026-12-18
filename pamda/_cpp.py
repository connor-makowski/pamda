import os

_DISABLE_CPP = os.environ.get("PAMDA_DISABLE_CPP", "").lower() in (
    "1",
    "true",
    "yes",
)

if _DISABLE_CPP:
    cpp = None
    HAS_CPP = False
else:
    try:
        from pamda import cpp as _cpp_mod

        # Guard against PEP 420 importing the source directory `pamda/cpp/`
        # as an empty namespace package when the C++ extension is not built.
        if hasattr(_cpp_mod, "create_fast_curry"):
            cpp = _cpp_mod
            HAS_CPP = True
        else:
            cpp = None
            HAS_CPP = False
    except ImportError:
        cpp = None
        HAS_CPP = False


def has_cpp() -> bool:
    """
    Function:

    - Returns True if pamda's compiled C++ acceleration extension is active, False otherwise

    Returns:

    - Type: bool
    - What: Whether the compiled C++ extension is loaded and enabled

    Example:

    ```
    from pamda import has_cpp
    has_cpp() #=> True
    ```
    """
    return HAS_CPP
