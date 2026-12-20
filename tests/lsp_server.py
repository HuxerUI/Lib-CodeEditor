"""Small deterministic stdio server for CodeEditor LSP integration tests."""

import json
import sys
import time


def send(**message):
    data = json.dumps({"jsonrpc": "2.0", **message}, ensure_ascii=False).encode()
    sys.stdout.buffer.write(f"Content-Length: {len(data)}\r\n\r\n".encode() + data)
    sys.stdout.buffer.flush()


def receive():
    stream = sys.stdin.buffer
    length = int(stream.readline().split(b":")[1])
    assert stream.readline() == b"\r\n"
    return json.loads(stream.read(length))


mode = sys.argv[1]
init = receive()
assert init["method"] == "initialize"
if mode == "stall":
    time.sleep(30)
if mode == "disconnect":
    sys.exit(0)
capabilities = {"positionEncoding": "utf-8" if mode == "encoding" else "utf-16"}
send(id=init["id"], result={"capabilities": capabilities})
assert receive()["method"] == "initialized"

while True:
    message = receive()
    method = message["method"]
    if method == "shutdown":
        send(id=message["id"], result=None)
        assert receive()["method"] == "exit"
        break
