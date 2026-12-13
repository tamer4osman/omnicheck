# SPRINT-31 W2 fixture: one planted fact per proven-state rule, plus
# the boundary negatives. Exact counts live in test_sprint31.c:
# OC037=1, OC038=1.
def sample37(node):
    p = None  # OC037: the null write
    v = p.value  # OC037 fires: the attribute read of the null-proven local
    dead = v + 1
    dead = v + 2  # OC038 fires: the first store was never read
    use(dead)
    q = node.tag  # negative: a real write
    use(q)
    return v + use(dead)
