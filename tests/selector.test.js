// Run with node --test tests/selector.test.js. Simulate the WebView bridge.
const { test } = require("node:test");
const assert = require("node:assert/strict");
const fs = require("node:fs");
const vm = require("node:vm");
const path = require("node:path");

const script = fs.readFileSync(path.join(__dirname, "../web/selector.js"), "utf8");
const desktop = { left: -1920, top: -180, width: 4480, height: 1440 };
const monitors = [
  { left: -1920, top: 0, width: 1920, height: 1080 },
  { left: 0, top: -180, width: 2560, height: 1440 }
];

async function selector(scale) {
  const events = {};
  const register = (name, fn) => { events[name] = fn; };
  const rect = { left: 10, top: 50, width: desktop.width / scale, height: desktop.height / scale };
  const screen = { naturalWidth: desktop.width, getBoundingClientRect: () => rect };
  const overlay = { addEventListener: register, focus() {}, setPointerCapture() {} };
  const selection = { style: {} };
  const calls = [];
  const api = {
    get_screen: async () => ({desktop, monitors}),
    set_capture_area: async (area, index) => calls.push([{...area}, index]),
    close_selector() {}
  };
  vm.runInNewContext(script, {
    document: { getElementById: id => ({overlay, screen, selection})[id], addEventListener: register },
    window: { addEventListener: register, pywebview: {api}, devicePixelRatio: 1.5 }
  });
  await events.pywebviewready();
  const point = (x, y) => ({
    button: 0, pointerId: 1,
    clientX: rect.left + (x - desktop.left) / scale,
    clientY: rect.top + (y - desktop.top) / scale
  });
  return {events, calls, point, style: selection.style};
}

test("physical crop and even outline at fractional DPI and screenshot scales", async () => {
  for (const scale of [1, 1.25, 1.5, 2.75]) {
    const {events, calls, point, style} = await selector(scale);
    events.pointerdown(point(1338, 941));
    events.pointermove(point(29, 198));
    await events.pointerup(point(29, 198));
    assert.deepEqual(calls, [[{left: 29, top: 198, width: 1309, height: 743}, 1]]);
    assert.ok(Math.abs(parseFloat(style.width) * scale - 1308) < 1e-6);
    assert.ok(Math.abs(parseFloat(style.height) * scale - 742) < 1e-6);
  }
});

test("secondary monitor drag stops at right and bottom edges", async () => {
  const {events, calls, point} = await selector(2.5);
  events.pointerdown(point(-1309, 337));
  await events.pointerup(point(150, 1170));
  assert.deepEqual(calls, [[{left: -1309, top: 337, width: 1309, height: 743}, 0]]);
});

test("desktop gaps, empty clicks and letterbox bars do not select a region", async () => {
  const {events, calls, point} = await selector(2);
  for (const p of [point(-200, -100), point(0, -200), point(-20, 20)]) {
    events.pointerdown(p);
    await events.pointerup(p);
  }
  assert.equal(calls.length, 0);
});
