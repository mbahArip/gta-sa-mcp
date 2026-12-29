import { afterEach, describe, expect, test } from "bun:test";
import { startFakeBridge } from "../src/fake-bridge.ts";
import { configurePipe, disconnect, ensureConnected, isConnected, send } from "../src/pipe.ts";

type FakeBridge = Awaited<ReturnType<typeof startFakeBridge>>;
let bridge: FakeBridge | null = null;

afterEach(async () => {
  disconnect();
  if (bridge) await bridge.close();
  bridge = null;
  configurePipe({ pipeName: null, resolvePid: null, pollState: true });
});

describe("pipe connect races", () => {
  test("concurrent ensureConnected calls share a single connection", async () => {
    bridge = await startFakeBridge();
    configurePipe({ pipeName: bridge.pipeName, resolvePid: null, pollState: false });

    await Promise.all([ensureConnected(), ensureConnected(), ensureConnected()]);
    expect(isConnected()).toBe(true);
    const result = await send<{ echo: string }>("test_echo", { text: "ok" });
    expect(result.echo).toBe("ok");
  });

  test("resets the in-flight connect promise after a failed connect", async () => {
    configurePipe({ pipeName: "\\\\.\\pipe\\gtasa_mcp_nonexistent_test_pipe", resolvePid: null, pollState: false });
    const first = await ensureConnected(150).catch((caught: unknown) => caught);
    expect(first instanceof Error).toBe(true);
    const second = await ensureConnected(150).catch((caught: unknown) => caught);
    expect(second instanceof Error).toBe(true);
  });
});
