import { createHash } from "node:crypto";
import { lstat } from "node:fs/promises";
import { join } from "node:path";
import { Failure } from "./common.js";

// Query only the profile directory. An unreadable/damaged profile must fail
// instead of silently connecting under a fresh or anonymous identity.
export async function pairedDirectory(profile: string): Promise<string | undefined> {
  const directory = join(profile, "trusted-device");
  try {
    if (!(await lstat(directory)).isDirectory()) throw new Failure("TRUST_IDENTITY_UNAVAILABLE");
    return directory;
  } catch (error) {
    if ((error as NodeJS.ErrnoException).code === "ENOENT") return undefined;
    throw new Failure("TRUST_IDENTITY_UNAVAILABLE");
  }
}

export function parsePublicPairing(stdout: string) {
  const result = JSON.parse(stdout);
  const info = JSON.parse(result.pairing);
  if (info.type !== "crossdesk-pairing" || info.version !== 1 ||
      typeof info.public_key !== "string" || !/^[0-9a-f]{64}$/.test(info.public_key) ||
      typeof info.device_id !== "string" || typeof info.name !== "string" ||
      ![info.device_id, info.name].every(s => s.length > 0 && s.length <= 128 && !/[\u0000-\u001f\u007f]/.test(s)) ||
      Object.keys(info).length !== 5) throw new Error();
  const fingerprint = createHash("sha256").update(Buffer.from(info.public_key, "hex")).digest("hex");
  if (result.fingerprint !== fingerprint) throw new Error();
  return { pairing: JSON.stringify(info), fingerprint };
}
