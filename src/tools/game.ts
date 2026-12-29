import { z } from "zod";
import type { McpServer } from "@modelcontextprotocol/sdk/server/mcp.js";
import { existsSync, readFileSync, readdirSync, rmSync, statSync } from "node:fs";
import { join } from "node:path";
import * as proc from "../process.ts";
import { BridgeError, isConnected, ensureConnected, disconnect, send, getCachedGameState, setPipeForPid, touchActivity } from "../pipe.ts";
import type { Config } from "../config.ts";

function errorText(error: unknown): string {
  if (error instanceof BridgeError) {
    return JSON.stringify({ ok: false, code: error.code, message: error.message, details: error.details ?? null }, null, 2);
  }
  return error instanceof Error ? error.message : String(error);
}

function failureResult(error: unknown) {
  const payload = error instanceof BridgeError
    ? { ok: false, code: error.code, message: error.message, details: error.details ?? null }
    : { ok: false, code: "INTERNAL", message: error instanceof Error ? error.message : String(error) };
  return { isError: true as const, content: [{ type: "text" as const, text: JSON.stringify(payload, null, 2) }] };
}

export async function captureFrame(cfg: Config): Promise<{
  content: Array<{ type: "text"; text: string } | { type: "image"; data: string; mimeType: string }>;
}> {
  const tempDir = process.env["TEMP"] ?? "C:\\Windows\\Temp";
  const outPath = join(tempDir, `gta-sa-mcp-shot-${Date.now()}.png`);
  try {
    const data = await send<{ path?: string; width?: number; height?: number }>("screenshot", { path: outPath }, 25000);
    const filePath = data.path ?? outPath;
    if (!existsSync(filePath)) {
      return { content: [{ type: "text", text: `Screenshot capture returned no file at ${filePath}` }] };
    }
    const base64 = readFileSync(filePath).toString("base64");
    try {
      const shots = readdirSync(tempDir)
        .filter((name) => name.startsWith("gta-sa-mcp-shot-") && name.endsWith(".png"))
        .map((name) => ({ path: join(tempDir, name), mtimeMs: statSync(join(tempDir, name)).mtimeMs }))
        .sort((a, b) => b.mtimeMs - a.mtimeMs);
      for (const shot of shots.slice(10)) rmSync(shot.path);
    } catch (error) {
      console.error("screenshot prune failed:", error);
    }
    return {
      content: [
        { type: "image", data: base64, mimeType: "image/png" },
        { type: "text", text: JSON.stringify({ path: filePath, width: data.width, height: data.height }, null, 2) },
      ],
    };
  } catch (error) {
    return { content: [{ type: "text", text: `Screenshot failed: ${errorText(error)}` }] };
  }
}

export function registerGameTools(server: McpServer, cfg: Config) {
  server.tool(
    "game_launch",
    "Launch GTA SA with debug bridge active. Creates mcp_debug.lock, spawns gta_sa.exe, waits for pipe connection. Launches headless (hidden window, muted, input-isolated, no focus steal) by default; pass headless=false for a normal windowed launch.",
    {
      headless: z.boolean().optional().describe("Run hidden + muted + input-isolated with no focus steal (default true)"),
    },
    async ({ headless }) => {
      touchActivity();
      const existingPid = await proc.findGamePid(cfg);
      if (existingPid !== null) {
        setPipeForPid(existingPid);
        const cached = getCachedGameState(5000);
        if (cached) {
          return { content: [{ type: "text", text: JSON.stringify({ running: true, pid: existingPid, bridgeConnected: true, state: cached }, null, 2) }] };
        }
        try {
          await ensureConnected(cfg.pipeTimeout);
          return { content: [{ type: "text", text: `GTA SA is already running (pid ${existingPid}) and bridge connected.` }] };
        } catch (error) {
          return { content: [{ type: "text", text: `GTA SA is already running but bridge not connected: ${errorText(error)}` }] };
        }
      }
      const isHeadless = headless ?? cfg.headless;
      try {
        const pid = await proc.launchGame(cfg, isHeadless);
        setPipeForPid(pid);
      } catch (error) {
        return { content: [{ type: "text", text: errorText(error) }] };
      }
      try {
        await ensureConnected(cfg.pipeTimeout);
        return { content: [{ type: "text", text: `GTA SA launched${isHeadless ? " (headless)" : ""} and bridge connected.` }] };
      } catch (error) {
        return { content: [{ type: "text", text: `GTA SA launched but bridge not yet connected: ${errorText(error)}` }] };
      }
    }
  );

  server.tool(
    "game_status",
    "Check if GTA SA is running, whether the debug bridge is connected, and the current scene (from the 100ms state cache).",
    {},
    async () => {
      touchActivity();
      const pid = await proc.findGamePid(cfg);
      const running = pid !== null;
      if (pid !== null) setPipeForPid(pid);
      let bridgeConnected = false;
      if (running && !isConnected()) {
        try { await ensureConnected(1000); bridgeConnected = true; } catch { /* not ready */ }
      } else {
        bridgeConnected = isConnected();
      }
      const state = bridgeConnected ? getCachedGameState() : null;
      return {
        content: [{
          type: "text",
          text: JSON.stringify({ running, pid, bridgeConnected, state }, null, 2),
        }],
      };
    }
  );

  server.tool(
    "game_state",
    "Detect the game's current scene: loading (splash/intro), menu, paused, cutscene, or in_game. Served from the 100ms state cache when fresh — use it to know whether gameplay commands can run.",
    {},
    async () => {
      touchActivity();
      const cached = getCachedGameState();
      if (cached) {
        return { content: [{ type: "text", text: JSON.stringify({ ...cached, cached: true }, null, 2) }] };
      }
      if (!isConnected()) {
        try { await ensureConnected(2000); } catch (error) {
          return { content: [{ type: "text", text: `Bridge not connected: ${errorText(error)}` }] };
        }
      }
      try {
        const state = await send("game_state", {}, 2000);
        return { content: [{ type: "text", text: JSON.stringify(state, null, 2) }] };
      } catch (error) {
        return { content: [{ type: "text", text: `Bridge not responding: ${errorText(error)}` }] };
      }
    }
  );

  server.tool(
    "game_cheat",
    "Activate an official GTA San Andreas cheat code instantly.",
    {
      cheat: z.enum([
        "health_armour_money",
        "weapon1",
        "weapon2",
        "weapon3",
        "jetpack",
        "parachute",
        "never_wanted",
        "six_stars",
        "clear_wanted",
        "infinite_ammo",
        "infinite_health",
        "blow_up_cars",
        "cars_fly",
        "cars_on_water",
        "max_stamina",
        "max_muscle",
        "max_driving",
        "hitman_weapons",
      ]).describe("Cheat code name to activate"),
    },
    async ({ cheat }) => {
      try {
        const data = await send("game_cheat", { cheat });
        return { content: [{ type: "text", text: JSON.stringify(data, null, 2) }] };
      } catch (error) {
        return failureResult(error);
      }
    }
  );

  server.tool(
    "key_tap",
    "Inject a keyboard key press inside the game process for N frames — covers window messages, CPad keyboard state, GetAsyncKeyState, GetKeyState and GetKeyboardState without touching the real keyboard.",
    {
      keyCode: z.number().int().min(1).max(255).describe("Windows VK_ code (e.g. 0x70=VK_F1, 0x31='1', 0x09=VK_TAB)"),
      frames:  z.number().int().min(1).max(600).optional().describe("Frames to hold the key down (default 2)"),
    },
    async ({ keyCode, frames }) => {
      try {
        const data = await send("key_tap", { keyCode, frames: frames ?? 2 });
        return { content: [{ type: "text", text: JSON.stringify(data, null, 2) }] };
      } catch (error) {
        return failureResult(error);
      }
    }
  );

  server.tool(
    "screenshot",
    "Capture the GTA SA frame in-process from the D3D9 back buffer (no window flash, includes HUD) and return both a PNG file path and MCP image content.",
    {},
    async () => captureFrame(cfg)
  );

  server.tool(
    "game_kill",
    "Kill GTA SA process and remove the sentinel/lock files.",
    {},
    async () => {
      touchActivity();
      disconnect();
      setPipeForPid(null);
      await proc.killGame(cfg);
      return { content: [{ type: "text", text: "GTA SA killed and sentinels removed." }] };
    }
  );
}
