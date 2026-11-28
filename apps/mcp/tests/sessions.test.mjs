import assert from "node:assert/strict";
import { mkdtemp, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import test from "node:test";
import { Failure } from "../dist/common.js";
import { Sessions } from "../dist/sessions.js";
import { DeviceStore } from "../dist/store.js";

async function recoveryFixture(t, attempts, restoreAudio, isConnected = () => true) {
  const directory = await mkdtemp(join(tmpdir(), "crossdesk-recovery-"));
  const store = new DeviceStore(directory);
  const sessions = new Sessions(store, "off");
  t.after(async () => {
    try { await sessions.close(); }
    finally { await rm(directory, { recursive: true, force: true }); }
  });
  const device = { alias: "office", device_id: "123456789", server: "localhost", port: 9099 };
  await store.save(device);
  const deviceLock = "device:localhost:9099:123456789";
  const old = {
    id: "old", device, recoveryEnabled: true, recoveryAttempts: attempts,
    mode: "control", desiredControl: true, audioEnabled: true,
    status: { state: "failed", error: "connection_lost" },
    native: { async close() {} }, release: await store.lock(deviceLock),
  };
  sessions.active.set(old.id, old);
  const view = sessions.create("off", device.alias);
  const closed = [];
  let connections = 0;
  // Replace the connection handshake. Use the same exclusive device lock as
  // a native session so a leaked connection prevents the next attempt.
  t.mock.method(sessions, "connectSaved", async () => {
    const release = await store.lock(deviceLock);
    const attempt = ++connections;
    const id = `replacement-${attempt}`;
    const status = { state: "ready", display: 0 };
    const native = {
      async request(method) {
        if (method === "audio") {
          await restoreAudio(attempt);
          return status;
        }
        assert.equal(method, "status");
        return isConnected(attempt) ? status : { state: "failed", error: "connection_lost" };
      },
      async close() { closed.push(id); },
    };
    const session = { id, device, status, native, release };
    sessions.active.set(id, session);
    sessions.current = session;
    return { session_id: id };
  });
  assert.equal((await sessions.status(old.id)).state, "reconnecting");
  return { sessions, store, deviceLock, old, view, closed };
}

test("unavailable audio keeps the recovered desktop and a later retry clears the warning", async (t) => {
  let audioCalls = 0;
  const { sessions, old, view, closed } = await recoveryFixture(t, 2, () => {
    if (++audioCalls === 1) throw new Failure("AUDIO_UNAVAILABLE");
  });
  const result = await sessions.waitForSession(old.id, 10000);
  assert.equal(result.state, "ready");
  assert.equal(result.session_id, "replacement-1");
  assert.equal(result.audio_recovery_error.code, "AUDIO_UNAVAILABLE");
  assert.equal((await sessions.status(undefined, view.id)).audio_recovery_error.code, "AUDIO_UNAVAILABLE");
  assert.deepEqual(closed, []);
  await sessions.audio({ session_id: result.session_id, enabled: true }, false);
  assert.equal((await sessions.status(undefined, view.id)).audio_recovery_error, undefined);
  assert.equal(audioCalls, 2);
});

test("recovery closes a disconnected replacement before retrying and keeps the successful one", async (t) => {
  const { sessions, old, view, closed } = await recoveryFixture(t, 2, (attempt) => {
    if (attempt === 1) throw new Failure("AUDIO_UNAVAILABLE");
  }, (attempt) => attempt > 1);
  const result = await sessions.waitForSession(old.id, 10000);
  assert.equal(result.state, "ready");
  assert.equal(result.previous_session_id, old.id);
  assert.equal(result.session_id, "replacement-2");
  assert.equal(view.session, result.session_id);
  assert.deepEqual(closed, ["replacement-1"]);
  assert.deepEqual((await sessions.listSessions()).sessions.map(s => s.session_id), [result.session_id]);
});

test("exhausting recovery releases the device for a manual reconnect", async (t) => {
  const { sessions, store, deviceLock, old, closed } = await recoveryFixture(t, 1, () => {
    throw new Failure("AUDIO_UNAVAILABLE");
  }, () => false);
  const result = await sessions.waitForSession(old.id, 10000);
  assert.equal(result.recovery_exhausted, true);
  assert.equal(result.recovery_error.code, "AUDIO_UNAVAILABLE");
  assert.deepEqual(closed, ["replacement-1"]);
  assert.deepEqual((await sessions.listSessions()).sessions.map(s => s.session_id), [old.id]);
  const release = await store.lock(deviceLock);
  await release();
});

test("disconnect while restoring audio closes the replacement before returning", { timeout: 10000 }, async (t) => {
  const restoring = Promise.withResolvers();
  const restored = Promise.withResolvers();
  const { sessions, store, deviceLock, old, view, closed } = await recoveryFixture(t, 1, () => {
    restoring.resolve();
    return restored.promise;
  });
  await restoring.promise;
  const disconnected = sessions.disconnect(old.id);
  restored.resolve();
  await disconnected;
  assert.equal(view.session, undefined);
  assert.deepEqual(closed, ["replacement-1"]);
  assert.deepEqual((await sessions.listSessions()).sessions, []);
  const release = await store.lock(deviceLock);
  await release();
});

function dragFixture({ held = [], failAt } = {}) {
  const sessions = new Sessions({}, "off");
  const events = [];
  const image_size = { width: 320, height: 200 };
  const native = {
    async request(method, args) {
      const event = method === "action" ? args.action.type : method;
      events.push(event);
      if (event === failAt) throw new Failure("NATIVE_TIMEOUT", true);
      switch (method) {
        case "status": return { control: true, held_key_codes: [...held] };
        case "display": return {};
        case "screenshot": return { metadata: { observation_id: "frame", image_size } };
        case "action": return { status: "submitted" };
        case "release_inputs": held.length = 0; return {};
        default: throw new Error(method);
      }
    },
  };
  sessions.active.set("desk", { id: "desk", native });
  sessions.captures.set("capture", { session: "desk", native, created: Date.now(),
    displays: [0, 1].map(display_index => ({ display_index, image_size })) });
  const drag = () => sessions.dragAcross({
    session_id: "desk", operation_id: "drag", capture_id: "capture", duration_ms: 100,
    path: [0, 1].map(display_index => ({ display_index, x: 10, y: 20 })),
  });
  return { drag, events, held };
}

test("drag preflight leaves already-held keys untouched", async () => {
  const { drag, events, held } = dragFixture({ held: ["CTRL"] });
  const result = await drag();
  assert.equal(result.error.code, "INPUT_HELD");
  assert.equal(result.side_effect_possible, false);
  assert.deepEqual(events, ["status"]);
  assert.deepEqual(held, ["CTRL"]);
});

test("drag cleans up if the first mouse-down has an uncertain outcome", async () => {
  const { drag, events } = dragFixture({ failAt: "mouse_down" });
  assert.equal((await drag()).status, "outcome_unknown");
  assert.deepEqual(events, ["status", "display", "screenshot", "mouse_down", "release_inputs"]);
});

test("successful cross-display drag releases inputs and replay does not submit again", async () => {
  const { drag, events } = dragFixture();
  const result = await drag();
  assert.equal(result.status, "submitted");
  assert.deepEqual(await drag(), result);
  assert.deepEqual(events, ["status", "display", "screenshot", "mouse_down",
    "display", "screenshot", "move", "mouse_up", "screenshot", "release_inputs"]);
});

test("old public-server entries cannot read credentials or start a client", async t => {
  const { writeFile } = await import("node:fs/promises");
  const directory = await mkdtemp(join(tmpdir(), "crossdesk-private-"));
  t.after(() => rm(directory, { recursive: true, force: true }));
  const store = new DeviceStore(directory);
  const sessions = new Sessions(store, "off");
  t.after(() => sessions.close());
  const own = { alias: "own", device_id: "123456789", server: "lan.example", port: 9099 };
  const old = { ...own, alias: "public", server: "A.Api.CrossDesk.Cn.", authorization: "control" };
  await writeFile(store.file, JSON.stringify({version: 1, server: "api.crossdesk.cn", devices: [own, old]}));
  assert.equal((await store.config()).server, "");
  assert.deepEqual((await store.list()).map(d => d.device_alias), ["own"]);
  assert.equal((await store.device("own")).server, own.server);
  const passwords = t.mock.method(store, "password", () => assert.fail("unexpected credential lookup"));
  await assert.rejects(sessions.connectSaved("public", "control", 0), { code: "SELF_HOSTED_SERVER_REQUIRED" });
  const view = sessions.create("off");
  await assert.rejects(sessions.connectUI(view, {device_id: own.device_id}), {code: "SELF_HOSTED_SERVER_REQUIRED"});
  for (const server of ["CrossDesk.CN.", "wss://api.crossdesk.cn", "x.crossdesk.cn:443", "host@api.crossdesk.cn"]) {
    await assert.rejects(sessions.connectUI(view, {device_id: own.device_id, server}), {code: "INVALID_ARGUMENT"});
  }
  assert.equal(passwords.mock.callCount(), 0);
});
