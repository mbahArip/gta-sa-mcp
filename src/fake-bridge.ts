// In-process fake bridge: same newline-delimited v2 pipe protocol as
// debug_bridge.asi, so the TypeScript client and tool tests run in CI without GTA SA.
import { createServer, type Server, type Socket } from "node:net";

export type FakeHandler = (params: Record<string, unknown>, raw: string) => unknown | Promise<unknown>;

let fakeCounter = 0;

export async function startFakeBridge(options: { handlers?: Record<string, FakeHandler> } = {}): Promise<{
  pipeName: string;
  close: () => Promise<void>;
}> {
  const pipeName = `\\\\.\\pipe\\gtasa_mcp_fake_${process.pid}_${fakeCounter++}`;
  const sockets = new Set<Socket>();

  const handlers: Record<string, FakeHandler> = {
    game_state: () => ({
      scene: "in_game",
      menuVisible: false,
      playerReady: true,
      cutsceneActive: false,
      headless: true,
    }),
    player_get: () => ({
      x: 1, y: 2, z: 3, health: 100, armour: 0, inVehicle: false, vehicleHandle: -1,
    }),
    test_echo: (params) => ({ echo: params.text ?? null, nested: params }),
    test_hang: () => new Promise(() => {}),
    test_disconnect: () => {
      throw new FakeDisconnectError();
    },
    test_error: () => {
      throw Object.assign(new Error("synthetic failure"), { code: "BAD_HANDLE", details: { handle: 999 } });
    },
    ...options.handlers,
  };

  const server: Server = createServer((socket) => {
    sockets.add(socket);
    socket.on("close", () => sockets.delete(socket));
    let buffer = "";
    socket.on("data", async (chunk) => {
      buffer += chunk.toString("utf8");
      const lines = buffer.split("\n");
      buffer = lines.pop() ?? "";
      for (const line of lines) {
        if (!line.trim()) continue;
        await handleLine(socket, line);
      }
    });
  });

  async function handleLine(socket: Socket, line: string): Promise<void> {
    let request: {
      v?: number;
      id?: unknown;
      cmd?: unknown;
      params?: unknown;
      [key: string]: unknown;
    };
    try {
      request = JSON.parse(line);
    } catch {
      socket.write(JSON.stringify({ v: 2, id: 0, ok: false, error: { code: "BAD_JSON", message: "invalid json" } }) + "\n");
      return;
    }
    if (!request || typeof request !== "object" || typeof request.id !== "number" || typeof request.cmd !== "string") {
      socket.write(JSON.stringify({ v: 2, id: 0, ok: false, error: { code: "BAD_ARGUMENT", message: "id/cmd required" } }) + "\n");
      return;
    }
    const id = request.id;
    const params: Record<string, unknown> =
      request.params && typeof request.params === "object" && !Array.isArray(request.params)
        ? request.params as Record<string, unknown>
        : {};
    const handler = handlers[request.cmd];
    if (!handler) {
      socket.write(JSON.stringify({ v: 2, id, ok: false, error: { code: "UNKNOWN_COMMAND", message: `unknown command: ${request.cmd}` } }) + "\n");
      return;
    }
    try {
      const data = await handler(params, line);
      if (!socket.destroyed) socket.write(JSON.stringify({ v: 2, id, ok: true, data }) + "\n");
    } catch (error) {
      if (error instanceof FakeDisconnectError) {
        socket.destroy();
        return;
      }
      const code = error && typeof error === "object" && "code" in error ? String(error.code) : "INTERNAL";
      const message = error instanceof Error ? error.message : String(error);
      const details = error && typeof error === "object" && "details" in error ? error.details : undefined;
      if (!socket.destroyed) {
        socket.write(JSON.stringify({ v: 2, id, ok: false, error: { code, message, details } }) + "\n");
      }
    }
  }

  await new Promise<void>((resolve, reject) => {
    server.once("error", reject);
    server.listen(pipeName, () => resolve());
  });

  return {
    pipeName,
    close: () => new Promise<void>((resolve) => {
      for (const socket of sockets) socket.destroy();
      server.close(() => resolve());
    }),
  };
}

class FakeDisconnectError extends Error {}
