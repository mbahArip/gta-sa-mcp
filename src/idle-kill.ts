import { existsSync } from "node:fs";
import type { Config } from "./config.ts";
import { disconnect, ensureConnected, getLastActivityAt, getPendingCount } from "./pipe.ts";
import * as proc from "./process.ts";

const CHECK_INTERVAL_MS = 30_000;

let timer: ReturnType<typeof setInterval> | null = null;
let activeConfig: Config | null = null;
let isChecking = false;

export function shouldIdleKill(
  nowMs: number,
  lastActivityMs: number,
  idleTimeoutMs: number,
  pendingCommands: number,
  hasSpawnedGame: boolean
): boolean {
  if (!hasSpawnedGame || pendingCommands > 0 || idleTimeoutMs <= 0) return false;
  return nowMs - lastActivityMs >= idleTimeoutMs;
}

async function checkIdleKill(): Promise<void> {
  if (isChecking || activeConfig === null) return;
  const cfg = activeConfig;
  const live = proc.liveSpawnedPids();
  const idleMs = cfg.idleKillMinutes * 60_000;
  if (!shouldIdleKill(Date.now(), getLastActivityAt(), idleMs, getPendingCount(), live.length > 0)) return;

  isChecking = true;
  try {
    console.error(`[gta-sa-mcp] idle for ${cfg.idleKillMinutes} min; closing spawned game pid ${live.join(", ")}`);
    for (const pid of live) await proc.killPid(pid);
    proc.deleteSentinel(cfg);
    disconnect();
  } finally {
    isChecking = false;
  }
}

export function startIdleKill(cfg: Config): void {
  if (!cfg.autoKill || cfg.idleKillMinutes <= 0) return;
  activeConfig = cfg;
  if (timer !== null) return;
  const idleMs = cfg.idleKillMinutes * 60_000;
  const intervalMs = Math.min(CHECK_INTERVAL_MS, Math.max(250, Math.floor(idleMs / 2)));
  timer = setInterval(() => {
    void checkIdleKill().catch((error: unknown) => {
      console.error(`[gta-sa-mcp] idle-kill check failed: ${error instanceof Error ? error.message : String(error)}`);
    });
  }, intervalMs);
  if (typeof timer.unref === "function") timer.unref();
}

export function stopIdleKill(): void {
  if (timer !== null) clearInterval(timer);
  timer = null;
  activeConfig = null;
}

export async function killSpawnedGames(cfg: Config): Promise<number[]> {
  const live = proc.liveSpawnedPids();
  if (live.length === 0) return [];
  for (const pid of live) await proc.killPid(pid);
  proc.deleteSentinel(cfg);
  disconnect();
  return live;
}

export function killSpawnedGamesSync(cfg: Config): number[] {
  const live = proc.liveSpawnedPids();
  for (const pid of live) proc.killPidSync(pid);
  if (live.length > 0) proc.deleteSentinel(cfg);
  return live;
}

export async function reapOrphanedGame(cfg: Config): Promise<void> {
  if (!cfg.autoKill) return;
  const hasSentinel = existsSync(proc.sentinelPath(cfg)) || existsSync(proc.headlessSentinelPath(cfg));
  if (!hasSentinel) return;
  const pid = await proc.findGamePid(cfg);
  if (pid === null) {
    proc.deleteSentinel(cfg);
    return;
  }
  try {
    await ensureConnected(1500);
    disconnect();
    return;
  } catch {
    // Bridge pipe is dead, so the previous server that owned this sentinel is gone.
  }
  console.error(`[gta-sa-mcp] reaping orphaned game pid ${pid} (stale sentinel, bridge pipe dead)`);
  disconnect();
  await proc.killPid(pid);
  proc.deleteSentinel(cfg);
}
