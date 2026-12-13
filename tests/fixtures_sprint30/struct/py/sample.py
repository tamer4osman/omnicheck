# SPRINT-30 W3 fixture: one planted fact per structure-tier rule.
# Exact counts in test_sprint30.c: OC030=0 (the python block cannot be
# empty without a pass statement -- the grammar fact), OC031=1,
# OC032=0 (the match default is a wildcard arm: the documented absence).
def sample30b(x):
    r = 0
    if x == 1:                # OC031: the identical branches
        r = r + 1
    else:
        r = r + 1
    if x == 2:                # negative: else-if chains stay out
        r = r + 2
    elif x == 3:
        r = r + 3
    return r
