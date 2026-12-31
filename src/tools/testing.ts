import { z } from "zod";
import type { McpServer } from "@modelcontextprotocol/sdk/server/mcp.js";
import { existsSync, readFileSync } from "node:fs";
import { resolve } from "node:path";
import type { Config } from "../config.ts";
import { addEvent, ensureSession, setActiveModName, writeSummary, writeVerboseLog } from "../session.ts";
import { BridgeError, send, touchActivity } from "../pipe.ts";
import * as proc from "../process.ts";
import { captureFrame } from "./game.ts";
import { startRecording, stopRecording, type VideoFormat } from "../video.ts";

// Keep one JSON-RPC response under the ~8 MB stdio message limit on Windows;
// screenshots beyond the budget still save to the session and return their paths.
const MAX_INLINE_IMAGE_BASE64 = 6_000_000;

const scalarSchema = z.union([z.string(), z.number(), z.boolean(), z.null()]);

const conditionSchema = z.object({
  path: z.string().min(1),
  op: z.enum(["eq", "ne", "gt", "gte", "lt", "lte", "exists", "truthy", "falsy"]).optional(),
  value: z.union([z.string(), z.number(), z.boolean(), z.null()]).optional(),
  handle: z.number().int().optional(),
  pluginName: z.string().optional(),
  statId: z.number().int().min(0).max(350).optional(),
});

const stepSchema = z.discriminatedUnion("action", [
  z.object({
    action: z.literal("command"),
    cmd: z.string().min(1),
    params: z.record(z.string(), scalarSchema).optional(),
    timeoutMs: z.number().int().min(1).max(120000).optional(),
  }),
  z.object({ action: z.literal("assert_state"), condition: conditionSchema }),
  z.object({ action: z.literal("wait_until"), condition: conditionSchema, timeoutMs: z.number().int().min(1).max(120000).optional() }),
  z.object({ action: z.literal("wait_frames"), frames: z.number().int().min(1).max(3600) }),
  z.object({ action: z.literal("step_frames"), frames: z.number().int().min(1).max(3600) }),
  z.object({ action: z.literal("screenshot"), label: z.string().optional() }),
  z.object({
    action: z.literal("record"),
    maxFrames: z.number().int().min(1).max(36000).optional(),
    fps: z.number().int().min(1).max(120).optional(),
  }),
  z.object({ action: z.literal("stop_record"), format: z.enum(["auto", "mp4", "gif", "skip"]).optional() }),
  z.object({ action: z.literal("save_load"), slot: z.number().int().min(0).max(7) }),
  z.object({ action: z.literal("plugin_load"), path: z.string().min(1) }),
  z.object({ action: z.literal("plugin_reload"), pluginName: z.string().optional(), path: z.string().optional() }),
  z.object({ action: z.literal("plugin_unload"), pluginName: z.string().min(1) }),
  z.object({ action: z.literal("key_tap"), keyCode: z.number().int().min(1).max(255), frames: z.number().int().min(1).max(600).optional() }),
  z.object({
    action: z.literal("pad_input"),
    frames: z.number().int().min(1).max(600),
    leftStickX: z.number().int().min(-128).max(128).optional(),
    leftStickY: z.number().int().min(-128).max(128).optional(),
    rightStickX: z.number().int().min(-128).max(128).optional(),
    rightStickY: z.number().int().min(-128).max(128).optional(),
    buttons: z.array(z.enum(["l1", "l2", "r1", "r2", "up", "down", "left", "right", "start", "select", "square", "triangle", "cross", "circle", "l3", "r3"])).optional(),
  }),
  z.object({ action: z.literal("call_function"), name: z.string().min(1), args: z.array(z.union([z.number(), z.boolean()])).optional() }),
  z.object({
    action: z.literal("expect_error"),
    cmd: z.string().min(1),
    params: z.record(z.string(), scalarSchema).optional(),
    code: z.string().min(1),
    timeoutMs: z.number().int().min(1).max(120000).optional(),
  }),
]);

const scenarioSchema = z.object({
  name: z.string().min(1),
  description: z.string().optional(),
  setup: z.array(stepSchema).optional(),
  steps: z.array(stepSchema),
  cleanup: z.array(stepSchema).optional(),
});

type ScenarioStep = z.infer<typeof stepSchema>;
type Scenario = z.infer<typeof scenarioSchema>;

type StepResult = {
  phase: "setup" | "steps" | "cleanup";
  index: number;
  action: string;
  passed: boolean;
  details?: unknown;
  error?: { code: string; message: string };
};

function errorPayload(error: unknown): { code: string; message: string; details?: unknown } {
  if (error instanceof BridgeError) return { code: error.code, message: error.message, details: error.details };
  return { code: "INTERNAL", message: error instanceof Error ? error.message : String(error) };
}

function textResult(value: unknown) {
  return { content: [{ type: "text" as const, text: JSON.stringify(value, null, 2) }] };
}

function failureResult(error: unknown) {
  return {
    isError: true,
    content: [{
      type: "text" as const,
      text: JSON.stringify({ ok: false, ...errorPayload(error) }, null, 2),
    }],
  };
}

async function waitForLoadedGame(slot: number): Promise<Record<string, unknown>> {
  const before = await send<{ events: Array<{ event: string }> }>("lifecycle_get", { clear: false });
  const reInitsBefore = before.events.filter((event) => event.event === "reInitGame").length;
  const requested = await send<Record<string, unknown>>("save_load", { slot }, 15000);
  const deadline = Date.now() + 30000;
  let sawReload = false;
  let lastScene = "";
  while (Date.now() < deadline) {
    const life = await send<{ events: Array<{ event: string }> }>("lifecycle_get", { clear: false }, 2000);
    const reInitsNow = life.events.filter((event) => event.event === "reInitGame").length;
    if (reInitsNow > reInitsBefore) sawReload = true;
    const state = await send<{ scene: string; playerReady: boolean }>("game_state", {}, 1500);
    lastScene = state.scene;
    if (sawReload && state.scene === "in_game" && state.playerReady) {
      await send("wait_frames", { frames: 2 }, 15000);
      return { ...requested, loaded: true, scene: state.scene, reloadEvents: reInitsNow };
    }
    await Bun.sleep(100);
  }
  throw new BridgeError("TIMEOUT", `save_load did not complete (reInitObserved=${sawReload}, last scene: ${lastScene})`);
}

async function executeStep(
  cfg: Config,
  phase: "setup" | "steps" | "cleanup",
  index: number,
  step: ScenarioStep,
  screenshots: string[],
  images: Array<{ type: "image"; data: string; mimeType: string }>,
  imageBudget: { remaining: number; omitted: number },
  inlineImages: boolean
): Promise<StepResult> {
  try {
    let details: unknown = null;
    switch (step.action) {
      case "command":
        details = await send(step.cmd, step.params ?? {}, step.timeoutMs ?? 20000);
        break;
      case "assert_state": {
        const result = await send<{ passed: boolean }>("assert_state", step.condition);
        details = result;
        if (!result.passed) {
          return { phase, index, action: step.action, passed: false, details, error: { code: "ASSERTION_FAILED", message: "state assertion failed" } };
        }
        break;
      }
      case "wait_until": {
        const timeoutMs = step.timeoutMs ?? 10000;
        details = await send("wait_until", { ...step.condition, timeoutMs }, timeoutMs + 5000);
        break;
      }
      case "wait_frames":
      case "step_frames":
        details = await send(step.action, { frames: step.frames }, Math.max(20000, step.frames * 250));
        break;
      case "screenshot": {
        const parsed = await captureFrame(cfg, step.label);
        let shotPath = "";
        let inlined = false;
        for (const block of parsed.content) {
          if (block.type === "image") {
            if (inlineImages && block.data.length <= imageBudget.remaining) {
              imageBudget.remaining -= block.data.length;
              images.push(block);
              inlined = true;
            } else {
              imageBudget.omitted++;
            }
            continue;
          }
          const text = block.text;
          if (text.startsWith("{")) {
            const parsedText: unknown = JSON.parse(text);
            const info = z.object({ path: z.string().optional(), relative: z.string().optional() }).safeParse(parsedText);
            if (info.success && info.data.path) shotPath = info.data.path;
          } else if (text.startsWith("Screenshot failed")) {
            throw new BridgeError("CAPTURE_FAILED", text);
          }
        }
        if (shotPath) screenshots.push(shotPath);
        details = { path: shotPath || null, label: step.label ?? null, inlineImage: inlined };
        break;
      }
      case "record": {
        const started = await startRecording(cfg, { maxFrames: step.maxFrames ?? 3600, fps: step.fps ?? 60 });
        if (!started.ok) throw new BridgeError("RECORD_START_FAILED", started.error ?? "failed to start recording");
        details = started;
        break;
      }
      case "stop_record": {
        const stopped = await stopRecording(cfg, { format: (step.format ?? "auto") as VideoFormat });
        if (stopped.ok === false) {
          const code = typeof stopped.code === "string" ? stopped.code : "VIDEO_STOP_FAILED";
          const message = typeof stopped.message === "string" ? stopped.message : "failed to finalize recording";
          throw new BridgeError(code, message, stopped);
        }
        details = stopped;
        break;
      }
      case "save_load":
        details = await waitForLoadedGame(step.slot);
        break;
      case "plugin_load":
        details = await send("plugin_load", { path: step.path });
        break;
      case "plugin_reload":
        details = await send("plugin_reload", { pluginName: step.pluginName ?? "", path: step.path ?? step.pluginName ?? "" });
        break;
      case "plugin_unload":
        details = await send("plugin_unload", { pluginName: step.pluginName });
        break;
      case "key_tap":
        details = await send("key_tap", { keyCode: step.keyCode, frames: step.frames ?? 2 });
        break;
      case "pad_input":
        details = await send("pad_input", {
          frames: step.frames,
          leftStickX: step.leftStickX,
          leftStickY: step.leftStickY,
          rightStickX: step.rightStickX,
          rightStickY: step.rightStickY,
          buttons: step.buttons,
        });
        break;
      case "call_function":
        details = await send("call_function", { name: step.name, args: step.args ?? [] });
        break;
      case "expect_error": {
        try {
          const unexpected = await send(step.cmd, step.params ?? {}, step.timeoutMs ?? 20000);
          return {
            phase, index, action: step.action, passed: false,
            error: { code: "EXPECTED_ERROR_NOT_RAISED", message: `expected ${step.code} but command succeeded` },
            details: { unexpected },
          };
        } catch (error) {
          if (!(error instanceof BridgeError)) throw error;
          if (error.code !== step.code) {
            return {
              phase, index, action: step.action, passed: false,
              error: { code: "WRONG_ERROR_CODE", message: `expected ${step.code}, got ${error.code}` },
              details: errorPayload(error),
            };
          }
          details = { code: error.code, message: error.message };
        }
        break;
      }
    }
    return { phase, index, action: step.action, passed: true, details };
  } catch (error) {
    return { phase, index, action: step.action, passed: false, error: errorPayload(error) };
  }
}

function loadScenarios(file: string): Scenario[] {
  const candidates = [
    resolve(file),
    resolve(process.cwd(), "scenarios", file),
    resolve(process.cwd(), file),
  ];
  const found = candidates.find((candidate) => existsSync(candidate));
  if (!found) throw new BridgeError("BAD_ARGUMENT", `scenario file not found: ${file}`);
  const raw: unknown = JSON.parse(readFileSync(found, "utf8"));
  const parsed = z.union([scenarioSchema, z.array(scenarioSchema)]).parse(raw);
  return Array.isArray(parsed) ? parsed : [parsed];
}

export function registerTestingTools(server: McpServer, cfg: Config) {
  server.tool(
    "pad_input",
    "Hold virtual gamepad sticks/buttons for N frames. Input is written into CPad::NewState after UpdatePads, independent of keyboard/mouse.",
    {
      frames: z.number().int().min(1).max(600).describe("Frames to hold the input"),
      leftStickX: z.number().int().min(-128).max(128).optional().describe("Left stick X (-128..128)"),
      leftStickY: z.number().int().min(-128).max(128).optional().describe("Left stick Y (-128 forward..128 back)"),
      rightStickX: z.number().int().min(-128).max(128).optional().describe("Right stick X"),
      rightStickY: z.number().int().min(-128).max(128).optional().describe("Right stick Y"),
      buttons: z.array(z.enum(["l1", "l2", "r1", "r2", "up", "down", "left", "right", "start", "select", "square", "triangle", "cross", "circle", "l3", "r3"])).optional().describe("Buttons held down"),
    },
    async (params) => {
      try {
        return textResult(await send("pad_input", params));
      } catch (error) {
        return failureResult(error);
      }
    }
  );

  server.tool(
    "frame_capture",
    "Capture a frame including HUD from the D3D9 back buffer (device-lost handled) and return image content plus metadata.",
    {},
    async () => captureFrame(cfg)
  );

  server.tool(
    "save_load",
    "Load a save slot using the game's full restart/load sequence and wait until gameplay resumes.",
    {
      slot: z.number().int().min(0).max(7).describe("Save slot index (0..7, corresponding to GTASAsf1.b..GTASAsf8.b)"),
    },
    async ({ slot }) => {
      try {
        return textResult(await waitForLoadedGame(slot));
      } catch (error) {
        return failureResult(error);
      }
    }
  );

  server.tool(
    "wait_until",
    "Wait on the game thread until a state condition matches or timeout expires. Checks fields such as player.health, player.inVehicle, vehicle.speed, ped.alive, plugin.hit.<counter>.",
    conditionSchema.extend({
      timeoutMs: z.number().int().min(0).max(120000).optional().describe("Timeout in ms (default 5000)"),
    }).shape,
    async (params) => {
      try {
        const timeoutMs = params.timeoutMs ?? 5000;
        return textResult(await send("wait_until", { ...params, timeoutMs }, timeoutMs + 5000));
      } catch (error) {
        return failureResult(error);
      }
    }
  );

  server.tool(
    "assert_state",
    "Evaluate a state condition once on the game thread and return passed/actual. Compares player/vehicle/ped/world/stat/plugin values.",
    conditionSchema.shape,
    async (params) => {
      try {
        return textResult(await send("assert_state", params));
      } catch (error) {
        return failureResult(error);
      }
    }
  );

  server.tool(
    "lifecycle_watch",
    "Read lifecycle events recorded by the bridge (initGame, reInitGame, initRw, shutdownRw, d3dLost, d3dReset) during a plugin test; optionally clear after reading.",
    {
      clear: z.boolean().optional().describe("Clear the recorded events after reading (default false)"),
    },
    async ({ clear }) => {
      try {
        return textResult(await send("lifecycle_get", { clear: clear ?? false }));
      } catch (error) {
        return failureResult(error);
      }
    }
  );

  server.tool(
    "hook_inspect",
    "Show owning module, current bytes, original on-disk bytes, byte diff, jump target/module and manifest claims for an address.",
    {
      address: z.number().int().min(0x10000).describe("Target address (e.g. 0x541DD0)"),
      size: z.number().int().min(1).max(64).optional().describe("Bytes to inspect (default 16)"),
    },
    async ({ address, size }) => {
      try {
        return textResult(await send("hook_inspect", { address, size: size ?? 16 }));
      } catch (error) {
        return failureResult(error);
      }
    }
  );

  server.tool(
    "conflict_check",
    "Report overlapping patch claims across loaded plugin manifests and the bridge itself; optionally inspect addresses for conflicts.",
    {
      addresses: z.array(z.number().int().min(0x10000)).optional().describe("Extra addresses to inspect for byte conflicts"),
    },
    async ({ addresses }) => {
      try {
        return textResult(await send("conflict_check", { addresses: addresses ?? [] }));
      } catch (error) {
        return failureResult(error);
      }
    }
  );

  server.tool(
    "call_function",
    "Call a game function listed in the bridge's verified signature registry on the game thread. Never accepts an arbitrary address/signature. Use list=true to enumerate the registry.",
    {
      name: z.string().optional().describe("Registered function name, e.g. CStats::GetStatValue"),
      args: z.array(z.union([z.number(), z.boolean()])).optional().describe("Typed arguments matching the registered signature"),
      list: z.boolean().optional().describe("List the registry instead of calling"),
    },
    async ({ name, args, list }) => {
      try {
        if (list) {
          const info = await send<{ functions: unknown[] }>("bridge_info");
          return textResult({ functions: info.functions });
        }
        if (!name) throw new BridgeError("BAD_ARGUMENT", "name is required unless list=true");
        return textResult(await send("call_function", { name, args: args ?? [] }));
      } catch (error) {
        return failureResult(error);
      }
    }
  );

  server.tool(
    "plugin_test_status",
    "Read the structured test-header status from a loaded plugin (manifest patches, hit counters, assertions, log with truncation flag); optionally reset counters/log first.",
    {
      pluginName: z.string().min(1).describe("Module filename e.g. 'myplugin.asi'"),
      reset: z.boolean().optional().describe("Call GtaMcpTestReset before reading (default false)"),
    },
    async ({ pluginName, reset }) => {
      try {
        return textResult(await send("plugin_test_status", { pluginName, reset: reset ?? false }));
      } catch (error) {
        return failureResult(error);
      }
    }
  );

  server.tool(
    "crash_report",
    "Return the last bridge crash report (faulting module, address, dump path) and whether the game process is still running.",
    {},
    async () => {
      touchActivity();
      const pid = await proc.findGamePid(cfg);
      const crash = proc.readCrashReport(cfg);
      return textResult({
        running: pid !== null,
        pid,
        reportExists: crash.exists,
        reportPath: crash.reportPath,
        report: crash.report,
        dumpPath: crash.report?.dumpPath ?? null,
      });
    }
  );

  server.tool(
    "run_tests",
    "Run one or more declarative scenarios (setup/actions/assertions/cleanup) against the game. Returns pass/fail per scenario, step logs, screenshot paths and crash dump path.",
    {
      file: z.string().optional().describe("Scenario JSON file path (relative to scenarios/ or absolute)"),
      scenarios: z.array(z.unknown()).optional().describe("Inline scenario array (validated against the scenario schema)"),
      stopOnFailure: z.boolean().optional().describe("Stop after the first failing scenario (default false)"),
      modName: z.string().optional().describe("Mod name for the session folder (defaults to the last loaded plugin name, then 'adhoc')"),
      inlineImages: z.boolean().optional().describe("Return screenshot images inline (default true, capped by a byte budget); false returns paths only"),
    },
    async ({ file, scenarios, stopOnFailure, modName, inlineImages }) => {
      try {
        if (!file && !scenarios) throw new BridgeError("BAD_ARGUMENT", "provide file or scenarios");
        const list = file ? loadScenarios(file) : z.array(scenarioSchema).parse(scenarios);
        if (modName) setActiveModName(modName);
        const session = ensureSession(cfg, modName);
        const clipsBeforeRun = session.clips.length;
        const includeInlineImages = inlineImages ?? true;
        const imageBudget = { remaining: includeInlineImages ? MAX_INLINE_IMAGE_BASE64 : 0, omitted: 0 };
        const runStartedAt = new Date().toISOString();
        const runStartedMs = Date.now();
        const results: Array<Record<string, unknown>> = [];
        const allScreenshots: string[] = [];
        const allImages: Array<{ type: "image"; data: string; mimeType: string }> = [];
        let overallPassed = true;
        let crashReport: unknown = null;
        addEvent(session, `run_tests started (${list.length} scenario${list.length === 1 ? "" : "s"}${file ? `, file=${file}` : ""})`);

        for (const scenario of list) {
          const stepResults: StepResult[] = [];
          const screenshots: string[] = [];
          const images: Array<{ type: "image"; data: string; mimeType: string }> = [];
          let scenarioPassed = true;

          const runPhase = async (phase: "setup" | "steps" | "cleanup", steps: ScenarioStep[]) => {
            for (let i = 0; i < steps.length; i++) {
              const step = steps[i];
              if (!step) continue;
              const result = await executeStep(cfg, phase, i, step, screenshots, images, imageBudget, includeInlineImages);
              stepResults.push(result);
              if (!result.passed) {
                scenarioPassed = false;
                if (phase === "steps") break;
              }
            }
          };

          try {
            await runPhase("setup", scenario.setup ?? []);
            if (scenarioPassed) await runPhase("steps", scenario.steps);
          } catch (error) {
            scenarioPassed = false;
            stepResults.push({
              phase: "steps", index: -1, action: "exception", passed: false,
              error: errorPayload(error),
            });
          } finally {
            if (scenario.cleanup && scenario.cleanup.length > 0) {
              for (let i = 0; i < scenario.cleanup.length; i++) {
                const step = scenario.cleanup[i];
                if (!step) continue;
                const result = await executeStep(cfg, "cleanup", i, step, screenshots, images, imageBudget, includeInlineImages);
                stepResults.push(result);
                if (!result.passed) scenarioPassed = false;
              }
            }
          }

          const crash = proc.readCrashReport(cfg);
          const crashed = stepResults.some((r) => r.error?.code === "GAME_CRASHED");
          if (crashed) {
            scenarioPassed = false;
            crashReport = crash.report ? { ...crash.report, reportPath: crash.reportPath } : { reportPath: crash.reportPath, exists: crash.exists };
          }

          allScreenshots.push(...screenshots);
          allImages.push(...images);
          overallPassed = overallPassed && scenarioPassed;
          results.push({
            name: scenario.name,
            passed: scenarioPassed,
            steps: stepResults,
            screenshots,
            ...(crashReport && crashed ? { crashReport } : {}),
          });
          if (!scenarioPassed && stopOnFailure) break;
        }

        const runFinishedAt = new Date().toISOString();
        const scenarioLines: string[] = [];
        for (const result of results) {
          const name = typeof result.name === "string" ? result.name : "scenario";
          const passed = result.passed === true;
          scenarioLines.push(`### \`${name}\` - ${passed ? "PASS" : "FAIL"}`, "");
          const steps = Array.isArray(result.steps) ? result.steps as StepResult[] : [];
          if (steps.length === 0) scenarioLines.push("- no steps");
          for (const step of steps) {
            const status = step.passed ? "pass" : `FAIL${step.error ? ` (${step.error.code}: ${step.error.message})` : ""}`;
            let detail = "";
            if (step.details !== null && step.details !== undefined) {
              const serialized = JSON.stringify(step.details);
              if (serialized.length <= 300) detail = ` - \`${serialized}\``;
            }
            scenarioLines.push(`- ${step.phase}[${step.index}] \`${step.action}\` - ${status}${detail}`);
          }
          scenarioLines.push("");
        }
        const failedCount = results.filter((result) => result.passed !== true).length;
        session.runSummary = [
          `## Test run - ${overallPassed ? "PASS" : "FAIL"}`,
          "",
          `- Started: ${runStartedAt}`,
          `- Finished: ${runFinishedAt} (${Date.now() - runStartedMs} ms)`,
          `- Scenarios: ${results.length} total, ${results.length - failedCount} passed, ${failedCount} failed`,
          `- Screenshots: ${allScreenshots.length}`,
          `- Clips: ${session.clips.length - clipsBeforeRun}`,
          ...(crashReport ? [`- Crash report: \`${JSON.stringify(crashReport)}\``] : []),
          "",
          ...scenarioLines,
        ].join("\n");
        addEvent(session, `run_tests finished: ${overallPassed ? "PASS" : "FAIL"} (${results.length - failedCount}/${results.length} passed)`);
        writeSummary(session);
        writeVerboseLog(session);

        return {
          content: [
            ...allImages,
            {
              type: "text" as const,
              text: JSON.stringify({
                passed: overallPassed,
                results,
                screenshots: allScreenshots,
                omittedInlineImages: imageBudget.omitted,
                crashReport,
                session: {
                  root: session.root,
                  summaryPath: session.summaryPath,
                  verbosePath: session.verbosePath,
                  captures: session.captures,
                  clips: session.clips,
                },
              }, null, 2),
            },
          ],
        };
      } catch (error) {
        return failureResult(error);
      }
    }
  );
}
