/**
 * Named pipe client talking to debug_bridge.asi inside GTA SA.
 * Protocol v2: newline-delimited JSON.
 *   -> {"v":2,"id":N,"cmd":"...","params":{...}}
 *   <- {"v":2,"id":N,"ok":true,"data":...}
 *   <- {"v":2,"id":N,"ok":false,"error":{"code":"...","message":"..."}}
 */

import { connect } from "node:net";
import { z } from "zod";

const wireErrorSchema = z.union([
  z.object({
    code: z.string(),
    message: z.string(),
    details: z.unknown().optional(),
  }),
  z.string(),
]);

const wireResponseSchema = z.object({
  v: z.number().optional(),
  id: z.number().int(),
  ok: z.boolean(),
  data: z.unknown().optional(),
  error: wireErrorSchema.optional(),
});

export type BridgeErrorCode =
  | "NOT_IN_GAME"
  | "BAD_ARGUMENT"
  | "BAD_HANDLE"
  | "BAD_ADDRESS"
  | "BAD_STATE"
  | "TIMEOUT"
  | "GAME_CRASHED"
  | "DISCONNECTED"
  | "NOT_FOUND"
  | "UNKNOWN_COMMAND"
  | "UNKNOWN_FUNCTION"
  | "MODULE_NOT_LOADED"
  | "MODULE_STILL_LOADED"
  | "LOAD_FAILED"
  | "UNLOAD_FAILED"
  | "SAVE_INVALID"
  | "ANIM_BLOCK_NOT_FOUND"
  | "ANIM_BLOCK_NOT_LOADED"
  | "GAME_FAULT"
  | "DEVICE_LOST"
  | "CAPTURE_FAILED"
  | "CAPTURE_NOT_READY"
  | "PATCH_FAILED"
  | "BAD_JSON"
  | "INTERNAL";

export class BridgeError extends Error {
  readonly code: string;
  readonly details?: unknown;

  constructor(code: string, message: string, details?: unknown) {
    super(message);
    this.name = "BridgeError";
    this.code = code;
    this.details = details;
  }
}

const DEFAULT_TIMEOUT = 20000;
const PROTOCOL_VERSION = 2;
const MAX_BUFFER_BYTES = 1024 * 1024;
const WATCH_INTERVAL_MS = 2000;

type Pending = {
  resolve: (value: unknown) => void;
  reject: (error: Error) => void;
  tracked: boolean;
};

let _idCounter = 1;
const _pending = new Map<number, Pending>();
let _socket: ReturnType<typeof connect> | null = null;
let _buf = "";
let _connectPromise: Promise<void> | null = null;
let _pipeName: string | null = null;
let _resolvePid: (() => Promise<number | null>) | null = null;
let _pollState = true;
let _crashed = false;
let _connectionEpoch = 0;
let _watching = false;
let _monitorGame = false;
let _statePollInFlight = false;
let _lastActivityAt = Date.now();

export function touchActivity(): void {
  _lastActivityAt = Date.now();
}

export function getLastActivityAt(): number {
  return _lastActivityAt;
}

export function getPendingCount(): number {
  let count = 0;
  for (const pending of _pending.values()) {
    if (pending.tracked) count++;
  }
  return count;
}

export function pipeNameForPid(pid: number): string {
  return `\\\\.\\pipe\\gtasa_mcp_${pid}`;
}

export function configurePipe(options: {
  pipeName?: string | null;
  resolvePid?: (() => Promise<number | null>) | null;
  pollState?: boolean;
}): void {
  if (options.pipeName !== undefined) _pipeName = options.pipeName;
  if (options.resolvePid !== undefined) _resolvePid = options.resolvePid;
  if (options.pollState !== undefined) _pollState = options.pollState;
}

export function setPipeForPid(pid: number | null): void {
  const nextPipeName = pid === null ? null : pipeNameForPid(pid);
  if (nextPipeName !== _pipeName) {
    // Drop any socket bound to a previous game process so the next call reconnects to the new pipe.
    _connectionEpoch++;
    const sock = _socket;
    _socket = null;
    _connectPromise = null;
    _buf = "";
    rejectAll(new BridgeError("DISCONNECTED", "bridge target process changed"));
    sock?.destroy();
  }
  _pipeName = nextPipeName;
  _monitorGame = pid !== null;
  _crashed = false;
}

async function resolvePipeName(): Promise<string> {
  if (_crashed) {
    throw new BridgeError("GAME_CRASHED", "GTA SA process is no longer running; call crash_report");
  }
  if (_pipeName) return _pipeName;
  if (_resolvePid) {
    const pid = await _resolvePid();
    if (pid !== null) {
      _pipeName = pipeNameForPid(pid);
      return _pipeName;
    }
  }
  throw new BridgeError("NOT_IN_GAME", "GTA SA process not found; launch the game first");
}

function parseResponse(line: string): void {
  let raw: unknown;
  try {
    raw = JSON.parse(line);
  } catch {
    return; // malformed line: ignore rather than corrupting pending state
  }
  const parsed = wireResponseSchema.safeParse(raw);
  if (!parsed.success) return;
  const msg = parsed.data;
  const pending = _pending.get(msg.id);
  if (!pending) return;
  _pending.delete(msg.id);
  if (msg.ok) {
    pending.resolve(msg.data ?? null);
    return;
  }
  if (typeof msg.error === "string") {
    pending.reject(new BridgeError("INTERNAL", msg.error));
  } else if (msg.error) {
    pending.reject(new BridgeError(msg.error.code, msg.error.message, msg.error.details));
  } else {
    pending.reject(new BridgeError("INTERNAL", "bridge returned ok=false without an error"));
  }
}

function onData(chunk: Buffer): void {
  _buf += chunk.toString("utf8");
  if (_buf.length > MAX_BUFFER_BYTES) {
    _buf = "";
    const sock = _socket;
    _socket = null;
    _connectPromise = null;
    rejectAll(new BridgeError("INTERNAL", "bridge response exceeded 1 MiB buffer limit"));
    sock?.destroy();
    return;
  }
  const lines = _buf.split("\n");
  _buf = lines.pop() ?? "";
  for (const line of lines) {
    if (!line.trim()) continue;
    parseResponse(line);
  }
}

function rejectAll(error: Error): void {
  for (const [, pending] of _pending) pending.reject(error);
  _pending.clear();
}

function onClose(sock: ReturnType<typeof connect>): void {
  if (_socket !== sock) return;
  _socket = null;
  _connectPromise = null;
  _buf = "";
  const error = _crashed
    ? new BridgeError("GAME_CRASHED", "GTA SA process exited or crashed; call crash_report")
    : new BridgeError("DISCONNECTED", "bridge pipe disconnected");
  rejectAll(error);
}

export function isConnected(): boolean {
  return _socket !== null && !_socket.destroyed;
}

export function ensureConnected(timeoutMs = DEFAULT_TIMEOUT): Promise<void> {
  if (isConnected()) return Promise.resolve();
  if (_connectPromise) return _connectPromise;

  const attempt = (async () => {
    const pipeName = await resolvePipeName();
    if (isConnected()) return;
    const epoch = _connectionEpoch;

    await new Promise<void>((resolve, reject) => {
      const sock = connect(pipeName);
      let settled = false;
      const timer = setTimeout(() => {
        if (settled) return;
        settled = true;
        sock.destroy();
        reject(new BridgeError("TIMEOUT", `pipe connect timeout after ${timeoutMs}ms — is debug_bridge.asi loaded?`));
      }, timeoutMs);

      sock.once("connect", () => {
        if (settled) return;
        settled = true;
        clearTimeout(timer);
        if (epoch !== _connectionEpoch) {
          sock.destroy();
          reject(new BridgeError("DISCONNECTED", "client disconnected while connecting"));
          return;
        }
        _socket = sock;
        _crashed = false;
        _monitorGame = true;
        sock.on("data", onData);
        sock.once("close", () => onClose(sock));
        resolve();
      });

      sock.once("error", (error) => {
        if (!settled) {
          settled = true;
          clearTimeout(timer);
          reject(new BridgeError("NOT_IN_GAME", `Pipe connect failed: ${error.message}`));
          return;
        }
        if (_socket === sock) {
          _socket = null;
          _connectPromise = null;
        }
        rejectAll(new BridgeError("DISCONNECTED", `bridge pipe error: ${error.message}`));
        sock.destroy();
      });
    });
  })();

  _connectPromise = attempt;
  attempt.catch(() => {
    if (_connectPromise === attempt) _connectPromise = null;
  });
  return attempt;
}

export function disconnect(): void {
  _connectionEpoch++;
  _monitorGame = false;
  const sock = _socket;
  _socket = null;
  _connectPromise = null;
  _buf = "";
  rejectAll(new BridgeError("DISCONNECTED", "client disconnected"));
  sock?.destroy();
}

// Process watcher: a dead game process maps pending/future calls to
// GAME_CRASHED instead of a generic pipe disconnect.
const _watchTimer = setInterval(async () => {
  if (!_resolvePid || _watching) return;
  if (!isConnected() && !_connectPromise && !_monitorGame) return;
  _watching = true;
  try {
    const pid = await _resolvePid().catch(() => null);
    if (pid !== null) return;
    _monitorGame = false;
    _crashed = true;
    const sock = _socket;
    _socket = null;
    _connectPromise = null;
    rejectAll(new BridgeError("GAME_CRASHED", "GTA SA process is no longer running; call crash_report"));
    sock?.destroy();
  } finally {
    _watching = false;
  }
}, WATCH_INTERVAL_MS);
if (typeof _watchTimer.unref === "function") _watchTimer.unref();

// ---- background game-state cache ------------------------------------------

export type GameStateData = {
  scene: string;
  menuVisible: boolean;
  playerReady: boolean;
  cutsceneActive?: boolean;
  headless?: boolean;
};

let _cachedState: { data: GameStateData; at: number } | null = null;

const _statePollTimer = setInterval(async () => {
  if (!_pollState || !isConnected()) {
    _cachedState = null;
    return;
  }
  if (_statePollInFlight) return;
  _statePollInFlight = true;
  try {
    const data = await send<GameStateData>("game_state", {}, 2000, true);
    _cachedState = { data, at: Date.now() };
  } catch {
    _cachedState = null;
  } finally {
    _statePollInFlight = false;
  }
}, 100);
if (typeof _statePollTimer.unref === "function") _statePollTimer.unref();

export function getCachedGameState(maxAgeMs = 1000): (GameStateData & { ageMs: number }) | null {
  if (!_cachedState) return null;
  const ageMs = Date.now() - _cachedState.at;
  if (ageMs > maxAgeMs) return null;
  return { ..._cachedState.data, ageMs };
}

export async function send<T = unknown>(
  cmd: string,
  params: Record<string, unknown> = {},
  timeoutMs = DEFAULT_TIMEOUT,
  internal = false
): Promise<T> {
  if (!internal) touchActivity();
  await ensureConnected(timeoutMs);

  const id = _idCounter++;
  const msg = JSON.stringify({ v: PROTOCOL_VERSION, id, cmd, params }) + "\n";

  return new Promise<T>((resolve, reject) => {
    const timer = setTimeout(() => {
      _pending.delete(id);
      reject(new BridgeError("TIMEOUT", `Command '${cmd}' timed out after ${timeoutMs}ms`));
    }, timeoutMs);

    _pending.set(id, {
      tracked: !internal,
      resolve: (value) => {
        clearTimeout(timer);
        resolve(value as T);
      },
      reject: (error) => {
        clearTimeout(timer);
        reject(error);
      },
    });

    if (!_socket || _socket.destroyed) {
      clearTimeout(timer);
      _pending.delete(id);
      reject(new BridgeError("DISCONNECTED", "bridge socket is not connected"));
      return;
    }
    try {
      _socket.write(msg);
    } catch (error) {
      clearTimeout(timer);
      _pending.delete(id);
      reject(new BridgeError("DISCONNECTED", `failed to write to bridge pipe: ${error instanceof Error ? error.message : String(error)}`));
    }
  });
}
