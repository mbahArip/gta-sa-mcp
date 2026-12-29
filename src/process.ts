/**
 * GTA SA process management — launch, detect, kill, sentinel files.
 */

import { spawnSync } from "node:child_process";
import { existsSync, readFileSync, writeFileSync, rmSync } from "node:fs";
import { join } from "node:path";
import { z } from "zod";
import type { Config } from "./config.ts";

const crashReportSchema = z.object({
  pid: z.number().optional(),
  exceptionCode: z.number().optional(),
  address: z.number().optional(),
  module: z.string().optional(),
  moduleBase: z.number().optional(),
  moduleOffset: z.number().optional(),
  dumpPath: z.string().optional(),
  dumpWritten: z.boolean().optional(),
}).passthrough();

export type CrashReport = z.infer<typeof crashReportSchema>;

const SENTINEL_FILE = "mcp_debug.lock";
const HEADLESS_SENTINEL_FILE = "mcp_headless.lock";
const EXE_NAME = "gta_sa.exe";
const PID_CACHE_TTL_MS = 2000;
const PROCESS_LOOKUP_TIMEOUT_MS = 5000;

let cachedPid: number | null = null;
let cachedAt = 0;
let inflightLookup: Promise<number | null> | null = null;
const spawnedPids = new Set<number>();

function isPidAlive(pid: number): boolean {
  try {
    process.kill(pid, 0);
    return true;
  } catch (error) {
    // EPERM means the process exists but is owned by someone else.
    return error instanceof Error && "code" in error && error.code === "EPERM";
  }
}

async function lookupGamePidFallback(): Promise<number | null> {
  try {
    const proc = Bun.spawn(["powershell", "-NoProfile", "-Command",
      "(Get-Process -Name gta_sa -ErrorAction SilentlyContinue | Sort-Object StartTime -Descending | Select-Object -First 1).Id",
    ], { stdout: "pipe", stderr: "ignore", stdin: "ignore" });
    const timer = setTimeout(() => proc.kill(), PROCESS_LOOKUP_TIMEOUT_MS);
    let out: string;
    try {
      out = await new Response(proc.stdout).text();
      await proc.exited;
    } finally {
      clearTimeout(timer);
    }
    const pid = Number.parseInt(out.trim(), 10);
    return Number.isFinite(pid) ? pid : null;
  } catch {
    return null;
  }
}

async function lookupGamePid(): Promise<number | null> {
  try {
    const proc = Bun.spawn(["tasklist", "/FI", "IMAGENAME eq gta_sa.exe", "/FO", "CSV", "/NH"], {
      stdout: "pipe",
      stderr: "ignore",
      stdin: "ignore",
    });
    const timer = setTimeout(() => proc.kill(), PROCESS_LOOKUP_TIMEOUT_MS);
    let out: string;
    try {
      out = await new Response(proc.stdout).text();
      await proc.exited;
    } finally {
      clearTimeout(timer);
    }
    const pids: number[] = [];
    for (const line of out.split(/\r?\n/)) {
      const match = line.match(/^"gta_sa\.exe","(\d+)"/i);
      const raw = match?.[1];
      if (raw) pids.push(Number(raw));
    }
    if (pids.length === 0) return null;
    // tasklist has no start-time column; the highest PID is the newest process in practice.
    return Math.max(...pids);
  } catch {
    return lookupGamePidFallback();
  }
}

export function invalidatePidCache(): void {
  cachedPid = null;
  cachedAt = 0;
}

export function sentinelPath(cfg: Config): string {
  return join(cfg.gamePath, SENTINEL_FILE);
}

export function headlessSentinelPath(cfg: Config): string {
  return join(cfg.gamePath, HEADLESS_SENTINEL_FILE);
}

export function crashReportPath(cfg: Config): string {
  return join(cfg.gamePath, "debug_bridge_crash.json");
}

export function exePath(cfg: Config): string {
  return join(cfg.gamePath, EXE_NAME);
}

export async function findGamePid(cfg?: Config): Promise<number | null> {
  if (cfg?.gamePid != null) {
    return isPidAlive(cfg.gamePid) ? cfg.gamePid : null;
  }
  if (cachedPid !== null) {
    if (isPidAlive(cachedPid)) return cachedPid;
    // Drop the dead PID; the next lookup re-queries tasklist.
    invalidatePidCache();
    return null;
  }
  if (Date.now() - cachedAt < PID_CACHE_TTL_MS) return null;
  if (inflightLookup) return inflightLookup;
  inflightLookup = lookupGamePid()
    .then((pid) => {
      cachedPid = pid;
      cachedAt = Date.now();
      return pid;
    })
    .finally(() => {
      inflightLookup = null;
    });
  return inflightLookup;
}

export function createSentinel(cfg: Config, headless = false): void {
  writeFileSync(sentinelPath(cfg), new Date().toISOString(), "utf8");
  if (headless) writeFileSync(headlessSentinelPath(cfg), new Date().toISOString(), "utf8");
}

export function deleteSentinel(cfg: Config): void {
  try { rmSync(sentinelPath(cfg)); } catch { /* already gone */ }
  try { rmSync(headlessSentinelPath(cfg)); } catch { /* already gone */ }
}

export function readCrashReport(cfg: Config): {
  report: CrashReport | null;
  reportPath: string;
  exists: boolean;
} {
  const reportPath = crashReportPath(cfg);
  if (!existsSync(reportPath)) return { report: null, reportPath, exists: false };
  try {
    const raw: unknown = JSON.parse(readFileSync(reportPath, "utf8"));
    const parsed = crashReportSchema.safeParse(raw);
    return { report: parsed.success ? parsed.data : null, reportPath, exists: true };
  } catch {
    return { report: null, reportPath, exists: true };
  }
}

export async function launchGame(cfg: Config, headless = false): Promise<number> {
  const exe = exePath(cfg);
  if (!existsSync(exe)) throw new Error(`gta_sa.exe not found at: ${exe}`);

  deleteSentinel(cfg);
  createSentinel(cfg, headless);
  invalidatePidCache();

  // Spawn detached. Headless is applied in-process by the bridge (the game
  // crashes if launched via Start-Process -WindowStyle Minimized, so the bridge
  // backgrounds the window itself once it appears).
  const game = Bun.spawn([exe], {
    cwd: cfg.gamePath,
    stdout: "ignore",
    stderr: "ignore",
    stdin: "ignore",
  });
  await Bun.sleep(200);
  if (!isPidAlive(game.pid)) {
    throw new Error(`gta_sa.exe exited immediately after launch (pid ${game.pid})`);
  }
  cachedPid = game.pid;
  cachedAt = Date.now();
  spawnedPids.add(game.pid);
  return game.pid;
}

export function liveSpawnedPids(): number[] {
  for (const pid of spawnedPids) {
    if (!isPidAlive(pid)) spawnedPids.delete(pid);
  }
  return [...spawnedPids];
}

export async function killPid(pid: number): Promise<void> {
  try {
    const proc = Bun.spawn(["taskkill", "/PID", String(pid), "/F"], { stdout: "ignore", stderr: "ignore" });
    await proc.exited;
  } catch (error) {
    console.error(`[gta-sa-mcp] failed to kill pid ${pid}: ${error instanceof Error ? error.message : String(error)}`);
  }
  if (!isPidAlive(pid)) {
    spawnedPids.delete(pid);
    invalidatePidCache();
  }
}

export function killPidSync(pid: number): void {
  try {
    spawnSync("taskkill", ["/PID", String(pid), "/F"], { stdio: "ignore" });
  } catch (error) {
    console.error(`[gta-sa-mcp] failed to kill pid ${pid}: ${error instanceof Error ? error.message : String(error)}`);
  }
  if (!isPidAlive(pid)) {
    spawnedPids.delete(pid);
    invalidatePidCache();
  }
}

export async function killGame(cfg: Config): Promise<void> {
  deleteSentinel(cfg);
  const pid = await findGamePid(cfg);
  if (!pid) return;
  await killPid(pid);
  invalidatePidCache();
}
