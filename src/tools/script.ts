import { z } from "zod";
import type { McpServer } from "@modelcontextprotocol/sdk/server/mcp.js";
import { send } from "../pipe.ts";

export function registerScriptTools(server: McpServer) {
  server.tool(
    "script_call_opcode",
    "Dynamically execute any GTA SA script opcode (SCM command), including output variables. Argument buffer is bounds-checked and unknown types are rejected.",
    {
      opcode: z.number().int().min(0).max(0xffff).describe("Opcode number (e.g. 0x01B6 for FORCE_WEATHER_NOW, 0x041E for SET_RADIO_CHANNEL)"),
      types:  z.string().optional().describe("Comma-separated argument types: 'int', 'float', 'str', 'ped', 'veh', 'obj' (e.g. 'int,float')"),
      values: z.string().optional().describe("Comma-separated argument values matching types (e.g. '411,10.5')"),
      outputs: z.union([z.string(), z.array(z.string())]).optional().describe("Output variable types appended after inputs, e.g. 'int,float' or an array: int, float, ped, veh, obj, str. Max 28 local slots."),
      // Opcodes with output variables: pass e.g. outputs: 'int' for GET_GAME_TIMER (0x01BD).
    },
    async ({ opcode, types, values, outputs }) => {
      const data = await send("script_call_opcode", {
        opcode,
        types: types ?? "",
        values: values ?? "",
        outputs: outputs ?? "",
      });
      return { content: [{ type: "text", text: JSON.stringify(data, null, 2) }] };
    }
  );
}
