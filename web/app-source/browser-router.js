const VIEWS = ["monitor", "recipes", "settings", "shots", "control"];

function readRoute(hash) {
  try {
    const parts = hash.replace(/^#\/?/, "").split("/");
    const view = parts[0];
    if (!VIEWS.includes(view)) return {view: "monitor"};
    if (view !== "shots") return parts.length === 1 ? {view} : {view: "monitor"};
    if (parts.length === 1) return {view, subview: "history", shotId: ""};
    if (parts[1] === "statistics" && parts.length === 2) return {view, subview: "statistics"};
    if (parts[1] === "history" && parts.length <= 3) {
      return {view, subview: "history", shotId: decodeURIComponent(parts[2] || "")};
    }
  } catch (_error) { /* A malformed bookmark opens the monitor. */ }
  return {view: "monitor"};
}

function routeHash(route) {
  if (route.view !== "shots") return "#/" + route.view;
  if (route.subview === "statistics") return "#/shots/statistics";
  return "#/shots/history" + (route.shotId ? "/" + encodeURIComponent(route.shotId) : "");
}

export function createBrowserRouter({root, currentRoute, applyRoute}) {
  let restoring = false;
  const enabled = root.location && root.history && root.addEventListener;
  function write(route, mode) {
    if (!enabled) return;
    const hash = routeHash(route);
    if (root.location.hash !== hash) root.history[mode + "State"](null, "", hash);
  }
  function sync(mode = "replace") {
    if (!restoring) write(currentRoute(), mode);
  }
  function restore() {
    const route = readRoute(root.location.hash);
    write(route, "replace");
    restoring = true;
    try { return Promise.resolve(applyRoute(route)).then(() => sync()); }
    finally { restoring = false; }
  }
  function start() {
    if (!enabled) return;
    root.addEventListener("hashchange", restore);
    return restore();
  }
  return {start, sync};
}
