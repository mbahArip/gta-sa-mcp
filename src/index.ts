import { McpServer } from "@modelcontextprotocol/sdk/server/mcp.js";
import { StdioServerTransport } from "@modelcontextprotocol/sdk/server/stdio.js";
import { loadConfig } from "./config.ts";
import { findGamePid, deleteSentinel } from "./process.ts";
import { configurePipe, disconnect, setPipeForPid } from "./pipe.ts";
import { killSpawnedGames, killSpawnedGamesSync, reapOrphanedGame, startIdleKill, stopIdleKill } from "./idle-kill.ts";
import { registerGameTools } from "./tools/game.ts";
import { registerPlayerTools } from "./tools/player.ts";
import { registerVehicleTools } from "./tools/vehicle.ts";
import { registerPedTools } from "./tools/ped.ts";
import { registerWorldTools } from "./tools/world.ts";
import { registerCameraTools } from "./tools/camera.ts";
import { registerAudioTools } from "./tools/audio.ts";
import { registerScriptTools } from "./tools/script.ts";
import { registerMemoryTools } from "./tools/memory.ts";
import { registerPluginTools } from "./tools/plugin.ts";
import { registerHelperTools } from "./tools/helper.ts";
import { registerTestingTools } from "./tools/testing.ts";
import { registerSessionTools } from "./tools/session.ts";

const cfg = await loadConfig();

configurePipe({
  resolvePid: async () => {
    const pid = await findGamePid(cfg);
    if (pid !== null) setPipeForPid(pid);
    return pid;
  },
});
const initialPid = await findGamePid(cfg);
if (initialPid !== null) setPipeForPid(initialPid);
await reapOrphanedGame(cfg);

const server = new McpServer({
  name: "gta-sa-mcp",
  version: "1.0.0",
});

registerGameTools(server, cfg);
registerPlayerTools(server);
registerVehicleTools(server);
registerPedTools(server);
registerWorldTools(server);
registerCameraTools(server);
registerAudioTools(server);
registerScriptTools(server);
registerMemoryTools(server);
registerPluginTools(server);
registerHelperTools(server);
registerTestingTools(server, cfg);
registerSessionTools(server, cfg);

let isShuttingDown = false;

async function shutdown(): Promise<void> {
  if (isShuttingDown) return;
  isShuttingDown = true;
  stopIdleKill();
  const killed = await killSpawnedGames(cfg);
  if (killed.length > 0) console.error(`[gta-sa-mcp] closed spawned game pid ${killed.join(", ")}`);
  disconnect();
  deleteSentinel(cfg);
}

function cleanupOnExit(): void {
  stopIdleKill();
  const killed = killSpawnedGamesSync(cfg);
  if (killed.length > 0) console.error(`[gta-sa-mcp] closed spawned game pid ${killed.join(", ")}`);
  disconnect();
  deleteSentinel(cfg);
}

function handleSignal(): void {
  void shutdown()
    .catch((error: unknown) => {
      console.error(`[gta-sa-mcp] shutdown failed: ${error instanceof Error ? error.message : String(error)}`);
    })
    .finally(() => process.exit(0));
}

process.on("exit", cleanupOnExit);
process.on("SIGINT", handleSignal);
process.on("SIGTERM", handleSignal);

const transport = new StdioServerTransport();
await server.connect(transport);
startIdleKill(cfg);
