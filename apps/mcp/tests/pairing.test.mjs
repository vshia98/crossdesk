import assert from "node:assert/strict";
import { createHash } from "node:crypto";
import { mkdir, mkdtemp, rm, writeFile } from "node:fs/promises";
import { join } from "node:path";
import { tmpdir } from "node:os";
import test from "node:test";
import { pairedDirectory, parsePublicPairing } from "../dist/pairing.js";

const info = {
  type: "crossdesk-pairing", version: 1, public_key: "ab".repeat(32),
  device_id: "cli-controller", name: "CrossDesk AI / CLI",
};
const pairing = JSON.stringify(info);
const fingerprint = createHash("sha256").update(Buffer.from(info.public_key, "hex")).digest("hex");
test("the local panel receives only the pairing document and verified fingerprint", () => {
  const output = JSON.stringify({ pairing, fingerprint, unrelated: "private" });
  assert.deepEqual(parsePublicPairing(output), { pairing, fingerprint });
});
test("a mismatched fingerprint, extra private field or unsafe label is never shown", () => {
  for (const value of [
    { pairing, fingerprint: "00".repeat(32) },
    { pairing: JSON.stringify({ ...info, private_key: "test" }), fingerprint },
    { pairing: JSON.stringify({ ...info, name: "first\nsecond" }), fingerprint },
  ]) assert.throws(() => parsePublicPairing(JSON.stringify(value)));
});
test("profiles without pairing remain compatible; damaged profile paths fail closed", async t => {
  const profile = await mkdtemp(join(tmpdir(), "crossdesk-pairing-"));
  t.after(() => rm(profile, { recursive: true, force: true }));
  assert.equal(await pairedDirectory(profile), undefined);
  const dir = join(profile, "trusted-device");
  await writeFile(dir, "not a directory");
  await assert.rejects(pairedDirectory(profile), { code: "TRUST_IDENTITY_UNAVAILABLE" });
  await rm(dir);
  await mkdir(dir);
  assert.equal(await pairedDirectory(profile), dir);
});
