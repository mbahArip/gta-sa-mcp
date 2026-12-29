// Smoke test the MCP stdio server end-to-end against a live game.
// Usage: bun run tools/mcp-smoke.ts run_tests smoke.json
import { Client } from "@modelcontextprotocol/sdk/client/index.js";
import { StdioClientTransport } from "@modelcontextprotocol/sdk/client/stdio.js";

const [toolName, ...args] = process.argv.slice(2);
if (!toolName) {
  console.error("usage: bun run tools/mcp-smoke.ts <tool> [scenario-file]");
  process.exit(1);
}

const gamePath = process.env["GTASA_PATH"] ?? "D:/Games/gta sa/GTA San Andreas";
const env: Record<string, string> = {};
for (const [key, value] of Object.entries(process.env)) {
  if (typeof value === "string") env[key] = value;
}
env["GTASA_PATH"] = gamePath;

const transport = new StdioClientTransport({
  command: "bun",
  args: ["run", new URL("../src/index.ts", import.meta.url).pathname.replace(/^\/([A-Za-z]:)/, "$1")],
  env,
});
const client = new Client({ name: "gta-sa-mcp-smoke", version: "1.0.0" });
try {
  await client.connect(transport);

  const toolArgs: Record<string, unknown> = {};
  if (toolName === "run_tests") {
    if (args[0]) toolArgs["file"] = args[0];
    toolArgs["stopOnFailure"] = true;
  }
  const result = await client.callTool({ name: toolName, arguments: toolArgs });
  console.log(JSON.stringify(result, null, 2));
} finally {
  await client.close();
}
