// Direct pipe test client using the same v2 protocol as src/pipe.ts.
// Usage: bun tools/pipe-test.ts <cmd> [key=value ...]
import { BridgeError, configurePipe, disconnect, send, setPipeForPid } from "../src/pipe.ts";
import { findGamePid } from "../src/process.ts";

const [cmd, ...pairs] = process.argv.slice(2);
if (!cmd) {
  console.error("usage: bun tools/pipe-test.ts <cmd> [key=value ...]");
  process.exit(1);
}

const params: Record<string, number | boolean | string> = {};
for (const pair of pairs) {
  const eq = pair.indexOf("=");
  if (eq === -1) { console.error(`bad pair: ${pair}`); process.exit(1); }
  const key = pair.slice(0, eq);
  const raw = pair.slice(eq + 1);
  if (raw === "true") params[key] = true;
  else if (raw === "false") params[key] = false;
  else if (raw.startsWith("[") || raw.startsWith("{")) {
    try {
      params[key] = JSON.parse(raw) as number | boolean | string;
    } catch {
      params[key] = raw;
    }
  }
  else if (raw !== "" && !Number.isNaN(Number(raw))) params[key] = Number(raw);
  else params[key] = raw;
}

const pid = await findGamePid();
if (pid === null) {
  console.error("GTA SA process not found");
  process.exit(1);
}
configurePipe({ pollState: false });
setPipeForPid(pid);

try {
  const result = await send(cmd, params, 30000);
  console.log(JSON.stringify(result, null, 2));
  disconnect();
  process.exit(0);
} catch (error) {
  if (error instanceof BridgeError) {
    console.error(JSON.stringify({ ok: false, code: error.code, message: error.message, details: error.details ?? null }));
  } else {
    console.error(error);
  }
  disconnect();
  process.exit(1);
}
