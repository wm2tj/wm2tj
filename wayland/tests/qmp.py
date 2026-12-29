#!/usr/bin/python3
"""QEMU の QMP ソケットに命令を送る (tests/vm.sh 用)。

  qmp.py SOCKET shot FILE.png      画面を撮る
  qmp.py SOCKET move X Y W H       ポインタを画面 W x H の (X, Y) へ
  qmp.py SOCKET click [left|right|middle]
  qmp.py SOCKET down|up [BUTTON]
  qmp.py SOCKET key QCODE...       押して離す (例: a b ret esc)
  qmp.py SOCKET quit
"""
import json
import socket
import sys
import time


def main():
    path, cmd, args = sys.argv[1], sys.argv[2], sys.argv[3:]
    s = socket.socket(socket.AF_UNIX)
    s.connect(path)
    f = s.makefile("rw")

    def call(execute, **arguments):
        msg = {"execute": execute}
        if arguments:
            msg["arguments"] = arguments
        f.write(json.dumps(msg) + "\n")
        f.flush()
        while True:
            reply = json.loads(f.readline())
            if "return" in reply or "error" in reply:
                if "error" in reply:
                    sys.exit("qmp: %s" % reply["error"])
                return reply["return"]

    json.loads(f.readline())            # greeting
    call("qmp_capabilities")

    def send(*events):
        call("input-send-event", events=list(events))

    def button(name, down):
        send({"type": "btn", "data": {"button": name, "down": down}})

    if cmd == "shot":
        call("screendump", filename=args[0], format="png")
    elif cmd == "move":
        x, y, w, h = map(int, args)
        send({"type": "abs", "data": {"axis": "x", "value": x * 32767 // (w - 1)}},
             {"type": "abs", "data": {"axis": "y", "value": y * 32767 // (h - 1)}})
    elif cmd in ("click", "down", "up"):
        name = args[0] if args else "left"
        if cmd != "up":
            button(name, True)
            time.sleep(0.05)
        if cmd != "down":
            button(name, False)
    elif cmd == "key":
        for code in args:
            key = {"type": "qcode", "data": code}
            send({"type": "key", "data": {"key": key, "down": True}})
            time.sleep(0.03)
            send({"type": "key", "data": {"key": key, "down": False}})
            time.sleep(0.03)
    elif cmd == "quit":
        call("quit")
    else:
        sys.exit("qmp: unknown command " + cmd)


main()
