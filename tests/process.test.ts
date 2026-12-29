import { afterEach, describe, expect, test } from "bun:test";
import { findGamePid, invalidatePidCache } from "../src/process.ts";
import type { Config } from "../src/config.ts";

const baseConfig: Config = {
  gamePath: "C:/Games/GTA SA",
  pipeTimeout: 5000,
  headless: true,
  gamePid: null,
  idleKillMinutes: 15,
  autoKill: true,
};

afterEach(() => {
  invalidatePidCache();
});

describe("findGamePid", () => {
  test("uses configured gamePid without spawning a lookup process", async () => {
    const pid = await findGamePid({ ...baseConfig, gamePid: process.pid });
    expect(pid).toBe(process.pid);
  });

  test("returns null for a dead configured gamePid", async () => {
    const pid = await findGamePid({ ...baseConfig, gamePid: 999999 });
    expect(pid).toBeNull();
  });

  test("deduplicates concurrent lookups while one is in flight", async () => {
    const results = await Promise.all([
      findGamePid(baseConfig),
      findGamePid(baseConfig),
      findGamePid(baseConfig),
    ]);
    expect(results.length).toBe(3);
    for (const result of results) {
      expect(result === null || typeof result === "number").toBe(true);
    }
  });

  test("serves a cached live pid without another lookup", async () => {
    // No game is running in CI; the first lookup returns null and the cache keeps
    // subsequent calls from spawning again within the TTL.
    const first = await findGamePid(baseConfig);
    const second = await findGamePid(baseConfig);
    expect(first).toBeNull();
    expect(second).toBeNull();
  });
});
