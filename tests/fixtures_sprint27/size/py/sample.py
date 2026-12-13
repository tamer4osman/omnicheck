"""The W6 size corpus (python): the same shapes as the C corpus, with
the elif chain pinning the flat chain-break increment. Pinned by
test_sprint27's counts."""


# Four nested levels: the boundary, still inside the maximum.
def deep_ok(a):
    if a:
        if a:
            if a:
                if a:
                    return 1
    return 0


# Five nested levels: OC022 fires on the fifth.
def deep_bad(a):
    if a:
        if a:
            if a:
                if a:
                    if a:
                        return 1
    return 0


# Five parameters: the boundary, still inside the maximum.
def long_params_ok(a, b, c, d, e):
    return a + b + c + d + e


# Six parameters: OC023 fires.
def long_params_bad(a, b, c, d, e, f):
    return a + b + c + d + e + f


# Score 14: exactly at the threshold, OC024 stays quiet.
def logic_ok(a):
    if a == 1:
        a = 1
    elif a == 2:
        a = 2
    elif a == 3:
        a = 3
    elif a == 4:
        a = 4
    elif a == 5:
        a = 5
    elif a == 6:
        a = 6
    elif a == 7:
        a = 7
    elif a == 8:
        a = 8
    elif a == 9:
        a = 9
    elif a == 10:
        a = 10
    elif a == 11:
        a = 11
    elif a == 12:
        a = 12
    elif a == 13:
        a = 13
    return a


# Score 16: OC024 fires.
def logic_bad(a):
    if a == 1:
        a = 1
    elif a == 2:
        a = 2
    elif a == 3:
        a = 3
    elif a == 4:
        a = 4
    elif a == 5:
        a = 5
    elif a == 6:
        a = 6
    elif a == 7:
        a = 7
    elif a == 8:
        a = 8
    elif a == 9:
        a = 9
    elif a == 10:
        a = 10
    elif a == 11:
        a = 11
    elif a == 12:
        a = 12
    elif a == 13:
        a = 13
    elif a == 14:
        a = 14
    elif a == 15:
        a = 15
    return a
