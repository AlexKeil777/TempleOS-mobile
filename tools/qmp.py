"""qmp.py - ask a running QEMU something over QMP.   python qmp.py PORT "info registers" """
import json
import socket
import sys

s = socket.create_connection(("127.0.0.1", int(sys.argv[1])), timeout=10)
f = s.makefile("rw")
f.readline()


def cmd(name, **args):
    f.write(json.dumps({"execute": name, "arguments": args}) + "\n")
    f.flush()
    while True:
        r = json.loads(f.readline())
        if "return" in r or "error" in r:
            return r


cmd("qmp_capabilities")
for c in sys.argv[2:]:
    r = cmd("human-monitor-command", **{"command-line": c})
    print(r.get("return", r))
