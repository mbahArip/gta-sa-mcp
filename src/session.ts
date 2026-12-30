import { existsSync, mkdirSync, readdirSync, readFileSync, rmSync, statSync, writeFileSync } from "node:fs";
import { basename, join } from "node:path";
import type { Config } from "./config.ts";

export type Session = {
  root: string;
  gamePath: string;
  modName: string;
  stamp: string;
  startedAt: string;
  captureDir: string;
  clipDir: string;
  tempDir: string;
  summaryPath: string;
  verbosePath: string;
  bridgeLogPath: string;
  bridgeLogStart: number;
  shotCounter: number;
  clipCounter: number;
  captures: string[];
  clips: string[];
  events: string[];
  runSummary: string;
};

const KEEP_SESSIONS_PER_MOD = 5;

let currentSession: Session | null = null;
let activeModName = "adhoc";

export function sanitizeModName(raw?: string | null): string {
  const base = raw ? basename(raw.replace(/\\/g, "/")) : "";
  const stripped = base.replace(/\.(asi|dll|cs|cleo)$/i, "");
  const cleaned = stripped.replace(/[^A-Za-z0-9._-]+/g, "_").replace(/^_+|_+$/g, "");
  return cleaned || "adhoc";
}

export function setActiveModName(raw?: string | null): void {
  if (!raw) return;
  activeModName = sanitizeModName(raw);
}

export function getCurrentSession(): Session | null {
  return currentSession;
}

function pad2(value: number): string {
  return value < 10 ? `0${value}` : String(value);
}

function formatStamp(date: Date): string {
  return `${date.getFullYear()}${pad2(date.getMonth() + 1)}${pad2(date.getDate())}-${pad2(date.getHours())}${pad2(date.getMinutes())}${pad2(date.getSeconds())}`;
}

function pruneSessions(gamePath: string, modName: string, keepRoot: string): void {
  const modDir = join(gamePath, "_debug", modName);
  if (!existsSync(modDir)) return;
  const others = readdirSync(modDir, { withFileTypes: true })
    .filter((entry) => entry.isDirectory() && entry.name !== keepRoot)
    .map((entry) => {
      const path = join(modDir, entry.name);
      let mtimeMs = 0;
      try {
        mtimeMs = statSync(path).mtimeMs;
      } catch {
        mtimeMs = 0;
      }
      return { path, mtimeMs };
    })
    .sort((a, b) => b.mtimeMs - a.mtimeMs);
  for (const old of others.slice(KEEP_SESSIONS_PER_MOD - 1)) {
    rmSync(old.path, { recursive: true, force: true });
  }
}

export function createSession(cfg: Config, modName?: string | null): Session {
  const mod = sanitizeModName(modName ?? activeModName);
  const baseStamp = formatStamp(new Date());
  let stamp = baseStamp;
  let suffix = 2;
  const modDir = join(cfg.gamePath, "_debug", mod);
  while (existsSync(join(modDir, stamp))) {
    stamp = `${baseStamp}-${suffix++}`;
  }
  const root = join(modDir, stamp);
  const captureDir = join(root, "capture");
  const clipDir = join(root, "clip");
  const tempDir = join(clipDir, "temp");
  mkdirSync(captureDir, { recursive: true });
  mkdirSync(clipDir, { recursive: true });

  const bridgeLogPath = join(cfg.gamePath, "debug_bridge.log");
  let bridgeLogStart = 0;
  try {
    if (existsSync(bridgeLogPath)) bridgeLogStart = statSync(bridgeLogPath).size;
  } catch {
    bridgeLogStart = 0;
  }

  const session: Session = {
    root,
    gamePath: cfg.gamePath,
    modName: mod,
    stamp,
    startedAt: new Date().toISOString(),
    captureDir,
    clipDir,
    tempDir,
    summaryPath: join(root, "summary.md"),
    verbosePath: join(root, "verbose.log"),
    bridgeLogPath,
    bridgeLogStart,
    shotCounter: 0,
    clipCounter: 0,
    captures: [],
    clips: [],
    events: [],
    runSummary: "",
  };
  currentSession = session;
  addEvent(session, `session started (mod=${mod}, stamp=${stamp})`);
  pruneSessions(cfg.gamePath, mod, stamp);
  writeSummary(session);
  writeVerboseLog(session);
  return session;
}

export function ensureSession(cfg: Config, modName?: string | null): Session {
  const wanted = modName ? sanitizeModName(modName) : null;
  if (currentSession && (!wanted || wanted === currentSession.modName)) return currentSession;
  return createSession(cfg, wanted ?? undefined);
}

export function addEvent(session: Session, message: string): void {
  session.events.push(`[${new Date().toISOString()}] ${message}`);
  if (session.events.length > 1000) session.events.splice(0, session.events.length - 1000);
}

export function nextCapturePath(session: Session, label?: string): { absolute: string; relative: string } {
  session.shotCounter++;
  const num = String(session.shotCounter).padStart(4, "0");
  let suffix = "";
  if (label) {
    const clean = label.replace(/[^A-Za-z0-9._-]+/g, "_").replace(/^_+|_+$/g, "").slice(0, 40);
    if (clean) suffix = `-${clean}`;
  }
  const filename = `shot-${num}${suffix}.png`;
  const relative = `capture/${filename}`;
  const absolute = join(session.captureDir, filename);
  session.captures.push(relative);
  return { absolute, relative };
}

export function nextClipPath(session: Session, ext: string): { absolute: string; relative: string } {
  session.clipCounter++;
  const filename = `clip-${String(session.clipCounter).padStart(4, "0")}.${ext}`;
  const relative = `clip/${filename}`;
  return { absolute: join(session.clipDir, filename), relative };
}

export function writeSummary(session: Session): void {
  const lines: string[] = [
    "# Session Summary",
    "",
    `- Mod: \`${session.modName}\``,
    `- Session: \`${session.stamp}\``,
    `- Started: ${session.startedAt}`,
    `- Game directory: \`${session.gamePath}\``,
    `- Session folder: \`${session.root}\``,
    "",
  ];
  if (session.runSummary.trim()) {
    lines.push(session.runSummary.trim(), "");
  }
  lines.push("## Captures", "");
  if (session.captures.length === 0) lines.push("- none");
  else for (const capture of session.captures) lines.push(`- \`${capture}\``);
  lines.push("", "## Clips", "");
  if (session.clips.length === 0) lines.push("- none");
  else for (const clip of session.clips) lines.push(`- \`${clip}\``);
  lines.push("");
  writeFileSync(session.summaryPath, lines.join("\n"), "utf8");
}

export function writeVerboseLog(session: Session): void {
  const lines: string[] = ["== Server events ==", ...session.events, ""];
  lines.push("== Bridge log (since session start) ==");
  try {
    if (existsSync(session.bridgeLogPath)) {
      const buffer = readFileSync(session.bridgeLogPath);
      const start = Math.min(session.bridgeLogStart, buffer.length);
      lines.push(buffer.subarray(start).toString("utf8").trimEnd());
    }
  } catch (error) {
    lines.push(`(failed to read bridge log: ${error instanceof Error ? error.message : String(error)})`);
  }
  lines.push("");
  writeFileSync(session.verbosePath, lines.join("\n"), "utf8");
}
