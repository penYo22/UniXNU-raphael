#!/usr/bin/env python3
"""Read-only host guard for Darwin-only literal names against actual kernel code.

This does not compile or execute the __APPLE__ branch. It catches a wrong
sysctl spelling that a successful non-Apple ENOTSUP stub build cannot cover.
"""
from pathlib import Path
import re

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
glue = (HERE / "loc_darwin.c").read_text(encoding="utf-8")
kernel = (ROOT / "xnu/patches-11215/hakios.loc.c").read_text(encoding="utf-8")
registered = {
    "kern." + name
    for name in re.findall(r"SYSCTL_PROC\(_kern,\s*OID_AUTO,\s*(sweet_loc_\w+)\s*,", kernel)
}
expected = {"kern.sweet_loc_status", "kern.sweet_loc_packets", "kern.sweet_loc_control"}
assert registered == expected | {"kern.sweet_loc_diag"}, ("kernel ABI changed; review required", registered)
assert re.search(r"SYSCTL_PROC\(_kern, OID_AUTO, sweet_loc_diag,\s*"
                 r"CTLTYPE_STRING \| CTLFLAG_RD \| CTLFLAG_LOCKED, 0, 0, loc_diag_sysctl,", kernel)
literals = re.findall(r'"(kern\.sweet_loc_[a-z_]+)"', glue)
assert len(literals) == 3 and set(literals) == expected, ("Darwin sysctl names drifted", literals, expected)
for function, name in (("status_read", "kern.sweet_loc_status"),
                       ("snapshot_read", "kern.sweet_loc_packets"),
                       ("control_write", "kern.sweet_loc_control")):
    body = re.search(r"static int " + function + r"\([^\n]+\)\s*\{(.*?)\n\}", glue, re.S)
    assert body and body.group(1).count('"' + name + '"') == 1, (function, name)
print("loc-native sysctl static guard: 3 native mappings and read-only diagnostics registration passed")
