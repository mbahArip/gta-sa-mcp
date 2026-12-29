/**
 * Config resolution: --gamePath CLI arg → GTASA_PATH env → Windows registry → error
 */

const REGISTRY_KEY = "HKLM\\SOFTWARE\\WOW6432Node\\Rockstar Games\\GTA San Andreas";
const REGISTRY_VALUE = "InstallFolder";

function parseCliArgs(): Record<string, string> {
  const result: Record<string, string> = {};
  for (const arg of process.argv.slice(2)) {
    const match = arg.match(/^--([a-zA-Z]+)=(.+)$/);
    if (match?.[1] && match[2]) result[match[1]] = match[2];
  }
  return result;
}

async function readRegistry(): Promise<string | null> {
  try {
    const proc = Bun.spawn(["reg", "query", REGISTRY_KEY, "/v", REGISTRY_VALUE], {
      stdout: "pipe",
      stderr: "ignore",
      stdin: "ignore",
    });
    const timer = setTimeout(() => proc.kill(), 5000);
    let out: string;
    try {
      out = await new Response(proc.stdout).text();
      await proc.exited;
    } finally {
      clearTimeout(timer);
    }
    if (proc.exitCode !== 0) return null;
    const match = out.match(/InstallFolder\s+REG_SZ\s+(.+)/);
    return match?.[1] ? match[1].trim() : null;
  } catch {
    return null;
  }
}

export type Config = {
  gamePath: string;
  pipeTimeout: number;
  headless: boolean;
  gamePid: number | null;
  idleKillMinutes: number;
  autoKill: boolean;
};

function parseGamePid(args: Record<string, string>): number | null {
  const raw = args["pid"] ?? process.env["GTASA_PID"];
  if (raw === undefined || raw === "") return null;
  const pid = Number(raw);
  return Number.isInteger(pid) && pid > 0 ? pid : null;
}

function parseHeadless(args: Record<string, string>): boolean {
  if (args["headless"] !== undefined) return args["headless"] !== "0" && args["headless"] !== "false";
  const env = process.env["GTASA_HEADLESS"];
  if (env === undefined) return true;
  return env !== "0" && env.toLowerCase() !== "false" && env !== "";
}

function parseAutoKill(args: Record<string, string>): boolean {
  const raw = args["autoKill"] ?? process.env["GTASA_AUTO_KILL"];
  if (raw === undefined || raw === "") return true;
  return raw !== "0" && raw.toLowerCase() !== "false";
}

function parseIdleKillMinutes(args: Record<string, string>): number {
  const raw = args["idleKillMinutes"] ?? process.env["GTASA_IDLE_KILL_MINUTES"];
  if (raw === undefined || raw === "") return 15;
  const value = Number.parseFloat(raw);
  return Number.isFinite(value) && value >= 0 ? value : 15;
}

export async function loadConfig(): Promise<Config> {
  const args = parseCliArgs();

  const gamePath =
    args["gamePath"] ??
    process.env["GTASA_PATH"] ??
    (await readRegistry()) ??
    null;

  if (!gamePath) {
    throw new Error(
      "GTA SA path not found. Provide --gamePath=<path>, set GTASA_PATH env, or install GTA SA to the default location."
    );
  }

  const rawPipeTimeout = process.env["GTASA_PIPE_TIMEOUT"];
  const parsedPipeTimeout = rawPipeTimeout === undefined ? Number.NaN : Number.parseInt(rawPipeTimeout, 10);

  return {
    gamePath: gamePath.replace(/\\/g, "/").replace(/\/$/, ""),
    pipeTimeout: Number.isFinite(parsedPipeTimeout) && parsedPipeTimeout > 0 ? parsedPipeTimeout : 5000,
    headless: parseHeadless(args),
    gamePid: parseGamePid(args),
    idleKillMinutes: parseIdleKillMinutes(args),
    autoKill: parseAutoKill(args),
  };
}
