const vscode = require("vscode");
const { spawn } = require("child_process");

class RunexLspClient {
  constructor(binPath) {
    this.proc = spawn(binPath, [], { stdio: ["pipe", "pipe", "pipe"] });
    this.nextId = 1;
    this.pending = new Map();
    this.buf = Buffer.alloc(0);
    this.diags = vscode.languages.createDiagnosticCollection("runex");
    this.proc.stdout.on("data", (chunk) => this.onData(chunk));
  }
  send(obj) {
    const body = Buffer.from(JSON.stringify(obj), "utf8");
    this.proc.stdin.write(`Content-Length: ${body.length}\r\n\r\n`);
    this.proc.stdin.write(body);
  }
  request(method, params) {
    const id = this.nextId++;
    return new Promise((resolve) => {
      this.pending.set(id, resolve);
      this.send({ jsonrpc: "2.0", id, method, params });
    });
  }
  notify(method, params) { this.send({ jsonrpc: "2.0", method, params }); }
  onData(chunk) {
    this.buf = Buffer.concat([this.buf, chunk]);
    while (true) {
      const idx = this.buf.indexOf("\r\n\r\n");
      if (idx === -1) return;
      const head = this.buf.slice(0, idx).toString("utf8");
      const m = /Content-Length:\s*(\d+)/i.exec(head);
      if (!m) return;
      const len = parseInt(m[1], 10);
      if (this.buf.length < idx + 4 + len) return;
      const payload = this.buf.slice(idx + 4, idx + 4 + len).toString("utf8");
      this.buf = this.buf.slice(idx + 4 + len);
      try { this.dispatch(JSON.parse(payload)); } catch (_) {}
    }
  }
  dispatch(msg) {
    if (msg.id !== undefined && this.pending.has(msg.id)) {
      const res = this.pending.get(msg.id);
      this.pending.delete(msg.id);
      res(msg.result);
    } else if (msg.method === "textDocument/publishDiagnostics" && msg.params) {
      const uri = vscode.Uri.parse(msg.params.uri);
      const list = (msg.params.diagnostics || []).map((d) => new vscode.Diagnostic(
        new vscode.Range(d.range.start.line, d.range.start.character, d.range.end.line, d.range.end.character),
        d.message,
        vscode.DiagnosticSeverity.Error
      ));
      this.diags.set(uri, list);
    }
  }
  dispose() {
    this.diags.dispose();
    try { this.notify("exit", {}); this.proc.kill(); } catch (_) {}
  }
}

async function activate(context) {
  const bin = vscode.workspace.getConfiguration("runex").get("lspPath") || "runex-lsp";
  const client = new RunexLspClient(bin);
  await client.request("initialize", { processId: process.pid, rootUri: null, capabilities: {} });
  client.notify("initialized", {});

  const syncDoc = (doc) => {
    if (doc.languageId === "runex") {
      client.notify("textDocument/didOpen", { textDocument: { uri: doc.uri.toString(), languageId: "runex", version: doc.version, text: doc.getText() } });
    }
  };
  vscode.workspace.textDocuments.forEach(syncDoc);
  context.subscriptions.push(
    client,
    vscode.workspace.onDidOpenTextDocument(syncDoc),
    vscode.workspace.onDidChangeTextDocument((e) => {
      if (e.document.languageId === "runex") {
        client.notify("textDocument/didChange", { textDocument: { uri: e.document.uri.toString(), version: e.document.version }, contentChanges: [{ text: e.document.getText() }] });
      }
    }),
    vscode.languages.registerHoverProvider("runex", {
      async provideHover(doc, pos) {
        const r = await client.request("textDocument/hover", { textDocument: { uri: doc.uri.toString() }, position: { line: pos.line, character: pos.character } });
        return r && r.contents ? new vscode.Hover(new vscode.MarkdownString(r.contents.value)) : null;
      }
    }),
    vscode.languages.registerCompletionItemProvider("runex", {
      async provideCompletionItems(doc, pos) {
        const list = await client.request("textDocument/completion", { textDocument: { uri: doc.uri.toString() }, position: { line: pos.line, character: pos.character } });
        return (list || []).map((it) => { const ci = new vscode.CompletionItem(it.label); ci.detail = it.detail; return ci; });
      }
    }, ".", ">"),
    vscode.languages.registerDefinitionProvider("runex", {
      async provideDefinition(doc, pos) {
        const r = await client.request("textDocument/definition", { textDocument: { uri: doc.uri.toString() }, position: { line: pos.line, character: pos.character } });
        return r ? new vscode.Location(vscode.Uri.parse(r.uri), new vscode.Position(r.range.start.line, r.range.start.character)) : null;
      }
    }),
    vscode.languages.registerDocumentFormattingEditProvider("runex", {
      async provideDocumentFormattingEdits(doc) {
        const edits = await client.request("textDocument/formatting", { textDocument: { uri: doc.uri.toString() } });
        return (edits || []).map((e) => vscode.TextEdit.replace(new vscode.Range(e.range.start.line, e.range.start.character, e.range.end.line, e.range.end.character), e.newText));
      }
    })
  );
}

module.exports = { activate, deactivate() {} };