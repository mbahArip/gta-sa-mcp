import { z } from "zod";
import type { McpServer } from "@modelcontextprotocol/sdk/server/mcp.js";
import type { Config } from "../config.ts";
import { createSession, getCurrentSession, setActiveModName } from "../session.ts";
import { findFfmpeg, installFfmpeg, startRecording, stopRecording, videoStatus } from "../video.ts";
import { touchActivity } from "../pipe.ts";

function textResult(value: unknown) {
  return { content: [{ type: "text" as const, text: JSON.stringify(value, null, 2) }] };
}

const ffmpegChoiceSchema = z.enum(["install", "gif", "skip"]);

async function promptMissingFfmpeg(server: McpServer, cfg: Config, fallback: Record<string, unknown>): Promise<Record<string, unknown>> {
  const capabilities = server.server.getClientCapabilities();
  if (!capabilities?.elicitation) return fallback;
  let choice: z.infer<typeof ffmpegChoiceSchema>;
  try {
    const response = await server.server.elicitInput({
      message: "ffmpeg was not found to encode the clip; the captured frames are still on disk. What should I do?",
      requestedSchema: {
        type: "object",
        properties: {
          choice: {
            type: "string",
            title: "Missing ffmpeg",
            description: "Install ffmpeg via winget and encode MP4, fall back to GIF, or skip and delete the frames.",
            enum: ["install", "gif", "skip"],
            enumNames: [
              "Help install ffmpeg (winget), verify, then encode MP4",
              "Fallback to animated GIF (every 5th frame)",
              "Skip video and delete the temporary frames",
            ],
          },
        },
        required: ["choice"],
      },
    });
    if (response.action !== "accept") {
      return {
        ...fallback,
        prompted: true,
        userChoice: response.action,
        message: "The user dismissed the ffmpeg prompt; temporary frames were kept. Call video_stop again when ready.",
      };
    }
    const parsed = ffmpegChoiceSchema.safeParse(response.content?.["choice"]);
    if (!parsed.success) {
      return { ...fallback, prompted: true, message: "The ffmpeg prompt returned an invalid choice; temporary frames were kept." };
    }
    choice = parsed.data;
  } catch (error) {
    return { ...fallback, prompted: false, promptError: error instanceof Error ? error.message : String(error) };
  }
  if (choice === "gif") return await stopRecording(cfg, { format: "gif" });
  if (choice === "skip") return await stopRecording(cfg, { format: "skip" });
  const installed = await installFfmpeg(cfg);
  if (!installed.ok || !findFfmpeg(cfg)) {
    return {
      ...fallback,
      prompted: true,
      userChoice: "install",
      code: "FFMPEG_INSTALL_FAILED",
      message: installed.message,
      installOutput: installed.output,
      options: ["gif", "skip"],
    };
  }
  const encoded = await stopRecording(cfg, { format: "mp4" });
  return { ...encoded, prompted: true, userChoice: "install", install: installed.message, installOutput: installed.output };
}

export function registerSessionTools(server: McpServer, cfg: Config) {
  server.tool(
    "session_start",
    "Start a fresh session artifact folder at <game_path>/_debug/<mod_name>/<session_timestamp> with capture/ and clip/ subfolders, summary.md and verbose.log. Keeps the newest 5 sessions per mod.",
    {
      modName: z.string().optional().describe("Mod name for the folder (defaults to the last loaded plugin name, then 'adhoc')"),
    },
    async ({ modName }) => {
      touchActivity();
      setActiveModName(modName);
      const session = createSession(cfg, modName);
      return textResult({
        root: session.root,
        modName: session.modName,
        stamp: session.stamp,
        captureDir: session.captureDir,
        clipDir: session.clipDir,
        summaryPath: session.summaryPath,
        verbosePath: session.verbosePath,
      });
    }
  );

  server.tool(
    "session_info",
    "Show the active session artifact folder, its summary/log paths, and recorded captures and clips.",
    {},
    async () => {
      touchActivity();
      const session = getCurrentSession();
      if (!session) {
        return textResult({ active: false, hint: "call session_start, screenshot, or video_start to create a session folder" });
      }
      return textResult({
        active: true,
        root: session.root,
        modName: session.modName,
        stamp: session.stamp,
        captureDir: session.captureDir,
        clipDir: session.clipDir,
        summaryPath: session.summaryPath,
        verbosePath: session.verbosePath,
        captures: session.captures,
        clips: session.clips,
      });
    }
  );

  server.tool(
    "video_start",
    "Start recording the D3D9 back buffer: every presented frame is saved as JPEG q95 into clip/temp/frame-NNNNNN.jpg. Finalize with video_stop (MP4 via ffmpeg, GIF fallback, or skip).",
    {
      modName: z.string().optional().describe("Mod name for the session folder if no session exists yet"),
      maxFrames: z.number().int().min(1).max(36000).optional().describe("Stop capturing after N frames (default 3600, ~60 s at 60 fps)"),
      fps: z.number().int().min(1).max(120).optional().describe("Nominal clip fps used for GIF timing when measured timing is unavailable (default 60)"),
    },
    async ({ modName, maxFrames, fps }) => {
      touchActivity();
      if (modName) setActiveModName(modName);
      const result = await startRecording(cfg, { modName, maxFrames: maxFrames ?? 3600, fps: fps ?? 60 });
      return textResult(result);
    }
  );

  server.tool(
    "video_stop",
    "Stop recording and finalize the clip. format auto/mp4 encodes MP4 with ffmpeg (every frame), gif converts every 5th frame (10th for long clips) to an animated GIF, skip deletes the temp frames. Successful encode or skip removes clip/temp; failed encode keeps frames for retry. If ffmpeg is missing, returns FFMPEG_NOT_FOUND with install instructions and options.",
    {
      format: z.enum(["auto", "mp4", "gif", "skip"]).optional().describe("Output format (default auto = MP4 when ffmpeg is available)"),
    },
    async ({ format }) => {
      touchActivity();
      const result = await stopRecording(cfg, { format: format ?? "auto" });
      if (result.ok === false && result.code === "FFMPEG_NOT_FOUND") {
        return textResult(await promptMissingFfmpeg(server, cfg, result));
      }
      return textResult(result);
    }
  );

  server.tool(
    "video_status",
    "Show recording state, pending unencoded frame count, temp folder, ffmpeg availability, and active session folder.",
    {},
    async () => {
      touchActivity();
      return textResult(await videoStatus(cfg));
    }
  );
}
