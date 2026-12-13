# The W2 shape corpus (Python): the OC014-016 shapes plus the OC017
# exclusion boundary (the walrus is intentional), pinned by
# test_sprint27.


def pos_unreach(a):
    if a > 0:
        return 1
        a = 2  # OC014
    return a


def pos_self(x):
    y = x
    y = y  # OC015
    return x != x  # neg


def pos_dup(a):
    if a == 1:
        return 10
    elif a == 2:
        return 20
    elif a == 1:  # OC016
        return 30
    return 0


def pos_walrus(a):
    if (n := a + 1) > 2:  # neg: OC017 is disabled for python
        return n
    return 0
