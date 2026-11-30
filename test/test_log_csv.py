# python3 test/test_log_csv.py
import pathlib
import sys

sys.path.insert(0, str(pathlib.Path(__file__).parents[1] / "tools"))
from log_csv import accuracy, direction, parse

r = parse("D,1200,-45.6,-30.1,-31.0,-200.0,-10,0.55\r\n")
assert r["angle"] == -45.6 and r["lag"] == -10
assert parse("# level A -50") is None and parse("D,1,2") is None and parse("D,a,b,c,d,e,f,g") is None
assert [direction(x) for x in (-90, -10, 30, 60, 150, -170)] == ["left", "front", "front", "right", "back", "back"]
assert accuracy([r, {"angle": 60}], "left") == (1, 2, 50.0)
assert accuracy([], "left")[2] is None
print("ALL PASS")
