from collections import defaultdict
import pytest
from pamda import pamda


def test_utils_methods_do_not_curry_on_missing_args():
    with pytest.raises(TypeError):
        pamda.read_json()
    with pytest.raises(TypeError):
        pamda.write_csv("unused.csv")
    with pytest.raises(TypeError):
        pamda.getForceDict({})


def test_flip_and_thunkify_do_not_mutate_cached_pamda_methods():
    flipped_div = pamda.flip(pamda.safeDivide)
    assert flipped_div(10, 2) == 5.0
    # Original pamda.safeDivide must remain unflipped (denominator first)
    assert pamda.safeDivide(2, 10) == 5.0

    thunk_add = pamda.thunkify(pamda.add)
    t = thunk_add(2, 3)
    assert t() == 5
    # Original pamda.add must remain eager (non-thunk)
    assert pamda.add(2, 3) == 5

    # In C++ mode FastCurry exposes .flip() / .thunkify() directly; must not mutate cached descriptor
    if pamda.has_cpp():
        assert pamda.safeDivide.flip()(10, 2) == 5.0
        assert pamda.safeDivide(2, 10) == 5.0
        assert pamda.add.thunkify()(2, 3)() == 5
        assert pamda.add(2, 3) == 5


def test_subclassing_pamda():
    class MyPamda(pamda):
        def add_one(self, x):
            return self.inc(x)

    mp = MyPamda()
    assert mp.add_one(4) == 5
    assert mp.path(["a", "b"], {"a": {"b": 9}}) == 9
    assert MyPamda.path(["a", "b"])({"a": {"b": 9}}) == 9


def test_path_and_hasPath_edge_cases():
    data = {"a": None, "b": [10, 20, 30]}
    assert pamda.hasPath(["a"], data) is True
    assert pamda.path(["a"], data) is None
    assert pamda.pathOr("missing", ["a"], data) is None
    assert pamda.pathOr("missing", ["z"], data) == "missing"
    assert pamda.hasPath([], data) is True
    assert pamda.path([], data) == data
    assert pamda.pathOr("missing", [], data) == data
    # Negative list index
    assert pamda.path(["b", -1], data) == 30
    assert pamda.pathOr("miss", ["b", -10], data) == "miss"


def test_assocPath_and_dissocPath_edge_cases():
    with pytest.raises(IndexError):
        pamda.assocPath([], 1, {})

    # Negative list index in assocPath & dissocPath
    d = {"a": [10, 20, 30]}
    assert pamda.assocPath(["a", -1], 99, d) == {"a": [10, 20, 99]}
    assert pamda.dissocPath(["a", 1], d) == {"a": [10, 99]}

    # Non-dict intermediate in dissocPath raises Exception("Path does not exist")
    with pytest.raises(Exception, match="Path does not exist"):
        pamda.dissocPath(["a", "b"], {"a": 1})


def test_dict_subclass_support():
    dd = defaultdict(lambda: 7, {"a": 1})
    assert pamda.path("missing", dd) == 7
    assert pamda.path(["a"], dd) == 1
    assert pamda.project(["a", "missing"], [dd]) == [{"a": 1, "missing": 7}]


def test_empty_container_edge_cases():
    assert pamda.pivot({"a": [], "b": []}) == []
    with pytest.raises(IndexError):
        pamda.pivot([])
    with pytest.raises(IndexError):
        pamda.pivot({})
    with pytest.raises(IndexError):
        pamda.pivot({"a": [1, 2, 3], "b": [4]})

    with pytest.raises(Exception):
        pamda.unnest([])
    with pytest.raises(Exception):
        pamda.pluck("a", [])
    with pytest.raises(Exception):
        pamda.nest(["a"], "b", [])
    with pytest.raises(Exception):
        pamda.nestItem(["a"], [])

    assert pamda.mean([]) is None
    assert pamda.median([]) is None


def test_median_huge_integers_exact():
    base = 10**25
    data = [base + 3, base + 1, base + 2]
    assert pamda.median(data) == base + 2
    assert isinstance(pamda.median(data), int)


def test_mergeDeep_does_not_mutate_inputs():
    a = {"x": {"y": 1, "z": 2}}
    b = {"x": {"y": 10, "w": 3}}
    res = pamda.mergeDeep(b, a)
    assert res == {"x": {"y": 10, "z": 2, "w": 3}}
    assert a == {"x": {"y": 1, "z": 2}}
    assert b == {"x": {"y": 10, "w": 3}}


def test_read_json_edge_cases(tmp_path):
    # Direct UTF-8 (no \u escapes) and huge ints
    p = tmp_path / "utf8_big.json"
    p.write_text(
        '{"café": "🎉", "big": 1000000000000000000000000000000, '
        '"nbig": -1000000000000000000000000000000}',
        encoding="utf-8",
    )
    assert pamda.read_json(str(p)) == {
        "café": "🎉",
        "big": 10**30,
        "nbig": -(10**30),
    }

    # Malformed numbers, empty file, trailing comma
    for bad in ("", "[1, 2,]", "1.", "1e", "1e+", "-"):
        bp = tmp_path / "bad.json"
        bp.write_text(bad, encoding="utf-8")
        with pytest.raises(ValueError):
            pamda.read_json(str(bp))

    # Deeply nested JSON should raise ValueError/RecursionError, never segfault
    deep = tmp_path / "deep.json"
    deep.write_text("[" * 300 + "]" * 300, encoding="utf-8")
    if pamda.has_cpp():
        with pytest.raises(ValueError):
            pamda.read_json(str(deep))


def test_write_json_edge_cases(tmp_path):
    # Circular reference must raise ValueError, never segfault
    circ = []
    circ.append(circ)
    p = tmp_path / "circ.json"
    with pytest.raises(ValueError):
        pamda.write_json(str(p), circ)

    # Non-serializable object raises TypeError
    with pytest.raises(TypeError):
        pamda.write_json(str(p), {"bad": object()})

    # Non-str keys (int, bool, None) serialize like stdlib json.dump
    p2 = tmp_path / "keys.json"
    pamda.write_json(str(p2), {1: "a", True: "b", None: "c"})
    assert pamda.read_json(str(p2)) == {
        "1": "b",
        "null": "c",
    } or pamda.read_json(str(p2)) == {"1": "a", "true": "b", "null": "c"}


def test_read_csv_special_float_strings(tmp_path):
    p = tmp_path / "special.csv"
    p.write_text("a,b,c\ninf,-inf,nan\n", encoding="utf-8")
    assert pamda.read_csv(str(p), cast_items=True) == [
        {"a": "inf", "b": "-inf", "c": "nan"}
    ]
