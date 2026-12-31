import { afterEach, describe, expect, test } from "bun:test";
import { existsSync, mkdtempSync, readdirSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import type { Config } from "../src/config.ts";
import { createSession, ensureSession, nextCapturePath, sanitizeModName, writeSummary, writeVerboseLog } from "../src/session.ts";
import { writeAnimatedGifFromRaw } from "../src/gif.ts";
import { stopRecording } from "../src/video.ts";

const tempDirs: string[] = [];

function makeGameDir(): string {
  const dir = mkdtempSync(join(tmpdir(), "gtasa-session-test-"));
  tempDirs.push(dir);
  return dir;
}

function makeConfig(gamePath: string): Config {
  return {
    gamePath,
    pipeTimeout: 5000,
    headless: true,
    gamePid: null,
    idleKillMinutes: 15,
    autoKill: true,
  };
}

afterEach(() => {
  for (const dir of tempDirs.splice(0)) rmSync(dir, { recursive: true, force: true });
});

describe("sanitizeModName", () => {
  test("strips paths and plugin extensions", () => {
    expect(sanitizeModName("C:\\game\\mcp_plugins\\MyPlugin.asi")).toBe("MyPlugin");
    expect(sanitizeModName("mcp_plugins/other.plugin.dll")).toBe("other.plugin");
    expect(sanitizeModName("foo.cs")).toBe("foo");
  });

  test("replaces unsafe characters and falls back to adhoc", () => {
    expect(sanitizeModName("my plugin (v2)!")).toBe("my_plugin_v2");
    expect(sanitizeModName("")).toBe("adhoc");
    expect(sanitizeModName(null)).toBe("adhoc");
  });
});

describe("session artifacts", () => {
  test("creates capture/, clip/, summary.md and verbose.log under _debug/<mod>/<stamp>", () => {
    const gamePath = makeGameDir();
    const session = createSession(makeConfig(gamePath), "myplugin.asi");
    expect(session.modName).toBe("myplugin");
    expect(session.root).toBe(join(gamePath, "_debug", "myplugin", session.stamp));
    expect(existsSync(session.captureDir)).toBe(true);
    expect(existsSync(session.clipDir)).toBe(true);
    expect(existsSync(session.summaryPath)).toBe(true);
    expect(existsSync(session.verbosePath)).toBe(true);
  });

  test("numbers captures and clips and records them in summary.md", () => {
    const gamePath = makeGameDir();
    const session = createSession(makeConfig(gamePath), "demo");
    const first = nextCapturePath(session, "after teleport");
    const second = nextCapturePath(session);
    expect(first.relative).toBe("capture/shot-0001-after_teleport.png");
    expect(second.relative).toBe("capture/shot-0002.png");
    session.runSummary = "## Test run — PASS\n\n- Steps: 3";
    session.clips.push("clip/clip-0001.mp4");
    writeSummary(session);
    const summary = readFileSync(session.summaryPath, "utf8");
    expect(summary).toContain("## Test run — PASS");
    expect(summary).toContain("capture/shot-0001-after_teleport.png");
    expect(summary).toContain("clip/clip-0001.mp4");
  });

  test("verbose.log includes server events and bridge log written after session start", () => {
    const gamePath = makeGameDir();
    const bridgeLog = join(gamePath, "debug_bridge.log");
    writeFileSync(bridgeLog, "old line\n", "utf8");
    const session = createSession(makeConfig(gamePath), "demo");
    writeFileSync(bridgeLog, "old line\nnew line\n", "utf8");
    writeVerboseLog(session);
    const log = readFileSync(session.verbosePath, "utf8");
    expect(log).toContain("session started");
    expect(log).toContain("new line");
    expect(log).not.toContain("old line");
  });

  test("keeps only the newest 5 sessions per mod", () => {
    const gamePath = makeGameDir();
    const cfg = makeConfig(gamePath);
    for (let i = 0; i < 7; i++) createSession(cfg, "demo");
    const modDir = join(gamePath, "_debug", "demo");
    expect(readdirSync(modDir).length).toBe(5);
  });

  test("ensureSession reuses the current session for the same mod and creates one for another", () => {
    const gamePath = makeGameDir();
    const cfg = makeConfig(gamePath);
    const first = ensureSession(cfg, "alpha");
    expect(ensureSession(cfg, "alpha").root).toBe(first.root);
    const second = ensureSession(cfg, "beta");
    expect(second.root).not.toBe(first.root);
  });
});

function readSubBlocks(gif: Buffer, start: number): { data: Buffer; next: number } {
  const parts: Buffer[] = [];
  let pos = start;
  while (pos < gif.length) {
    const len = gif[pos] ?? 0;
    pos++;
    if (len === 0) break;
    parts.push(gif.subarray(pos, pos + len));
    pos += len;
  }
  return { data: Buffer.concat(parts), next: pos };
}

function decodeLzw(data: Buffer, minCodeSize: number, pixelCount: number): number[] {
  const clear = 1 << minCodeSize;
  const eoi = clear + 1;
  let codeSize = minCodeSize + 1;
  let nextCode = eoi + 1;
  let dict: number[][] = [];
  const reset = (): void => {
    dict = [];
    for (let i = 0; i < clear; i++) dict.push([i]);
    dict.push([]);
    dict.push([]);
    codeSize = minCodeSize + 1;
    nextCode = eoi + 1;
  };
  reset();
  const out: number[] = [];
  let bitPos = 0;
  let prev: number[] | null = null;
  while (out.length < pixelCount) {
    let code = 0;
    for (let i = 0; i < codeSize; i++) {
      const byte = data[(bitPos >> 3)] ?? 0;
      if ((byte >> (bitPos & 7)) & 1) code |= 1 << i;
      bitPos++;
    }
    if (code === clear) {
      reset();
      prev = null;
      continue;
    }
    if (code === eoi) break;
    let entry: number[];
    if (code < nextCode) {
      entry = dict[code] ?? [];
    } else if (prev) {
      entry = [...prev, prev[0] ?? 0];
    } else {
      throw new Error(`invalid LZW code ${code}`);
    }
    out.push(...entry);
    if (prev && nextCode < 4096) {
      dict[nextCode] = [...prev, entry[0] ?? 0];
      nextCode++;
      if (nextCode === (1 << codeSize) && codeSize < 12) codeSize++;
    }
    prev = entry;
  }
  return out;
}

function parseGif(gif: Buffer): { width: number; height: number; palette: Buffer; frames: number[][][] } {
  const width = gif.readUInt16LE(6);
  const height = gif.readUInt16LE(8);
  const palette = gif.subarray(13, 13 + 768);
  const frames: number[][][] = [];
  let pos = 13 + 768;
  while (pos < gif.length) {
    const marker = gif[pos];
    if (marker === 0x3b) break;
    if (marker === 0x21) {
      pos += 2;
      pos = readSubBlocks(gif, pos).next;
      continue;
    }
    if (marker !== 0x2c) throw new Error(`unexpected GIF marker 0x${marker?.toString(16)}`);
    pos += 10;
    const minCodeSize = gif[pos] ?? 0;
    pos++;
    const { data, next } = readSubBlocks(gif, pos);
    pos = next;
    const indices = decodeLzw(data, minCodeSize, width * height);
    const rows: number[][] = [];
    for (let y = 0; y < height; y++) {
      const row: number[] = [];
      for (let x = 0; x < width; x++) {
        const idx = indices[y * width + x] ?? 0;
        row.push((palette[idx * 3] ?? 0) * 0x10000 + (palette[idx * 3 + 1] ?? 0) * 0x100 + (palette[idx * 3 + 2] ?? 0));
      }
      rows.push(row);
    }
    frames.push(rows);
  }
  return { width, height, palette, frames };
}

describe("gif encoder", () => {
  test("writes a looping GIF89a with one graphics control block per frame", () => {
    const dir = makeGameDir();
    const width = 16;
    const height = 8;
    const frameCount = 4;
    const rawPath = join(dir, "frames.raw");
    const outPath = join(dir, "out.gif");
    writeFileSync(rawPath, Buffer.alloc(width * height * 3 * frameCount, 128));
    writeAnimatedGifFromRaw({ rawPath, outPath, width, height, frameCount, delayCs: 8 });
    const gif = readFileSync(outPath);
    expect(gif.subarray(0, 6).toString("ascii")).toBe("GIF89a");
    expect(gif.readUInt16LE(6)).toBe(width);
    expect(gif.readUInt16LE(8)).toBe(height);
    expect(gif.includes(Buffer.from("NETSCAPE2.0", "ascii"))).toBe(true);
    let gceCount = 0;
    for (let i = 0; i < gif.length - 1; i++) {
      if (gif[i] === 0x21 && gif[i + 1] === 0xf9) gceCount++;
    }
    expect(gceCount).toBe(frameCount);
    expect(gif[gif.length - 1]).toBe(0x3b);
  });

  test("round-trips flat colours exactly and keeps gradients close with the adaptive palette", () => {
    const dir = makeGameDir();
    // Two exact flat colours, a dark flat colour and a smooth gradient: a fixed
    // web-safe palette would badly miss the arbitrary flat colours, and unused
    // palette slots must not turn dark pixels black.
    const width = 64;
    const height = 48;
    const frameCount = 2;
    const flatA = { r: 173, g: 61, b: 129 };
    const flatB = { r: 17, g: 201, b: 44 };
    const flatDark = { r: 36, g: 12, b: 20 };
    const raw = Buffer.alloc(width * height * 3 * frameCount);
    for (let f = 0; f < frameCount; f++) {
      for (let y = 0; y < height; y++) {
        for (let x = 0; x < width; x++) {
          const i = (f * width * height + y * width + x) * 3;
          let r: number, g: number, b: number;
          if (x < width / 8) {
            r = flatDark.r; g = flatDark.g; b = flatDark.b;
          } else if (x < width / 4) {
            r = flatA.r; g = flatA.g; b = flatA.b;
          } else if (x < width / 2) {
            r = flatB.r; g = flatB.g; b = flatB.b;
          } else {
            const t = (x - width / 2) / (width / 2 - 1);
            r = Math.round(255 * t);
            g = Math.round(255 * (1 - t));
            b = Math.round(128 + 100 * Math.sin(t * Math.PI));
          }
          raw[i] = b;
          raw[i + 1] = g;
          raw[i + 2] = r;
        }
      }
    }
    const rawPath = join(dir, "frames.raw");
    const outPath = join(dir, "out.gif");
    writeFileSync(rawPath, raw);
    writeAnimatedGifFromRaw({ rawPath, outPath, width, height, frameCount, delayCs: 8 });
    const parsed = parseGif(readFileSync(outPath));
    expect(parsed.frames.length).toBe(frameCount);
    for (let f = 0; f < frameCount; f++) {
      const frame = parsed.frames[f];
      for (let y = 0; y < height; y += 7) {
        for (let x = 0; x < width; x++) {
          const i = (f * width * height + y * width + x) * 3;
          const got = frame?.[y]?.[x] ?? 0;
          const gr = (got >> 16) & 0xff;
          const gg = (got >> 8) & 0xff;
          const gb = got & 0xff;
          const r = raw[i + 2] ?? 0;
          const g = raw[i + 1] ?? 0;
          const b = raw[i] ?? 0;
          if (x < width / 8) {
            expect([gr, gg, gb]).toEqual([flatDark.r, flatDark.g, flatDark.b]);
          } else if (x < width / 4) {
            expect([gr, gg, gb]).toEqual([flatA.r, flatA.g, flatA.b]);
          } else if (x < width / 2) {
            expect([gr, gg, gb]).toEqual([flatB.r, flatB.g, flatB.b]);
          } else {
            expect(Math.abs(gr - r)).toBeLessThanOrEqual(24);
            expect(Math.abs(gg - g)).toBeLessThanOrEqual(24);
            expect(Math.abs(gb - b)).toBeLessThanOrEqual(24);
          }
        }
      }
    }
  });
});

describe("video stop", () => {
  test("returns NO_RECORDING when nothing was recorded", async () => {
    const gamePath = makeGameDir();
    const result = await stopRecording(makeConfig(gamePath), { format: "auto" });
    expect(result.ok).toBe(false);
    expect(result.code).toBe("NO_RECORDING");
  });
});
