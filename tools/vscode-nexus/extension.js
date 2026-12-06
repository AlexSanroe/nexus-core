const vscode = require("vscode");
const { spawn } = require("child_process");
exports.activate = function(context) {
  const out = vscode.window.createOutputChannel("NEXUS LSP");
  out.appendLine("NEXUS v25.0.0 Language Extension active (run `nexus lsp` via LSP client).");
  context.subscriptions.push(out);
};
exports.deactivate = function() {};