// Server version shown on the settings page and /healthz.
// The commit hash is injected at image build time (GIT_SHA build arg -> INKBOARD_COMMIT env);
// local runs fall back to `git rev-parse` when available.
import { readFileSync } from "node:fs";
import { execSync } from "node:child_process";

export interface ServerVersion { version: string; commit: string; }

export function serverVersion(): ServerVersion {
  let version = "0.0.0";
  try {
    const pkg = JSON.parse(readFileSync(new URL("../package.json", import.meta.url), "utf8")) as { version?: string };
    if (pkg.version) version = pkg.version;
  } catch { /* keep default */ }
  let commit = process.env.INKBOARD_COMMIT?.trim() ?? "";
  if (!commit) {
    try {
      commit = execSync("git rev-parse --short HEAD", { cwd: new URL("..", import.meta.url), stdio: ["ignore", "pipe", "ignore"] }).toString().trim();
    } catch { /* not a git checkout */ }
  }
  return { version, commit: commit || "unknown" };
}
