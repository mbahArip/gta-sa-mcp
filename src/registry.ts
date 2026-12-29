import { readFileSync } from "node:fs";
import { z } from "zod";

const registrySchema = z.record(z.string(), z.record(z.string(), z.union([z.string(), z.number()])));

const raw: unknown = JSON.parse(readFileSync(new URL("../data/registry.json", import.meta.url), "utf8"));
export const SDK_REGISTRY = registrySchema.parse(raw);
export type SdkCategory = keyof typeof SDK_REGISTRY;

export function describeEnum(category: string): string {
  const entries = SDK_REGISTRY[category];
  if (!entries) return "";
  return Object.entries(entries)
    .map(([key, value]) => `${String(value)}=${key}`)
    .join(", ");
}
