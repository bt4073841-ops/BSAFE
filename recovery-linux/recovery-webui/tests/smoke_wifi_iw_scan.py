"""Parse iwl scan dump for SSID fallback (no hardware required)."""
import importlib.util
import pathlib
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("server", ROOT / "server.py")
server = importlib.util.module_from_spec(spec)
assert spec.loader
spec.loader.exec_module(server)

SAMPLE = """
BSS 00:11:22:33:44:55(on wlan0)
\tsignal: -58.00 dBm
\tcapability: ESS Privacy ShortSlotTime (0x0411)
\tRSN:\t * Version: 1
\t\t * Authentication suites: 802.1x
\tSSID: Yirara Staff
BSS aa:bb:cc:dd:ee:ff(on wlan0)
\tsignal: -72.00 dBm
\tcapability: ESS Privacy ShortSlotTime (0x0411)
\tRSN:\t * Version: 1
\t\t * Authentication suites: PSK
\tSSID: HomeNet
BSS 11:22:33:44:55:66(on wlan0)
\tsignal: -48.00 dBm
\tcapability: ESS Privacy ShortSlotTime (0x0411)
\tRSN:\t * Version: 1
\t\t * Authentication suites: 802.1x
\tSSID: Yirara Staff
"""


def test_iw_scan_parser_dedupes_and_sorts_signal():
    orig = server.run_system_argv

    def fake(argv, timeout=120):
        if argv[:3] == ["iw", "dev", "wlan0"] and "scan" in argv:
            if argv[-1] in ("trigger", "dump") or argv[-1] == "scan":
                return 0, SAMPLE, ""
        return 127, "", "skip"

    orig_which = server.shutil.which
    server.run_system_argv = fake  # type: ignore[method-assign]
    server.shutil.which = lambda cmd: "/usr/sbin/iw" if cmd == "iw" else orig_which(cmd)  # type: ignore[method-assign]
    server.time.sleep = lambda _sec: None  # type: ignore[method-assign]
    try:
        nets = server._wifi_networks_from_iw_scan("wlan0")
    finally:
        server.run_system_argv = orig  # type: ignore[method-assign]
        server.shutil.which = orig_which  # type: ignore[method-assign]

    ssids = {n["ssid"] for n in nets}
    assert ssids == {"Yirara Staff", "HomeNet"}
    staff = next(n for n in nets if n["ssid"] == "Yirara Staff")
    assert staff["signal"] == "****"
    assert staff["security"] == "8021x"
    home = next(n for n in nets if n["ssid"] == "HomeNet")
    assert home["security"] == "psk"


if __name__ == "__main__":
    test_iw_scan_parser_dedupes_and_sorts_signal()
    print("ok")
