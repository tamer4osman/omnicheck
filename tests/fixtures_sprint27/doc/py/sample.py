"""The W5 doc corpus (python): the OC020/OC021 positive and
boundary-negative shapes, pinned by test_sprint27's counts. Every
top-level public function is importable surface, so OC021's count is
exactly the number of undocumented definitions: one."""


def doc_param_ok(a, b):
    """Adds two values.

    :param a: the first addend
    :param b: the second addend
    """
    return a + b


def doc_param_typed(mode):
    """Sets the mode.

    :param int mode: the sphinx typed form still names the NAME
    """
    return mode


def doc_param_stale(mode):
    """Sets the mode.

    :param ghost: the old mode name (renamed away)
    """
    return mode  # OC020 fires here (the parameter was renamed away)


def doc_missing_ok(x):
    """Reads the width."""
    return x


def doc_missing(x):
    return x  # OC021 fires here (nothing documents the definition)

# _doc_private is a helper, not surface: never OC021 (OC005's domain).


def _doc_private(x):
    return x


def doc_uses_private(x):
    """Wraps the helper."""
    return _doc_private(x)
