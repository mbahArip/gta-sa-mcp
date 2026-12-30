import { existsSync, mkdirSync, rmSync, statSync } from "node:fs";
import { join } from "node:path";
import { fileURLToPath } from "node:url";
import type { Config } from "./config.ts";
import { send } from "./pipe.ts";
import {
  addEvent,
  ensureSession,
  getCurrentSession,
  nextClipPath,
  writeSummary,
  writeVerboseLog,
  type Session,
} from "./session.ts";
import { writeAnimatedGifFromRaw } from "./gif.ts";

export type VideoFormat = "auto" | "mp4" | "gif" | "skip";

type VideoState = {
  session: Session;
  tempDir: string;
  frameCount: number;
  width: number;
  height: number;
  requestedFps: number;
  elapsedMs: number;
  stopped: boolean;
};

type RecordStopResponse = {
  frames?: number;
  width?: number;
  height?: number;
  dir?: string;
  elapsedMs?: number;
  error?: string;
};

const DEFAULT_FPS = 60;
const GIF_MAX_WIDTH = 480;
const GIF_STEP_DEFAULT = 5;
const GIF_STEP_LARGE = 10;
const GIF_STEP_LARGE_THRESHOLD = 600;

let activeRecording: VideoState | null = null;
let pendingRecording: VideoState | null = null;

function framesScriptPath(): string {
  return fileURLToPath(new URL("../tools/frames_to_raw.ps1", import.meta.url));
}

export function findFfmpeg(cfg: Config): string | null {
  const explicit = process.env["GTASA_FFMPEG"];
  if (explicit) {
    if (existsSync(explicit)) return explicit;
    const resolved = Bun.which(explicit);
    if (resolved) return resolved;
  }
  const onPath = Bun.which("ffmpeg");
  if (onPath) return onPath;
  for (const candidate of [join(process.cwd(), "tools", "ffmpeg.exe"), join(cfg.gamePath, "ffmpeg.exe")]) {
    if (existsSync(candidate)) return candidate;
  }
  return null;
}

function removeTemp(dir: string): void {
  try {
    rmSync(dir, { recursive: true, force: true });
  } catch (error) {
    console.error(`[gta-sa-mcp] failed to remove temp frames: ${error instanceof Error ? error.message : String(error)}`);
  }
}

function removePartialClip(path: string): void {
  try {
    rmSync(path, { force: true });
  } catch (error) {
    console.error(`[gta-sa-mcp] failed to remove partial clip: ${error instanceof Error ? error.message : String(error)}`);
  }
}

// Real-time playback rate: if in-hook JPEG encoding slowed the game below its
// nominal rate, use the measured capture rate so clips play at the right speed.
function effectiveFps(state: VideoState): number {
  if (state.elapsedMs > 0 && state.frameCount > 0) {
    const measured = (state.frameCount * 1000) / state.elapsedMs;
    if (Number.isFinite(measured) && measured >= 1) return Number(measured.toFixed(3));
  }
  return state.requestedFps;
}

export async function startRecording(cfg: Config, options: { session?: Session; modName?: string; maxFrames?: number; fps?: number } = {}): Promise<{
  ok: boolean;
  session?: string;
  tempDir?: string;
  maxFrames?: number;
  fps?: number;
  error?: string;
}> {
  if (activeRecording && !activeRecording.stopped) {
    return { ok: false, error: "a recording is already in progress" };
  }
  if (pendingRecording) {
    addEvent(pendingRecording.session, `discarded ${pendingRecording.frameCount} unencoded frames from the previous recording`);
    writeVerboseLog(pendingRecording.session);
    pendingRecording = null;
  }
  const session = options.session ?? ensureSession(cfg, options.modName);
  const tempDir = session.tempDir;
  removeTemp(tempDir);
  mkdirSync(tempDir, { recursive: true });
  const maxFrames = options.maxFrames ?? 0;
  const fps = options.fps ?? DEFAULT_FPS;
  try {
    await send("record_start", { dir: tempDir, maxFrames });
  } catch (error) {
    removeTemp(tempDir);
    return { ok: false, error: error instanceof Error ? error.message : String(error) };
  }
  const state: VideoState = {
    session,
    tempDir,
    frameCount: 0,
    width: 0,
    height: 0,
    requestedFps: fps,
    elapsedMs: 0,
    stopped: false,
  };
  activeRecording = state;
  addEvent(session, `video recording started (fps=${fps}, maxFrames=${maxFrames})`);
  writeVerboseLog(session);
  return { ok: true, session: session.root, tempDir, maxFrames, fps };
}

async function encodeGif(state: VideoState): Promise<Record<string, unknown>> {
  const fps = effectiveFps(state);
  const step = state.frameCount > GIF_STEP_LARGE_THRESHOLD ? GIF_STEP_LARGE : GIF_STEP_DEFAULT;
  const delayCs = Math.max(1, Math.round((100 * step) / fps));
  const baseWidth = Math.min(GIF_MAX_WIDTH, state.width);
  const targetWidth = Math.max(4, baseWidth - (baseWidth % 4));
  const targetHeight = Math.max(1, Math.round((state.height * targetWidth) / state.width));
  const rawPath = join(state.tempDir, "frames.raw");
  const clip = nextClipPath(state.session, "gif");

  const proc = Bun.spawn([
    "powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", framesScriptPath(),
    "-FrameDir", state.tempDir, "-OutFile", rawPath,
    "-Step", String(step), "-Width", String(targetWidth), "-Height", String(targetHeight),
  ], { stdout: "pipe", stderr: "pipe", stdin: "ignore" });
  const [stdout, stderr] = await Promise.all([new Response(proc.stdout).text(), new Response(proc.stderr).text()]);
  const exitCode = await proc.exited;
  if (exitCode !== 0) {
    removePartialClip(clip.absolute);
    return { ok: false, code: "GIF_ENCODE_FAILED", message: stderr.trim() || stdout.trim() || `frames_to_raw exited ${exitCode}`, framesRetained: state.frameCount, tempDir: state.tempDir };
  }
  const written = Number.parseInt(stdout.trim().split(/\s+/).pop() ?? "", 10);
  if (!Number.isFinite(written) || written <= 0) {
    return { ok: false, code: "GIF_ENCODE_FAILED", message: "no frames converted for GIF", framesRetained: state.frameCount, tempDir: state.tempDir };
  }
  try {
    writeAnimatedGifFromRaw({
      rawPath,
      outPath: clip.absolute,
      width: targetWidth,
      height: targetHeight,
      frameCount: written,
      delayCs,
    });
  } catch (error) {
    removePartialClip(clip.absolute);
    return { ok: false, code: "GIF_ENCODE_FAILED", message: error instanceof Error ? error.message : String(error), framesRetained: state.frameCount, tempDir: state.tempDir };
  }
  if (!existsSync(clip.absolute) || statSync(clip.absolute).size === 0) {
    removePartialClip(clip.absolute);
    return { ok: false, code: "GIF_ENCODE_FAILED", message: "GIF output is missing or empty", framesRetained: state.frameCount, tempDir: state.tempDir };
  }
  state.session.clips.push(clip.relative);
  removeTemp(state.tempDir);
  addEvent(state.session, `video encoded as GIF: ${clip.relative} (${written} frames, step=${step}, delay=${delayCs}cs)`);
  writeSummary(state.session);
  writeVerboseLog(state.session);
  return {
    ok: true,
    format: "gif",
    clip: clip.absolute,
    relative: clip.relative,
    frames: state.frameCount,
    gifFrames: written,
    step,
    width: targetWidth,
    height: targetHeight,
    delayCs,
    cleaned: true,
  };
}

async function encodeMp4(ffmpeg: string, state: VideoState): Promise<Record<string, unknown>> {
  const fps = effectiveFps(state);
  const clip = nextClipPath(state.session, "mp4");
  const input = join(state.tempDir, "frame-%06d.jpg");
  const proc = Bun.spawn([
    ffmpeg, "-y", "-hide_banner", "-loglevel", "error",
    "-start_number", "1", "-framerate", String(fps), "-i", input,
    "-vf", "scale=trunc(iw/2)*2:trunc(ih/2)*2",
    "-c:v", "libx264", "-preset", "veryfast", "-crf", "18", "-pix_fmt", "yuv420p",
    clip.absolute,
  ], { stdout: "pipe", stderr: "pipe", stdin: "ignore" });
  const [stderr] = await Promise.all([new Response(proc.stderr).text()]);
  const exitCode = await proc.exited;
  if (exitCode !== 0) {
    removePartialClip(clip.absolute);
    return { ok: false, code: "ENCODE_FAILED", message: stderr.trim() || `ffmpeg exited ${exitCode}`, framesRetained: state.frameCount, tempDir: state.tempDir };
  }
  if (!existsSync(clip.absolute) || statSync(clip.absolute).size === 0) {
    removePartialClip(clip.absolute);
    return { ok: false, code: "ENCODE_FAILED", message: "ffmpeg produced no output", framesRetained: state.frameCount, tempDir: state.tempDir };
  }
  state.session.clips.push(clip.relative);
  removeTemp(state.tempDir);
  addEvent(state.session, `video encoded as MP4: ${clip.relative} (${state.frameCount} frames, ${fps}fps)`);
  writeSummary(state.session);
  writeVerboseLog(state.session);
  return {
    ok: true,
    format: "mp4",
    clip: clip.absolute,
    relative: clip.relative,
    frames: state.frameCount,
    width: state.width,
    height: state.height,
    fps,
    durationSec: Number((state.frameCount / fps).toFixed(2)),
    cleaned: true,
  };
}

export async function stopRecording(cfg: Config, options: { session?: Session; format?: VideoFormat } = {}): Promise<Record<string, unknown>> {
  const format: VideoFormat = options.format ?? "auto";
  let state: VideoState | null = null;

  if (activeRecording && !activeRecording.stopped) {
    state = activeRecording;
    let result: RecordStopResponse;
    try {
      result = await send<RecordStopResponse>("record_stop", {});
    } catch (error) {
      state.stopped = true;
      activeRecording = null;
      addEvent(state.session, "video recording stop failed; bridge did not acknowledge");
      writeVerboseLog(state.session);
      return { ok: false, code: "RECORD_STOP_FAILED", message: error instanceof Error ? error.message : String(error), tempDir: state.tempDir };
    }
    state.stopped = true;
    state.frameCount = result.frames ?? 0;
    state.width = result.width ?? 0;
    state.height = result.height ?? 0;
    state.elapsedMs = result.elapsedMs ?? 0;
    addEvent(state.session, `video recording stopped (${state.frameCount} frames, ${state.width}x${state.height}, ${Math.round(state.elapsedMs)}ms)`);
    if (result.error) addEvent(state.session, `video recording error: ${result.error}`);
    pendingRecording = state;
    activeRecording = null;
  } else {
    state = pendingRecording;
  }

  if (!state) {
    return { ok: false, code: "NO_RECORDING", message: "no recording in progress and no pending frames to encode" };
  }
  if (state.frameCount <= 0) {
    removeTemp(state.tempDir);
    pendingRecording = null;
    addEvent(state.session, "video recording captured no frames; removed temp dir");
    writeVerboseLog(state.session);
    return { ok: false, code: "NO_FRAMES", message: "recording captured no frames", frames: 0 };
  }
  if (state.width <= 0 || state.height <= 0) {
    return { ok: false, code: "NO_FRAMES", message: "recording has invalid frame dimensions" };
  }

  if (format === "skip") {
    removeTemp(state.tempDir);
    pendingRecording = null;
    addEvent(state.session, `video skipped; removed ${state.frameCount} temp frames`);
    writeSummary(state.session);
    writeVerboseLog(state.session);
    return { ok: true, format: "skip", frames: state.frameCount, cleaned: true };
  }

  if (format === "gif") {
    const result = await encodeGif(state);
    if (result.ok) pendingRecording = null;
    return result;
  }

  const ffmpeg = findFfmpeg(cfg);
  if (!ffmpeg) {
    return {
      ok: false,
      code: "FFMPEG_NOT_FOUND",
      message: "ffmpeg was not found on PATH, in GTASA_FFMPEG, or at tools/ffmpeg.exe. Install it, verify with 'ffmpeg -version', then retry video_stop with format mp4; or call again with format gif or skip.",
      install: "winget install --id Gyan.FFmpeg -e",
      options: ["install", "gif", "skip"],
      framesRetained: state.frameCount,
      tempDir: state.tempDir,
      session: state.session.root,
    };
  }
  const result = await encodeMp4(ffmpeg, state);
  if (result.ok) pendingRecording = null;
  return result;
}

export async function videoStatus(cfg: Config): Promise<Record<string, unknown>> {
  let bridge: Record<string, unknown> | null = null;
  try {
    bridge = await send<Record<string, unknown>>("record_status", {});
  } catch (error) {
    bridge = { error: error instanceof Error ? error.message : String(error) };
  }
  const session = getCurrentSession();
  const pending = pendingRecording ?? activeRecording;
  const ffmpeg = findFfmpeg(cfg);
  const bridgeFrames = bridge && typeof bridge["frames"] === "number" ? bridge["frames"] : null;
  const bridgeRecording = bridge && typeof bridge["recording"] === "boolean" ? bridge["recording"] : null;
  const isRecording = activeRecording !== null && !activeRecording.stopped && (bridgeRecording === null ? true : bridgeRecording);
  return {
    active: isRecording,
    pendingFrames: activeRecording ? (bridgeFrames ?? activeRecording.frameCount) : (pending?.frameCount ?? 0),
    pendingStopped: pending?.stopped ?? false,
    tempDir: pending?.tempDir ?? session?.tempDir ?? null,
    ffmpeg,
    session: session?.root ?? null,
    bridge,
  };
}
