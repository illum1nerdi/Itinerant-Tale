"""Test of regress.py's save-state cache pruning: python -I tools/test_regress_states.py"""
import os, sys, tempfile, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import regress

def mk(d, name, age_s, size=10):
    p = os.path.join(d, name)
    with open(p, "wb") as f:
        f.write(b"x" * size)
    t = time.time() - age_s
    os.utime(p, (t, t))
    return p

with tempfile.TemporaryDirectory() as d:
    other = mk(d, "a-otherbuild.state", 120)          # another live build: kept
    recent = mk(d, "a-mine.state", 10)
    old = mk(d, "a-old.state", 20 * 3600)             # unused 20 h: pruned
    rem = regress.prune_states(d)
    assert rem == [old], rem
    assert os.path.exists(other) and os.path.exists(recent)
    # cap: oldest unprotected go first, protected ones stay
    mid1 = mk(d, "m1.state", 7200, 100)
    mid2 = mk(d, "m2.state", 3 * 3600, 100)
    rem = regress.prune_states(d, cap=150)
    assert rem == [mid2], rem
    assert os.path.exists(other) and os.path.exists(mid1)
    rem = regress.prune_states(d, cap=0)
    assert not os.path.exists(mid1) and os.path.exists(other) and os.path.exists(recent)
print("ok")
