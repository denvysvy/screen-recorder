const overlay = document.getElementById("overlay");
const screenshot = document.getElementById("screen");
const box = document.getElementById("selection");
let layout, drag;
let saving = false;

window.addEventListener("pywebviewready", async () => {
  layout = await window.pywebview.api.get_screen();
  overlay.focus();
});

// The screenshot spans the physical virtual desktop. Its rendered size
// already accounts for browser zoom, display DPI and any letterboxing.
function physicalPoint(event, rect, desktop) {
  return {
    x: desktop.left + (event.clientX - rect.left) * desktop.width / rect.width,
    y: desktop.top + (event.clientY - rect.top) * desktop.height / rect.height
  };
}

function selection(start, end, monitor) {
  const x = Math.round(Math.max(monitor.left, Math.min(end.x, monitor.left + monitor.width)));
  const y = Math.round(Math.max(monitor.top, Math.min(end.y, monitor.top + monitor.height)));
  const x0 = Math.round(start.x);
  const y0 = Math.round(start.y);
  return {
    left: Math.min(x0, x), top: Math.min(y0, y),
    width: Math.abs(x - x0), height: Math.abs(y - y0)
  };
}

function draw(area, rect) {
  const desktop = layout.desktop;
  const sx = rect.width / desktop.width;
  const sy = rect.height / desktop.height;
  const width = area.width - area.width % 2;
  const height = area.height - area.height % 2;
  box.style.display = width && height ? "block" : "none";
  box.style.left = rect.left + (area.left - desktop.left) * sx + "px";
  box.style.top = rect.top + (area.top - desktop.top) * sy + "px";
  box.style.width = width * sx + "px";
  box.style.height = height * sy + "px";
}

overlay.addEventListener("pointerdown", event => {
  if (!layout || saving || drag || event.button !== 0 || !screenshot.naturalWidth) return;
  const start = physicalPoint(event, screenshot.getBoundingClientRect(), layout.desktop);
  const index = layout.monitors.findIndex(m =>
    start.x >= m.left && start.x < m.left + m.width &&
    start.y >= m.top && start.y < m.top + m.height);
  if (index < 0) return;
  overlay.setPointerCapture(event.pointerId);
  drag = { start, index, id: event.pointerId };
});

function update(event) {
  const rect = screenshot.getBoundingClientRect();
  const end = physicalPoint(event, rect, layout.desktop);
  const area = selection(drag.start, end, layout.monitors[drag.index]);
  draw(area, rect);
  return area;
}

overlay.addEventListener("pointermove", event => {
  if (drag?.id === event.pointerId) update(event);
});

overlay.addEventListener("pointercancel", () => {
  drag = null;
  box.style.display = "none";
});

overlay.addEventListener("pointerup", async event => {
  if (drag?.id !== event.pointerId) return;
  const area = update(event);
  const index = drag.index;
  drag = null;
  if (area.width < 2 || area.height < 2) return;
  saving = true;
  try {
    await window.pywebview.api.set_capture_area(area, index);
    await window.pywebview.api.close_selector();
  } catch (error) {
    saving = false;
    alert(String(error));
  }
});

document.addEventListener("keydown", event => {
  if (event.key === "Escape" && !saving) window.pywebview.api.close_selector();
});
