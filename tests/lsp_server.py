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
    # The first character can occupy two UTF-16 units. Never split it with the mock diagnostic.
    first_char = documents[uri][1][:1] if uri in documents else ""
    width = len(first_char.encode("utf-16-le")) // 2
    diagnostic = {"range": {"start": {"line": 0, "character": 0}, "end": {"line": 0, "character": width}},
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
if mode == "refresh":
    workspace = init["params"]["capabilities"]["workspace"]
    assert workspace["inlayHint"]["refreshSupport"] and workspace["semanticTokens"]["refreshSupport"]
    capabilities["hoverProvider"] = True
if mode in ("hints", "refresh"):
    assert "inlayHint" in init["params"]["capabilities"]["textDocument"]
    capabilities["inlayHintProvider"] = {"resolveProvider": True}
if mode.startswith("tokens-") or mode == "refresh":
    semantic = init["params"]["capabilities"]["textDocument"]["semanticTokens"]
    assert "keyword" in semantic["tokenTypes"] and semantic["formats"] == ["relative"]
    assert semantic["requests"]["range"] and semantic["requests"]["full"]
    capabilities["semanticTokensProvider"] = {
        "range": mode == "tokens-range", "full": {"delta": True},
        "legend": {"tokenTypes": ["keyword"], "tokenModifiers": []}}
if mode.startswith("save-"):
    assert init["params"]["capabilities"]["textDocument"]["synchronization"]["didSave"]
    capabilities["textDocumentSync"]["save"] = {
        "save-uri": True, "save-text": {"includeText": True}, "save-off": False
    }[mode]
if mode == "actions":
    client = init["params"]["capabilities"]["textDocument"]
    assert client["publishDiagnostics"]["dataSupport"]
    assert client["codeAction"]["resolveSupport"]["properties"] == ["edit"]
    capabilities["codeActionProvider"] = {"resolveProvider": True}
if mode == "signatures":
    help_options = init["params"]["capabilities"]["textDocument"]["signatureHelp"]
    assert help_options["contextSupport"] and help_options["signatureInformation"]["activeParameterSupport"]
    assert help_options["signatureInformation"]["parameterInformation"]["labelOffsetSupport"]
    capabilities["signatureHelpProvider"] = {"triggerCharacters": ["("], "retriggerCharacters": [","]}
if mode == "highlights":
    assert "documentHighlight" in init["params"]["capabilities"]["textDocument"]
    capabilities["documentHighlightProvider"] = True
if mode == "outline":
    assert init["params"]["capabilities"]["textDocument"]["documentSymbol"]["hierarchicalDocumentSymbolSupport"]
    capabilities["documentSymbolProvider"] = True
if mode == "folds":
    assert init["params"]["capabilities"]["textDocument"]["foldingRange"]["lineFoldingOnly"]
    capabilities["foldingRangeProvider"] = True
if mode == "resolve":
    props = init["params"]["capabilities"]["textDocument"]["completion"]["completionItem"]["resolveSupport"]
    assert set(props["properties"]) == {"detail", "documentation", "additionalTextEdits"}
    capabilities.update(completionProvider={"resolveProvider": True}, hoverProvider=True)
if mode == "workspace":
    symbol = init["params"]["capabilities"]["workspace"]["symbol"]
    assert 26 in symbol["symbolKind"]["valueSet"] and "resolveSupport" not in symbol
    capabilities["workspaceSymbolProvider"] = True
if mode == "navigation":
    client = init["params"]["capabilities"]["textDocument"]
    assert client["typeDefinition"]["linkSupport"] and client["implementation"]["linkSupport"]
    capabilities.update(typeDefinitionProvider=True, implementationProvider=True)
if mode == "range-format":
    assert "rangeFormatting" in init["params"]["capabilities"]["textDocument"]
    capabilities["documentRangeFormattingProvider"] = True
if mode in ("lens", "lens-ready"):
    assert "codeLens" in init["params"]["capabilities"]["textDocument"]
    capabilities["codeLensProvider"] = {"resolveProvider": mode == "lens"}
if mode == "prepare":
    rename = init["params"]["capabilities"]["textDocument"]["rename"]
    assert rename["prepareSupport"] and rename["prepareSupportDefaultBehavior"] == 1
    capabilities["renameProvider"] = {"prepareProvider": True}
if mode == "features":
    assert init["params"]["capabilities"]["textDocument"]["completion"]["completionItem"]["snippetSupport"]
    capabilities.update(completionProvider={"triggerCharacters": ["."]}, hoverProvider=True,
                        definitionProvider=True, referencesProvider=True, documentFormattingProvider=True,
                        renameProvider=True)
send(id=init["id"], result={"capabilities": capabilities})
assert receive()["method"] == "initialized"

documents = {}
saved = []
token_requests = 0
hint_requests = 0
highlight_requests = 0
origin = {"line": 0, "character": 0}
first = {"start": origin, "end": {"line": 0, "character": 1}}
bad = {"start": origin, "end": {"line": 0, "character": 3}}
argument = {"start": {"line": 0, "character": 4}, "end": {"line": 0, "character": 5}}
problem = {"range": bad, "severity": 1, "source": "mock", "code": "unknown",
           "data": {"symbol": 17}, "message": "bad name"}
while True:
    message = receive()
    method = message["method"]
    params = message.get("params") or {}
    file = params.get("textDocument", {})
    uri = file.get("uri")
    if method == "textDocument/didOpen":
        assert uri not in documents
        documents[uri] = (file["version"], file["text"])
        if mode == "actions":
            send(method="textDocument/publishDiagnostics", params={"uri": uri, "version": file["version"],
                 "diagnostics": [problem, {"range": argument, "message": "other"}]})
            continue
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
    if method.startswith("textDocument/semanticTokens/"):
        token_requests += 1
        version, text = documents[uri]
        if mode == "tokens-range":
            assert method.endswith("/range")
            start, end = params["range"]["start"], params["range"]["end"]
            assert start["character"] == 0 and end["character"] == len(text.split("\n")[end["line"]])
            line = 0 if token_requests == 1 else 800
            assert start["line"] <= line <= end["line"] and end["line"] - start["line"] < 500
        else:
            assert method.endswith("/full") and "range" not in params and len(text) <= 7001
            line = 0
        send(id=message["id"], result={"data": [line, 0, 3, 0, 0]})
        status = f"{token_requests}/{hint_requests}" if mode == "refresh" else f"tokens {token_requests}"
        publish(uri, version, status)
    if method == "textDocument/inlayHint":
        hint_requests += 1
        version, text = documents[uri]
        assert params["range"] == {"start": origin, "end": {"line": 0, "character": len(text)}}
        hints = [{"position": {"line": 0, "character": 5},
                  "label": [{"value": "arg"}, {"value": ":"}], "paddingRight": True}]
        if text.endswith(";") or (mode == "refresh" and hint_requests > 1):
            hints = []
        send(id=message["id"], result=hints)
        status = f"{token_requests}/{hint_requests}" if mode == "refresh" else "hints " + text
        publish(uri, version, status)
    if method == "textDocument/didSave":
        assert mode in ("save-uri", "save-text")
        assert file == {"uri": uri}
        version, text = documents[uri]
        if mode == "save-text":
            assert params["text"] == text
        else:
            assert "text" not in params
        saved.append(text)
        publish(uri, version, "saved " + "|".join(saved))
    if method == "textDocument/didClose":
        version, _ = documents.pop(uri)
        publish(uri, version, "closed")
    if method == "textDocument/completion":
        text = documents[uri][1]
        context = params["context"]
        if mode == "resolve":
            candidates = [{"label": "print", "data": [1]}, {"label": "prompt", "data": {"key": 2}}]
            send(id=message["id"], result=candidates)
        elif text == "obj.":
            assert context == {"triggerKind": 2, "triggerCharacter": "."}
            assert params["position"] == {"line": 0, "character": 4}
            invalid = {"label": "bad", "textEdit": {"range": first, "newText": "wrong"}}
            send(id=message["id"], result=[invalid, {"label": "field", "kind": 5}])
        else:
            assert context["triggerKind"] == 1 and text == "header\npr"
            item = {"label": "print", "insertText": "print($1)", "insertTextFormat": 2, "kind": 3,
                    "additionalTextEdits": [{"range": {"start": origin, "end": origin}, "newText": "import\n"}]}
            send(id=message["id"], result={"isIncomplete": True, "items": [item]})
    if method == "textDocument/hover":
        if mode == "resolve":
            send(id=pending[0], result=item)
        if mode == "refresh":
            family = "inlayHint" if params["position"]["character"] == 1 else "semanticTokens"
            send(id=family, method=f"workspace/{family}/refresh")
            assert receive() == {"jsonrpc": "2.0", "id": family, "result": None}
            send(id=message["id"], result={"contents": family})
            continue
        if documents[uri][1] == "cancel" and params["position"] == origin:
            pending = message["id"], uri
            publish(uri, documents[uri][0], "pending")
            continue
        if params["position"] == origin:
            time.sleep(0.08)
        send(id=message["id"], result={"contents": {"kind": "plaintext", "value": documents[uri][1]}})
    if method == "$/cancelRequest":
        request_id, name = pending
        assert params["id"] == request_id
        send(id=request_id, result={"contents": "too late"})
        publish(name, documents[name][0], "cancelled")
    if method == "textDocument/codeAction":
        version, text = documents[uri]
        assert params["context"]["diagnostics"] == [problem]
        assert params["range"] in (bad, {"start": bad["end"], "end": bad["end"]})
        local = [{"range": bad, "newText": "good"}, {"range": argument, "newText": "y"}]
        change = {"textDocument": {"uri": uri, "version": version}, "edits": local}
        fix = {"title": "Replace", "kind": "quickfix", "isPreferred": True,
               "edit": {"documentChanges": [change]}}
        if "only" in params["context"]:
            assert params["context"]["only"] == ["quickfix"]
            send(id=message["id"], result=[fix, {"title": "Lazy", "kind": "quickfix.import",
                 "data": {"uri": uri, "id": 7}}, {"title": "Other", "kind": "refactor"}])
        else:
            changes = {"changes": {uri: local}}
            stale = {"textDocument": {"uri": uri, "version": version - 1}, "edits": local}
            outside = {"range": {"start": origin, "end": {"line": 4, "character": 0}}, "newText": ""}
            send(id=message["id"], result=[
                {"title": "Disabled", "disabled": {"reason": "Unavailable"}, "edit": changes},
                {"title": "Legacy", "command": "mock.run", "arguments": [1]},
                {"title": "Command", "command": {"title": "Run", "command": "mock.run"}, "edit": changes},
                {"title": "Multi", "edit": {"changes": {uri: local, "file:///b.cpp": local}}},
                {"title": "File", "edit": {"documentChanges": [change, {"kind": "delete", "uri": uri}]}},
                {"title": "Stale", "edit": {"documentChanges": [stale]}},
                {"title": "Bounds", "edit": {"changes": {uri: [local[0], outside]}}}])
    if method == "codeAction/resolve":
        assert params["data"]["id"] == 7 and params["title"] == "Lazy"
        params["edit"] = {"changes": {params["data"]["uri"]: [{"range": bad, "newText": "resolved"}]}}
        send(id=message["id"], result=params)
    if method == "textDocument/signatureHelp":
        context = params["context"]
        kind = context["triggerKind"]
        assert uri in documents and params["position"]["line"] == 0
        if kind == 2:
            assert context["triggerCharacter"] == ("," if context["isRetrigger"] else "(")
            signature = {"label": "f(\U0001F642, n)", "activeParameter": 1,
                         "documentation": {"kind": "markdown", "value": "**call**"},
                         "parameters": [{"label": [2, 4]}, {"label": "n", "documentation": "count"}]}
            send(id=message["id"], result={"signatures": [{"label": "f()"}, signature],
                                            "activeSignature": 1, "activeParameter": 0})
        elif kind == 3:
            assert context == {"triggerKind": 3, "isRetrigger": True}
            send(id=message["id"], result=None)
        else:
            assert context == {"triggerKind": 1, "isRetrigger": False}
            send(id=message["id"], result={"signatures": [{"label": "f(a)", "parameters": [{"label": "a"}]}],
                                            "activeSignature": 99, "activeParameter": 42})
    if method == "textDocument/documentHighlight":
        highlight_requests += 1
        at = params["position"]
        version, text = documents[uri]
        if at["character"] == 1:
            pending = message["id"], uri
            publish(uri, version, "pending")
            continue
        results = [{"range": first, "kind": 3},
                   {"range": {"start": {"line": 0, "character": 3}, "end": {"line": 1, "character": 1}}, "kind": 2},
                   {"range": {"start": {"line": 1, "character": 2}, "end": {"line": 1, "character": 3}}}]
        send(id=message["id"], result=results if at["character"] else None)
        publish(uri, version, f"highlights {highlight_requests} at {at['character']}")
    if method == "textDocument/documentSymbol":
        child = {"name": "f", "kind": 6, "range": first, "selectionRange": first}
        if documents[uri][1].startswith("flat"):
            send(id=message["id"], result=[{"name": "C", "kind": 999, "containerName": "scope",
                                            "location": {"uri": uri, "range": first}}])
        else:
            send(id=message["id"], result=[{"name": "C", "kind": 5, "detail": "type",
                 "range": {"start": origin, "end": {"line": 1, "character": 1}},
                 "selectionRange": first, "children": [child]}])
    if method == "textDocument/foldingRange":
        regions = [{"startLine": 1, "endLine": 2}, {"startLine": 0, "endLine": 3},
                   {"startLine": 1, "endLine": 2}, {"startLine": 4, "endLine": 8},
                   {"startLine": 5, "endLine": 5}]
        send(id=message["id"], result=None if documents[uri][1].startswith("clear") else regions)
    if method == "completionItem/resolve":
        assert params == candidates.pop(0)
        item = dict(params, detail="function", documentation={"kind": "markdown", "value": "**docs**"},
                    insertText="unexpected",
                    additionalTextEdits=[{"range": {"start": origin, "end": origin}, "newText": "import\n"}])
        if params["label"] == "print":
            send(id=message["id"], result=item)
        else:
            pending = message["id"], "file:///test.cpp"
            publish(pending[1], documents[pending[1]][0], "pending")
    if method == "workspace/symbol":
        assert not documents and params["query"] in ("Foo", "")
        matches = [{"name": "Foo", "kind": 5, "containerName": "Lib",
                    "location": {"uri": "file:///type.h", "range": bad}},
                   {"name": "missing", "kind": 1, "location": {"uri": "file:///skip.h"}},
                   {"name": "Foo", "kind": 999, "location": {"uri": "file:///impl.cpp", "range": first}}]
        send(id=message["id"], result=matches if params["query"] else None)
    if method == "textDocument/typeDefinition":
        assert params["position"] == first["end"]
        send(id=message["id"], result={"uri": "file:///type.h", "range": bad})
    if method == "textDocument/implementation":
        links = [{"targetUri": "file:///" + name, "targetRange": bad, "targetSelectionRange": first}
                 for name in ("foo.cpp", "bar.cpp")]
        send(id=message["id"], result=None if params["position"] == origin else links)
    if method == "textDocument/rangeFormatting":
        assert params["options"] == {"tabSize": 2, "insertSpaces": False}
        assert params["range"]["start"] == {"line": 0, "character": 2}
        end = params["range"]["end"]["character"]
        assert end in (6, 7)
        def span(left, right):
            return {"start": {"line": 0, "character": left}, "end": {"line": 0, "character": right}}
        send(id=message["id"], result=[{"range": span(2, 4), "newText": "\t"},
                                        {"range": span(5, 6) if end == 7 else first, "newText": ""}])
    if method == "textDocument/codeLens":
        lens = {"range": argument, "data": {"token": 42}}
        ready = {"range": bad, "command": {"title": "Run", "command": "test.run"}}
        changed = {"range": first, "data": "changed"}
        send(id=message["id"], result=[ready, lens, changed, {"range": {"start": origin, "end": {"line": 1, "character": 0}}},
                                        {"range": {"start": origin, "end": {"line": 0, "character": 99}}}])
    if method == "codeLens/resolve":
        assert params in (lens, changed)
        target = argument if params == lens else bad
        send(id=message["id"], result={"range": target, "command": {
            "title": "2 references", "command": "refs", "arguments": [42, {"line": 0}]}})
    if method == "textDocument/prepareRename":
        assert mode == "prepare" and params["position"]["line"] == 0
        choices = [bad, {"range": bad, "placeholder": "new_name"}, {"defaultBehavior": True},
                   None, {"start": origin, "end": {"line": 1, "character": 0}}]
        send(id=message["id"], result=choices[params["position"]["character"]])
    if method == "textDocument/definition":
        send(id=message["id"], result=[{"targetUri": "file:///header.h", "targetRange": first,
                                        "targetSelectionRange": {"start": origin, "end": origin}}])
    if method == "textDocument/references":
        locations = [{"uri": uri, "range": first}]
        if params["context"]["includeDeclaration"]:
            locations.append({"uri": "file:///header.h", "range": first})
        send(id=message["id"], result=locations)
    if method == "textDocument/formatting":
        assert params["options"] == {"tabSize": 2, "insertSpaces": False}
        text = documents[uri][1]
        if text == "late":
            time.sleep(0.08)
        at = {"line": 0, "character": 90 if text == "outside" else 2}
        send(id=message["id"], result=[{"range": first, "newText": "\t"},
                                        {"range": {"start": at, "end": at}, "newText": " "}])
    if method == "textDocument/rename":
        assert params["position"] == origin
        edits = [{"range": first, "newText": params["newName"]}]
        if params["newName"] == "simple":
            send(id=message["id"], result={"changes": {uri: edits}})
        else:
            changes = [{"textDocument": {"uri": uri, "version": documents[uri][0]}, "edits": edits},
                       {"textDocument": {"uri": "file:///header.h", "version": None}, "edits": edits}]
            if params["newName"] == "resource":
                changes.append({"kind": "delete", "uri": uri})
            send(id=message["id"], result={"documentChanges": changes})
    if method == "shutdown":
        send(id=message["id"], result=None)
        assert receive()["method"] == "exit"
        break
