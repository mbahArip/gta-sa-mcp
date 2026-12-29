import { describe, expect, test } from "bun:test";
import { shouldIdleKill } from "../src/idle-kill.ts";

const MINUTE_MS = 60_000;

describe("shouldIdleKill", () => {
  test("returns false when idle timeout is disabled", () => {
    expect(shouldIdleKill(10_000_000, 0, 0, 0, true)).toBe(false);
  });

  test("returns false when no server-spawned game is running", () => {
    expect(shouldIdleKill(16 * MINUTE_MS, 0, 15 * MINUTE_MS, 0, false)).toBe(false);
  });

  test("returns false while bridge commands are pending", () => {
    expect(shouldIdleKill(16 * MINUTE_MS, 0, 15 * MINUTE_MS, 1, true)).toBe(false);
  });

  test("returns false before the idle threshold", () => {
    expect(shouldIdleKill(15 * MINUTE_MS - 1, 0, 15 * MINUTE_MS, 0, true)).toBe(false);
  });

  test("returns true at and past the idle threshold", () => {
    expect(shouldIdleKill(15 * MINUTE_MS, 0, 15 * MINUTE_MS, 0, true)).toBe(true);
    expect(shouldIdleKill(20 * MINUTE_MS, 0, 15 * MINUTE_MS, 0, true)).toBe(true);
  });
});
