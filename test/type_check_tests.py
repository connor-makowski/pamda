import pytest
from pamda import pamda


def test_curryTyped_valid():
    @pamda.curryTyped
    def my_fn(a: int, b: list[str]) -> str:
        return str(a) + b[0]

    assert my_fn(1)(["2"]) == "12"


def test_curryTyped_invalid_list_item_type():
    @pamda.curryTyped
    def my_fn(a: int, b: list[str]) -> str:
        return str(a) + b[0]

    with pytest.raises(Exception):
        my_fn(1)([2])


def test_curryTyped_invalid_arg_type():
    @pamda.curryTyped
    def my_fn(a: int, b: list[str]) -> str:
        return str(a) + b[0]

    with pytest.raises(Exception):
        my_fn(1)(2)


def test_direct_cpp_type_enforcement():
    with pytest.raises(TypeError, match="TypeEnforced Exception"):
        pamda.path(123, {"a": 1})
    with pytest.raises(TypeError, match="TypeEnforced Exception"):
        pamda.path(["a"], "not_a_dict")
    with pytest.raises(TypeError, match="TypeEnforced Exception"):
        pamda.assocPath(["a"], 1, "not_a_dict")
    with pytest.raises(TypeError, match="TypeEnforced Exception"):
        pamda.project([1], [{"a": 1}])
    with pytest.raises(TypeError, match="TypeEnforced Exception"):
        pamda.pivot([1])
