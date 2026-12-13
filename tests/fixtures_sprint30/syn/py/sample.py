# SPRINT-30 W2 fixture: one planted fact per comparison-tier rule,
# plus the boundary negatives. Exact counts in test_sprint30.c:
# OC025=1, OC026=1, OC027=1, OC028=1, OC029=1.
def sample30(x, d):
    t = True if x else False  # OC026: both branches boolean literals
    if x < x:                 # OC025: relational identical operands
        return 1
    if 1:                     # OC027: the bare literal condition
        t = x if x else True  # negative: mixed non-boolean branches
    if x == True:             # OC028: the boolean literal comparison
        return 2
    if d == 0.5:              # OC029: the float equality
        return 3
    return 0
