import pytest
from pamda import pamda
from pamda.pamda_timer import pamda_timer


def test_read_csv_no_cast():
    data = pamda.read_csv("test/test_data/data.csv", cast_items=False)
    assert data == [{"a": "1", "b": "true", "c": "1.5", "d": "abc"}]


def test_read_csv_cast_items():
    data = pamda.read_csv("test/test_data/data.csv")
    assert data == [{"a": 1, "b": True, "c": 1.5, "d": "abc"}]


def test_read_csv_cast_dict():
    data = pamda.read_csv(
        "test/test_data/data.csv",
        cast_dict={"a": int, "b": bool, "c": float, "d": str},
    )
    assert data == [{"a": 1, "b": True, "c": 1.5, "d": "abc"}]


def test_read_csv_return_type_list_of_dicts():
    data = pamda.read_csv(
        "test/test_data/data.csv",
        cast_items=False,
        return_type="list_of_dicts",
    )
    assert data == [{"a": "1", "b": "true", "c": "1.5", "d": "abc"}]


def test_read_csv_return_type_dict_of_lists():
    data = pamda.read_csv(
        "test/test_data/data.csv", return_type="dict_of_lists"
    )
    assert data == {"a": [1], "b": [True], "c": [1.5], "d": ["abc"]}


def test_read_csv_return_type_list_of_row_lists():
    data = pamda.read_csv(
        "test/test_data/data.csv", return_type="list_of_row_lists"
    )
    assert data == [["a", "b", "c", "d"], [1, True, 1.5, "abc"]]


def test_read_csv_return_type_list_of_col_lists():
    data = pamda.read_csv(
        "test/test_data/data.csv", return_type="list_of_col_lists"
    )
    assert data == [["a", 1], ["b", True], ["c", 1.5], ["d", "abc"]]


def test_pamda_timer_decorator():
    @pamda_timer(units="ms", iterations=10)
    def my_fn(a, b):
        return a + b

    my_fn.get_time_stats(1, 2)


def test_read_json_basic_and_constants(tmp_path):
    p = tmp_path / "sample.json"
    p.write_text(
        '{"int": 42, "neg": -7, "flt": 3.14e-2, "bools": [true, false], '
        '"null": null, "nan": NaN, "inf": Infinity, "ninf": -Infinity, '
        '"esc": "hello\\n\\t\\"world\\" \\u00e9 \\uD83D\\uDE00", '
        '"nested": [{"k": [1, 2, 3]}, {}]}',
        encoding="utf-8",
    )
    out = pamda.read_json(str(p))
    assert out == {
        "int": 42,
        "neg": -7,
        "flt": 0.0314,
        "bools": [True, False],
        "null": None,
        "nan": None,
        "inf": float("inf"),
        "ninf": float("-inf"),
        "esc": 'hello\n\t"world" \u00e9 \U0001f600',
        "nested": [{"k": [1, 2, 3]}, {}],
    }


def test_read_json_invalid(tmp_path):
    p = tmp_path / "bad.json"
    p.write_text('{"a": 1} trailing', encoding="utf-8")
    with pytest.raises(ValueError):
        pamda.read_json(str(p))


def test_has_cpp():
    import os

    if os.environ.get("PAMDA_REQUIRE_CPP"):
        assert pamda.has_cpp() is True
    elif os.environ.get("PAMDA_REQUIRE_PYTHON"):
        assert pamda.has_cpp() is False
    else:
        assert isinstance(pamda.has_cpp(), bool)


def test_write_and_read_json_roundtrip(tmp_path):
    data = {
        "int": 42,
        "neg": -999999999999,
        "flt": 1.0,
        "flt2": 3.14159,
        "bools": [True, False],
        "none": None,
        "esc": 'line1\nline2\t"quoted" \\slash\\',
        "nested": [{"a": 1}, {"b": []}],
    }
    for pretty in (False, True):
        p = tmp_path / f"rt_{pretty}.json"
        pamda.write_json(str(p), data, pretty=pretty)
        assert pamda.read_json(str(p)) == data


def test_read_csv_quoted_and_nulls(tmp_path):
    p = tmp_path / "quoted.csv"
    p.write_text(
        "name,note,val,flag,empty\n"
        '"Smith, ""Jr""",hello,42,TRUE,\n'
        'Jane,"multi\nline",3.5,false,null\n',
        encoding="utf-8",
    )
    rows = pamda.read_csv(str(p))
    assert rows == [
        {
            "name": 'Smith, "Jr"',
            "note": "hello",
            "val": 42,
            "flag": True,
            "empty": None,
        },
        {
            "name": "Jane",
            "note": "multi\nline",
            "val": 3.5,
            "flag": False,
            "empty": None,
        },
    ]


def test_write_and_read_csv_roundtrip(tmp_path):
    rows = [
        {
            "name": 'Smith, "Jr"',
            "val": 42,
            "flt": 3.5,
            "flag": True,
            "empty": None,
        },
        {"name": "Jane", "val": -7, "flt": 1.0, "flag": False, "empty": None},
    ]
    p1 = tmp_path / "dicts.csv"
    pamda.write_csv(str(p1), rows)
    assert pamda.read_csv(str(p1)) == [
        {
            "name": 'Smith, "Jr"',
            "val": 42,
            "flt": 3.5,
            "flag": True,
            "empty": None,
        },
        {"name": "Jane", "val": -7, "flt": 1, "flag": False, "empty": None},
    ]

    p2 = tmp_path / "lists.csv"
    pamda.write_csv(str(p2), [["a", "b"], [1, "x,y"], [2, "z"]])
    assert pamda.read_csv(str(p2), return_type="list_of_row_lists") == [
        ["a", "b"],
        [1, "x,y"],
        [2, "z"],
    ]
