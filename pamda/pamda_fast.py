from operator import itemgetter
from pamda._cpp import HAS_CPP, cpp


def _py_getForceDict(object: dict | list, key: str | int | tuple):
    """
    An internal version of pamda_utils.getForceDict designed for calling speed
    """
    try:
        value = object[key]
        if not isinstance(value, (dict, list)):
            value = {}
            object[key] = value
    except (KeyError, IndexError):
        value = {}
        object[key] = value
    return value


def _py_assocPath(path: list | str | int | tuple, value, data: dict):
    """
    An internal version of pamda_utils.assocPath designed for calling speed
    """
    if not isinstance(path, (list, tuple)):
        data[path] = value
        return data
    cur = data
    last_idx = len(path) - 1
    for i in range(last_idx):
        key = path[i]
        try:
            nxt = cur[key]
            if not isinstance(nxt, (dict, list)):
                nxt = {}
                cur[key] = nxt
        except (KeyError, IndexError):
            nxt = {}
            cur[key] = nxt
        cur = nxt
    cur[path[last_idx]] = value
    return data


def _py_pathOr(default, path: list, data: dict):
    """
    An internal version of pamda.pathOr designed for calling speed

    Function:

    - Returns the value of a path within a nested dictionary or a default value if that path does not exist

    Requires:

    - `default`:
        - Type: any
        - What: The object to return if the path does not exist
    - `path`:
        - Type: list of strs | str
        - What: The path to pull given the data
    - `data`:
        - Type: dict
        - What: A dictionary to get the path from

    Example:

    ```
    data={'a':{'b':1}}
    pamda.pathOr(default=2, path=['a','c'], data=data) #=> 2
    ```
    """
    if isinstance(path, str):
        if type(data) is dict:
            return data.get(path, default)
        try:
            return data[path]
        except (KeyError, IndexError, TypeError):
            return default
    cur = data
    try:
        for key in path:
            cur = cur[key]
        return cur
    except (KeyError, IndexError, TypeError):
        return default


def _py_groupByHashable(fn, data: list):
    """
    An internal version of pamda.groupBy designed for calling speed

    Function:

    - Splits a list into a dictionary of sublists keyed by the return hashable of a provided function
    - This is a faster version of groupBy without validation overhead
    - It does not require a string return type for the passed fn

    Requires:

    - `fn`:
        - Type: function | method
        - What: The function or method to group by
        - Note: Must return a hashable object
        - Note: This function must be unary (take one input)
        - Note: This function is applied to each item in the list recursively
        - Note: The output of this function is not validated for speed purposes
    - `data`:
        - Type: list
        - What: List of items to apply the function to and then group by the results

    """
    output = {}
    for i in data:
        path = fn(i)
        if path not in output:
            output[path] = []
        output[path].append(i)
    return output


def _py_groupKeys(keys: list, data: list):
    """
    An internal version of pamda.groupKeys designed for calling speed

    Uses operator.itemgetter for C-level key extraction instead of a list
    comprehension, eliminating per-item Python overhead.
    """
    if len(keys) == 1:
        key = keys[0]
        key_fn = lambda item: item[key]
    else:
        getter = itemgetter(*keys)
        key_fn = getter
    output = {}
    for i in data:
        k = key_fn(i)
        if k not in output:
            output[k] = []
        output[k].append(i)
    return list(output.values())


def _py_mergeDeep(update_data, data):
    """
    An internal version of pamda.mergeDeep designed for calling speed

    Function:

    - Recursively merges two nested dictionaries keeping all keys at each layer
    - Values from `update_data` are used when keys are present in both dictionaries

    Requires:

    - `update_data`:
        - Type: any
        - What: The new data that will take precedence during merging
    - `data`:
        - Type: any
        - What: The original data that will be merged into

    Example:

    ```
    data={'a':{'b':{'c':'d'},'e':'f'}}
    update_data={'a':{'b':{'h':'i'},'e':'g'}}
    pamda.mergeDeep(
        update_data=update_data,
        data=data
    ) #=> {'a':{'b':{'c':'d','h':'i'},'e':'g'}}
    ```
    """
    if not isinstance(data, dict) or not isinstance(update_data, dict):
        return update_data
    output = dict(data)
    for key, uval in update_data.items():
        if (
            key in output
            and isinstance(output[key], dict)
            and isinstance(uval, dict)
        ):
            output[key] = _py_mergeDeep(uval, output[key])
        else:
            output[key] = uval
    return output


def _py_pluck(path: list, data: list):
    """
    An internal version of pamda.pluck designed for calling speed

    Special-cases single-key paths to use dict.get() instead of reduce(),
    eliminating per-item function call overhead for the common case.
    """
    if len(path) == 1:
        key = path[0]
        return [i.get(key) for i in data]
    return [__pathOr__(None, path, i) for i in data]


def __getKeyValues__(keys: list, data: dict):
    """
    An internal function to pluck the values of keys out of a dictionary designed for calling speed

    Function:

    - Retrieves the values of a list of keys from a dictionary
    - This is a faster version of getKeys without validation overhead

    Requires:

    - `keys`:
        - Type: list
        - What: The list of keys to retrieve from the dictionary
    - `data`:
        - Type: dict
        - What: The dictionary to retrieve the keys from

    Returns:

    - Type: tuple
    - What: The values of the keys from the dictionary

    """
    return tuple([data[key] for key in keys])


def _py_flatten(data: list):
    """
    An internal version of pamda.flatten designed for calling speed

    Uses an iterative for/else stack instead of recursion. The for loop
    handles iterator exhaustion at C level, avoiding the StopIteration
    exception overhead of a try/except next() approach.
    """
    out = []
    stack = [iter(data)]
    while stack:
        for item in stack[-1]:
            if isinstance(item, list):
                stack.append(iter(item))
                break
            out.append(item)
        else:
            stack.pop()
    return out


def _py_unnest(data: list):
    """
    An internal version of pamda.unnest designed for calling speed

    Uses local variable references for extend/append to avoid repeated
    attribute lookup in the hot loop.
    """
    out = []
    extend = out.extend
    append = out.append
    for i in data:
        if isinstance(i, list):
            extend(i)
        else:
            append(i)
    return out


if HAS_CPP:
    __getForceDict__ = cpp.getForceDict
    __assocPath__ = cpp.assocPathSeq
    __pathOr__ = cpp.pathOr
    __groupByHashable__ = cpp.groupByHashable
    __groupKeys__ = cpp.groupKeys
    __mergeDeep__ = cpp.mergeDeep
    __pluck__ = cpp.pluck
    __flatten__ = cpp.flatten
    __unnest__ = cpp.unnest
else:
    __getForceDict__ = _py_getForceDict
    __assocPath__ = _py_assocPath
    __pathOr__ = _py_pathOr
    __groupByHashable__ = _py_groupByHashable
    __groupKeys__ = _py_groupKeys
    __mergeDeep__ = _py_mergeDeep
    __pluck__ = _py_pluck
    __flatten__ = _py_flatten
    __unnest__ = _py_unnest
