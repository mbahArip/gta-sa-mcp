import { afterEach, describe, expect, test } from "bun:test";
import { startFakeBridge, type FakeHandler } from "../src/fake-bridge.ts";
import { BridgeError, configurePipe, disconnect, ensureConnected, send } from "../src/pipe.ts";

type FakeBridge = Awaited<ReturnType<typeof startFakeBridge>>;
let bridge: FakeBridge | null = null;

async function connect(handlers?: Record<string, FakeHandler>): Promise<FakeBridge> {
  bridge = await startFakeBridge({ handlers });
  configurePipe({ pipeName: bridge.pipeName, resolvePid: null, pollState: false });
  return bridge;
}

afterEach(async () => {
  disconnect();
  if (bridge) await bridge.close();
  bridge = null;
  configurePipe({ pipeName: null });
});

describe("pipe client protocol", () => {
  test("round-trips structured params and control characters", async () => {
    await connect();
    const text = "quote \" backslash \\ newline\n carriage\r tab\t nul\u0000 end";
    const result = await send<{ echo: string; nested: { text: string } }>("test_echo", { text });
    expect(result.echo).toBe(text);
    expect(result.nested.text).toBe(text);
  });

  test("uses protocol v2 params object on the wire", async () => {
    let rawWire = "";
    await connect({
      capture_wire: (_params: Record<string, unknown>, raw: string) => {
        rawWire = raw;
        return { ok: true };
      },
    });
    await send("capture_wire", { value: 42 });
    const parsed = JSON.parse(rawWire) as { v: number; id: number; cmd: string; params: { value: number } };
    expect(parsed.v).toBe(2);
    expect(parsed.cmd).toBe("capture_wire");
    expect(parsed.params.value).toBe(42);
  });

  test("maps structured bridge errors", async () => {
    await connect();
    const error = await send("test_error").catch((caught: unknown) => caught);
    expect(error).toBeInstanceOf(BridgeError);
    const bridgeError = error as BridgeError;
    expect(bridgeError.code).toBe("BAD_HANDLE");
    expect(bridgeError.message).toBe("synthetic failure");
    expect(bridgeError.details).toEqual({ handle: 999 });
  });

  test("reports unknown commands", async () => {
    await connect();
    const error = await send("does_not_exist").catch((caught: unknown) => caught);
    expect(error).toBeInstanceOf(BridgeError);
    expect((error as BridgeError).code).toBe("UNKNOWN_COMMAND");
  });

  test("rejects slow commands with TIMEOUT", async () => {
    await connect();
    const error = await send("test_hang", {}, 80).catch((caught: unknown) => caught);
    expect(error).toBeInstanceOf(BridgeError);
    expect((error as BridgeError).code).toBe("TIMEOUT");
  });

  test("rejects pending calls when the bridge disconnects", async () => {
    await connect();
    const pending = send("test_disconnect", {}, 2000).catch((caught: unknown) => caught);
    const error = await pending;
    expect(error).toBeInstanceOf(BridgeError);
    expect((error as BridgeError).code).toBe("DISCONNECTED");
  });

  test("rejects all pending calls on disconnect", async () => {
    await connect();
    await ensureConnected();
    const first = send("test_hang", {}, 5000).catch((caught: unknown) => caught);
    const second = send("test_hang", {}, 5000).catch((caught: unknown) => caught);
    disconnect();
    const errors = await Promise.all([first, second]);
    for (const error of errors) {
      expect(error).toBeInstanceOf(BridgeError);
      expect((error as BridgeError).code).toBe("DISCONNECTED");
    }
  });

  test("rejects responses that exceed the buffer limit", async () => {
    await connect({
      huge_response: () => "x".repeat(2 * 1024 * 1024),
    });
    const error = await send("huge_response", {}, 5000).catch((caught: unknown) => caught);
    expect(error).toBeInstanceOf(BridgeError);
    expect((error as BridgeError).message).toContain("buffer limit");
  });
});
