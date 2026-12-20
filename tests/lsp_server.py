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


def offset(text, position):
    lines = text.split("\n")
    return sum(len(line.encode("utf-16-le")) + 2 for line in lines[:position["line"]]) + position["character"] * 2


def publish(uri, version, text):
    diagnostic = {"range": {"start": {"line": 0, "character": 0}, "end": {"line": 0, "character": 1}},
                  "severity": 2, "message": text}
    send(method="textDocument/publishDiagnostics", params={
        "uri": uri, "version": version, "diagnostics": [diagnostic] if text else []})


mode = sys.argv[1]
init = receive()
assert init["method"] == "initialize"
if mode == "stall":
    time.sleep(30)
if mode == "disconnect":
    sys.exit(0)
sync = 1 if mode == "full" else 2
capabilities = {"positionEncoding": "utf-8" if mode == "encoding" else "utf-16",
                "textDocumentSync": sync if sync == 1 else {"openClose": True, "change": sync}}
send(id=init["id"], result={"capabilities": capabilities})
assert receive()["method"] == "initialized"

documents = {}
while True:
    message = receive()
    method = message["method"]
    params = message.get("params") or {}
    file = params.get("textDocument", {})
    uri = file.get("uri")
    if method == "textDocument/didOpen":
        assert uri not in documents
        documents[uri] = (file["version"], file["text"])
        publish(uri, file["version"], file["text"])
    if method == "textDocument/didChange":
        version, text = documents[uri]
        assert file["version"] > version
        for change in params["contentChanges"]:
            if sync == 1:
                assert "range" not in change
                text = change["text"]
            else:
                data = text.encode("utf-16-le")
                start = offset(text, change["range"]["start"])
                end = offset(text, change["range"]["end"])
                text = (data[:start] + change["text"].encode("utf-16-le") + data[end:]).decode("utf-16-le")
        documents[uri] = (file["version"], text)
        publish(uri, file["version"], text)
        publish(uri, version, "stale")
    if method == "textDocument/didClose":
        version, _ = documents.pop(uri)
        publish(uri, version, "closed")
    if method == "shutdown":
        send(id=message["id"], result=None)
        assert receive()["method"] == "exit"
        break
