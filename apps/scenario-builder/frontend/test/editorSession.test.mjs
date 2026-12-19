import assert from "node:assert/strict";
import { registerHooks } from "node:module";
import test from "node:test";

const reactStubUrl =
  "data:text/javascript," +
  encodeURIComponent(`
const runtime = () => globalThis.__editorSessionHookRuntime;
export const useState = (...args) => runtime().useState(...args);
export const useRef = (...args) => runtime().useRef(...args);
export const useCallback = (...args) => runtime().useCallback(...args);
export const useEffect = (...args) => runtime().useEffect(...args);
`);

registerHooks({
  resolve(specifier, context, nextResolve) {
    if (specifier === "react") {
      return { url: reactStubUrl, shortCircuit: true };
    }
    return nextResolve(specifier, context);
  },
});

const { useEditorSession } = await import("../src/useEditorSession.ts");

function dependenciesMatch(previous, next) {
  return Boolean(previous)
    && Array.isArray(next)
    && previous.length === next.length
    && previous.every((value, index) => Object.is(value, next[index]));
}

function createEditorSessionHarness() {
  const webview = new EventTarget();
  const posted = [];
  webview.postMessage = (message) => posted.push(message);

  const previousWindow = globalThis.window;
  const windowTarget = new EventTarget();
  windowTarget.chrome = { webview };
  globalThis.window = windowTarget;

  const hooks = [];
  let cursor = 0;
  let dirty = true;
  let unmounted = false;
  let result;

  const runtime = {
    useState(initial) {
      const index = cursor++;
      if (!hooks[index]) {
        hooks[index] = {
          value: typeof initial === "function" ? initial() : initial,
        };
      }
      const slot = hooks[index];
      return [
        slot.value,
        (next) => {
          if (unmounted) {
            return;
          }
          const value = typeof next === "function" ? next(slot.value) : next;
          if (Object.is(value, slot.value)) {
            return;
          }
          slot.value = value;
          dirty = true;
        },
      ];
    },
    useRef(initial) {
      const index = cursor++;
      if (!hooks[index]) {
        hooks[index] = { current: initial };
      }
      return hooks[index];
    },
    useCallback(callback, deps) {
      const index = cursor++;
      const slot = hooks[index];
      if (!slot || !dependenciesMatch(slot.deps, deps)) {
        hooks[index] = { callback, deps };
      }
      return hooks[index].callback;
    },
    useEffect(effect, deps) {
      const index = cursor++;
      const slot = hooks[index];
      if (!slot || !dependenciesMatch(slot.deps, deps)) {
        hooks[index] = {
          deps,
          effect,
          cleanup: slot?.cleanup,
          pending: true,
        };
      }
    },
  };

  globalThis.__editorSessionHookRuntime = runtime;

  function flush() {
    if (unmounted) {
      return result;
    }
    let iterations = 0;
    while (dirty) {
      iterations += 1;
      if (iterations > 20) {
        throw new Error("editor session hook did not settle");
      }
      dirty = false;
      cursor = 0;
      result = useEditorSession();

      const pendingEffects = [];
      for (const slot of hooks) {
        if (slot?.pending) {
          slot.pending = false;
          pendingEffects.push(slot);
        }
      }
      for (const slot of pendingEffects) {
        const cleanup = slot.cleanup;
        slot.cleanup = undefined;
        cleanup?.();
        slot.cleanup = slot.effect();
      }
    }
    return result;
  }

  function send(data) {
    webview.dispatchEvent(new MessageEvent("message", { data }));
    flush();
  }

  function unmount() {
    if (unmounted) {
      return;
    }
    unmounted = true;
    for (const slot of hooks) {
      const cleanup = slot?.cleanup;
      if (slot) {
        slot.cleanup = undefined;
      }
      cleanup?.();
    }
    if (previousWindow === undefined) {
      delete globalThis.window;
    } else {
      globalThis.window = previousWindow;
    }
    delete globalThis.__editorSessionHookRuntime;
  }

  flush();

  return {
    get current() {
      return result;
    },
    posted,
    send,
    flush,
    unmount,
  };
}

function editorState({
  splits = ["A", "B"],
  shared = null,
  canUndo = false,
  canRedo = false,
} = {}) {
  return {
    type: "state",
    version: 3,
    schema: { conditionFields: {}, detectorFields: {} },
    workspace: null,
    document: {
      path: "",
      dirty: false,
      shared_definitions: shared,
      extra_root: {},
      condition_usages: [],
      definitions: { conditions: [], detectors: [] },
      start_condition: null,
      start_condition_resolved: null,
      reset_condition: null,
      reset_condition_resolved: null,
      incomplete_condition: null,
      incomplete_condition_resolved: null,
      splits: splits.map((name) => ({ name, rules: [] })),
    },
    canUndo,
    canRedo,
  };
}

function splitNames(harness) {
  return harness.current.state.document.splits.map((split) => split.name);
}

function selectSplit(harness, index) {
  harness.current.select({ kind: "split", index });
  harness.flush();
  assert.deepEqual(harness.current.selection, { kind: "split", index });
}

function moveSelectedSplitToFront(harness, shared = null) {
  harness.send(editorState({ shared }));
  selectSplit(harness, 1);
  harness.posted.length = 0;
  harness.current.runCommand({ type: "move_split", from: 1, to: 0 });
  assert.deepEqual(harness.posted, [
    { type: "command", command: { type: "move_split", from: 1, to: 0 } },
  ]);
  harness.send(editorState({ splits: ["B", "A"], shared, canUndo: true }));
  assert.deepEqual(splitNames(harness), ["B", "A"]);
  assert.deepEqual(harness.current.selection, { kind: "split", index: 0 });
}

test("shared-definition undo does not invert an earlier split move", () => {
  const harness = createEditorSessionHarness();
  try {
    moveSelectedSplitToFront(harness);

    harness.posted.length = 0;
    harness.current.pickSharedDefinitions();
    assert.deepEqual(harness.posted, [{ type: "pickSharedDefinitions" }]);
    harness.send(editorState({
      splits: ["B", "A"],
      shared: "shared.yaml",
      canUndo: true,
    }));
    assert.deepEqual(harness.current.selection, { kind: "split", index: 0 });

    harness.posted.length = 0;
    harness.current.runCommand({ type: "undo" });
    assert.deepEqual(harness.posted, [
      { type: "command", command: { type: "undo" } },
    ]);
    harness.send(editorState({
      splits: ["B", "A"],
      shared: null,
      canUndo: true,
      canRedo: true,
    }));

    assert.equal(harness.current.state.document.shared_definitions, null);
    assert.deepEqual(splitNames(harness), ["B", "A"]);
    assert.deepEqual(harness.current.selection, { kind: "split", index: 0 });
  } finally {
    harness.unmount();
  }
});

test("pick, change, and clear each record a non-mutating history entry", () => {
  const scenarios = [
    {
      name: "pick",
      invoke: (current) => current.pickSharedDefinitions(),
      request: { type: "pickSharedDefinitions" },
      before: null,
      after: "first.yaml",
    },
    {
      name: "change",
      invoke: (current) => current.pickSharedDefinitions(),
      request: { type: "pickSharedDefinitions" },
      before: "first.yaml",
      after: "second.yaml",
    },
    {
      name: "clear",
      invoke: (current) => current.clearSharedDefinitions(),
      request: { type: "clearSharedDefinitions" },
      before: "first.yaml",
      after: null,
    },
  ];

  for (const scenario of scenarios) {
    const harness = createEditorSessionHarness();
    try {
      moveSelectedSplitToFront(harness, scenario.before);

      harness.posted.length = 0;
      scenario.invoke(harness.current);
      assert.deepEqual(harness.posted, [scenario.request], scenario.name);
      harness.send(editorState({
        splits: ["B", "A"],
        shared: scenario.after,
        canUndo: true,
      }));
      assert.deepEqual(
        harness.current.selection,
        { kind: "split", index: 0 },
        scenario.name,
      );

      harness.posted.length = 0;
      harness.current.runCommand({ type: "undo" });
      assert.deepEqual(harness.posted, [
        { type: "command", command: { type: "undo" } },
      ], scenario.name);
      harness.send(editorState({
        splits: ["B", "A"],
        shared: scenario.before,
        canUndo: true,
        canRedo: true,
      }));
      assert.equal(
        harness.current.state.document.shared_definitions,
        scenario.before,
        scenario.name,
      );
      assert.deepEqual(splitNames(harness), ["B", "A"], scenario.name);
      assert.deepEqual(
        harness.current.selection,
        { kind: "split", index: 0 },
        scenario.name,
      );

      harness.current.runCommand({ type: "redo" });
      harness.send(editorState({
        splits: ["B", "A"],
        shared: scenario.after,
        canUndo: true,
        canRedo: false,
      }));
      assert.equal(
        harness.current.state.document.shared_definitions,
        scenario.after,
        scenario.name,
      );
      assert.deepEqual(
        harness.current.selection,
        { kind: "split", index: 0 },
        scenario.name,
      );
    } finally {
      harness.unmount();
    }
  }
});

test("cancelled and rejected shared-definition operations add no history", () => {
  const scenarios = [
    {
      name: "cancelled pick",
      invoke: (current) => current.pickSharedDefinitions(),
      request: { type: "pickSharedDefinitions" },
      reply: { type: "cancelled" },
      shared: null,
    },
    {
      name: "cancelled clear",
      invoke: (current) => current.clearSharedDefinitions(),
      request: { type: "clearSharedDefinitions" },
      reply: { type: "cancelled" },
      shared: "shared.yaml",
    },
    {
      name: "rejected pick",
      invoke: (current) => current.pickSharedDefinitions(),
      request: { type: "pickSharedDefinitions" },
      reply: { type: "error", message: "could not read shared definitions" },
      shared: null,
    },
    {
      name: "rejected clear",
      invoke: (current) => current.clearSharedDefinitions(),
      request: { type: "clearSharedDefinitions" },
      reply: { type: "error", message: "could not clear shared definitions" },
      shared: "shared.yaml",
    },
  ];

  for (const scenario of scenarios) {
    const harness = createEditorSessionHarness();
    try {
      moveSelectedSplitToFront(harness, scenario.shared);

      harness.posted.length = 0;
      scenario.invoke(harness.current);
      assert.deepEqual(harness.posted, [scenario.request], scenario.name);
      harness.send(scenario.reply);

      harness.posted.length = 0;
      harness.current.runCommand({ type: "undo" });
      assert.deepEqual(harness.posted, [
        { type: "command", command: { type: "undo" } },
      ], scenario.name);
      harness.send(editorState({
        splits: ["A", "B"],
        shared: scenario.shared,
        canUndo: false,
        canRedo: true,
      }));
      assert.deepEqual(splitNames(harness), ["A", "B"], scenario.name);
      assert.deepEqual(
        harness.current.selection,
        { kind: "split", index: 1 },
        scenario.name,
      );
    } finally {
      harness.unmount();
    }
  }
});
