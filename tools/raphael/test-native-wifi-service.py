"""Replay the Wi-Fi publication patches and exercise the real property-setting code."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
patches = root / "xnu/patches-11215"
rel = "iokit/Kernel/arm/SweetNetwork.cpp"
with tempfile.TemporaryDirectory() as tmp:
    def run(*args, **kwargs):
        subprocess.run(args, cwd=tmp, check=True, **kwargs)

    run("git", "init", "-q")
    for name in ("0110-sweet-configd-network-interface.patch",
                 "0110b-sweet-network-io80211-controller.patch",
                 "0297-raphael-native-wifi-service.patch"):
        run("git", "apply", "--include=" + rel, str(patches / name))
    cpp = (Path(tmp) / rel).read_text()
    props = cpp[cpp.index('intf->setProperty("IOInterfaceType"'):cpp.index("bool intf_ok =")]
    harness = r'''
#include <cassert>
#include <cstring>
#include <map>
#include <string>
constexpr bool kOSBooleanTrue = true, kOSBooleanFalse = false;
static bool raphael;
static bool sweet_board_raphael() { return raphael; }
struct Interface {
    std::map<std::string, bool> flags;
    bool manual = false;
    void setProperty(const char *k, bool v) { flags[k] = v; }
    void setProperty(const char *, const char *) {}
    void setProperty(const char *, unsigned long long, int) {}
};
static void sweet_net_set_overrides(Interface *p, const char *, const char *, const char *,
                                    const char *, const char *) { p->manual = true; }
static void check(bool board, const char *bsd_name, const char *prefix, unsigned unit, bool expected) {
    raphael = board;
    Interface iface, *intf = &iface;
    const char *ip = nullptr, *mask = nullptr, *router = nullptr, *dns1 = nullptr, *dns2 = nullptr;
''' + props + r'''
    assert(iface.flags.at("IOBuiltin"));
    assert(iface.flags.at("IOPrimaryInterface") == expected);
    assert(iface.flags.count("HiddenConfiguration") == (expected ? 0u : 1u));
    if (!expected) assert(iface.flags.at("HiddenConfiguration"));
    assert(iface.manual == !expected);
}
int main() {
    check(true, "en0", "en", 0, true);
    check(true, "ue0", "ue", 0, false);
    check(true, "en1", "en", 1, false);
    check(false, "en0", "en", 0, false);
}
'''
    run("c++", "-std=c++17", "-Wall", "-Wextra", "-Werror", "-x", "c++", "-o", "wifi-test", "-",
        input=harness, text=True)
    run(str(Path(tmp) / "wifi-test"))
print("PASS: patch replay; Raphael en0 primary and visible; USB, en1 and other boards unchanged")
