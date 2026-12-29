import { z } from "zod";
import type { McpServer } from "@modelcontextprotocol/sdk/server/mcp.js";
import { send } from "../pipe.ts";
import { describeEnum } from "../registry.ts";

export function registerAudioTools(server: McpServer) {
  server.tool(
    "audio_play_sound",
    "Play a 2D frontend sound effect by sound ID.",
    {
      soundId: z.number().int().describe("Sound FX ID (e.g. 1052=pickup, 1056=door open, 1057=door close, 1083=mission passed)"),
      volume:  z.number().min(0).max(1).optional().describe("Volume level (0.0 to 1.0, default 1.0)"),
    },
    async ({ soundId, volume }) => {
      const data = await send("audio_play_sound", { soundId, volume: volume ?? 1.0 });
      return { content: [{ type: "text", text: JSON.stringify(data, null, 2) }] };
    }
  );

  server.tool(
    "audio_set_radio",
    `Switch radio station by gta-reversed eRadioID: ${describeEnum("radio")}.`,
    {
      stationId: z.number().int().min(0).max(13).describe("Radio station ID (0–13, 13=OFF)"),
    },
    async ({ stationId }) => {
      const data = await send("audio_set_radio", { stationId });
      return { content: [{ type: "text", text: JSON.stringify(data, null, 2) }] };
    }
  );
}
