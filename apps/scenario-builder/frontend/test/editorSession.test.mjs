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
const { sendToHost } = await import("../src/bridge.ts");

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
  splitIds,
  shared = null,
  definitions = { conditions: [], detectors: [] },
  startCondition = null,
  startResolved = null,
  resetCondition = null,
  resetResolved = null,
  incompleteCondition = null,
  incompleteResolved = null,
  canUndo = false,
  canRedo = false,
  requestId,
} = {}) {
  return {
    type: "state",
    ...(requestId === undefined ? {} : { requestId }),
    version: 3,
    schema: { conditionFields: {}, detectorFields: {} },
    workspace: null,
    document: {
      path: "",
      dirty: false,
      shared_definitions: shared,
      extra_root: {},
      condition_usages: [],
      definitions,
      start_condition: startCondition,
      start_condition_resolved: startResolved,
      reset_condition: resetCondition,
      reset_condition_resolved: resetResolved,
      incomplete_condition: incompleteCondition,
      incomplete_condition_resolved: incompleteResolved,
      splits: splits.map((split) =>
        typeof split === "string" ? { name: split, rules: [] } : split),
      ...(splitIds === undefined ? {} : { split_ids: splitIds }),
    },
    canUndo,
    canRedo,
  };
}

function splitNames(harness) {
  return harness.current.state.document.splits.map((split) => split.name);
}

function conditionDefinition(
  name,
  external = false,
  condition = { type: "elapsed", duration: "1s" },
  conditionResolved = condition,
) {
  return {
    name,
    parameters: [],
    condition,
    condition_resolved: conditionResolved,
    read_only: external,
    external,
  };
}

function detectorDefinition(name, external = false) {
  return {
    name,
    parameters: [],
    detector: { type: "mean_brightness" },
    detector_resolved: { type: "mean_brightness" },
    read_only: external,
    external,
  };
}

function sharedResolvedRootSplit(kind, children) {
  const rule = {
    condition: { use: "timed" },
    condition_resolved: { type: "all", conditions: children },
    action: "continue",
  };
  return { rules: kind === "rule" ? [rule] : [{ sequence: [rule] }] };
}

function sharedRootLocation(kind) {
  if (kind === "rule") {
    return {
      selection: { kind: "rule", split: 0, rule: 0 },
      rootPath: ["splits", 0, "rules", 0, "condition"],
    };
  }
  return {
    selection: { kind: "sequence-rule", split: 0, rule: 0, step: 0 },
    rootPath: ["splits", 0, "rules", 0, "sequence", 0, "condition"],
  };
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
  const moveId = assertPostedRequest(harness, {
    type: "command",
    command: { type: "move_split", from: 1, to: 0 },
  });
  harness.send(editorState({
    splits: ["B", "A"],
    shared,
    canUndo: true,
    requestId: moveId,
  }));
  assert.deepEqual(splitNames(harness), ["B", "A"]);
  assert.deepEqual(harness.current.selection, { kind: "split", index: 0 });
}

function assertPostedRequest(harness, expected, message) {
  assert.equal(harness.posted.length, 1, message);
  const { requestId, ...request } = harness.posted[0];
  assert.equal(typeof requestId, "number", message);
  assert.deepEqual(request, expected, message);
  return requestId;
}

test("successful definition removal clears condition and detector selections", () => {
  const scenarios = [
    {
      name: "clear condition",
      selection: { kind: "condition-definition", name: "external_condition" },
      selectedPath: ["definitions", "conditions", "external_condition"],
      before: {
        conditions: [
          conditionDefinition("local_condition"),
          conditionDefinition("external_condition", true),
        ],
        detectors: [],
      },
      after: {
        conditions: [conditionDefinition("local_condition")],
        detectors: [],
      },
      invoke: (current) => current.clearSharedDefinitions(),
      request: { type: "clearSharedDefinitions" },
      shared: null,
    },
    {
      name: "replace condition",
      selection: { kind: "condition-definition", name: "external_condition" },
      selectedPath: ["definitions", "conditions", "external_condition"],
      before: {
        conditions: [
          conditionDefinition("local_condition"),
          conditionDefinition("external_condition", true),
        ],
        detectors: [],
      },
      after: {
        conditions: [
          conditionDefinition("local_condition"),
          conditionDefinition("replacement_condition"),
        ],
        detectors: [],
      },
      invoke: (current) => current.pickSharedDefinitions(),
      request: { type: "pickSharedDefinitions" },
      shared: "replacement.yaml",
    },
    {
      name: "clear detector",
      selection: { kind: "detector-definition", name: "external_detector" },
      selectedPath: ["definitions", "detectors", "external_detector"],
      before: {
        conditions: [],
        detectors: [
          detectorDefinition("local_detector"),
          detectorDefinition("external_detector", true),
        ],
      },
      after: {
        conditions: [],
        detectors: [detectorDefinition("local_detector")],
      },
      invoke: (current) => current.clearSharedDefinitions(),
      request: { type: "clearSharedDefinitions" },
      shared: null,
    },
    {
      name: "replace detector",
      selection: { kind: "detector-definition", name: "external_detector" },
      selectedPath: ["definitions", "detectors", "external_detector"],
      before: {
        conditions: [],
        detectors: [
          detectorDefinition("local_detector"),
          detectorDefinition("external_detector", true),
        ],
      },
      after: {
        conditions: [],
        detectors: [
          detectorDefinition("local_detector"),
          detectorDefinition("replacement_detector"),
        ],
      },
      invoke: (current) => current.pickSharedDefinitions(),
      request: { type: "pickSharedDefinitions" },
      shared: "replacement.yaml",
    },
  ];

  for (const scenario of scenarios) {
    const harness = createEditorSessionHarness();
    try {
      harness.send(editorState({
        shared: "shared.yaml",
        definitions: scenario.before,
      }));
      harness.current.select(scenario.selection);
      harness.flush();
      assert.deepEqual(harness.current.selection, scenario.selection, scenario.name);
      assert.deepEqual(harness.current.selectedPath, scenario.selectedPath, scenario.name);

      harness.posted.length = 0;
      scenario.invoke(harness.current);
      const requestId = assertPostedRequest(harness, scenario.request, scenario.name);
      harness.send(editorState({
        shared: scenario.shared,
        definitions: scenario.after,
        requestId,
      }));

      assert.equal(harness.current.selection, null, scenario.name);
      assert.equal(harness.current.selectedPath, null, scenario.name);
    } finally {
      harness.unmount();
    }
  }
});

test("a replacement state keeps a selected definition that still exists", () => {
  const harness = createEditorSessionHarness();
  try {
    const selected = conditionDefinition("external_condition", true);
    harness.send(editorState({
      shared: "shared.yaml",
      definitions: { conditions: [selected], detectors: [] },
    }));
    harness.current.select({
      kind: "condition-definition",
      name: "external_condition",
    });
    harness.flush();

    harness.posted.length = 0;
    harness.current.pickSharedDefinitions();
    const requestId = assertPostedRequest(harness, { type: "pickSharedDefinitions" });
    harness.send(editorState({
      shared: "replacement.yaml",
      definitions: { conditions: [selected], detectors: [] },
      requestId,
    }));

    assert.deepEqual(harness.current.selection, {
      kind: "condition-definition",
      name: "external_condition",
    });
    assert.deepEqual(harness.current.selectedPath, [
      "definitions",
      "conditions",
      "external_condition",
    ]);
  } finally {
    harness.unmount();
  }
});

test("undo and redo keep children of resolved shared rule and sequence-step roots", () => {
  const children = [
    { type: "elapsed", duration: "1s" },
    { type: "elapsed", duration: "2s" },
  ];

  for (const kind of ["rule", "sequence"]) {
    const split = sharedResolvedRootSplit(kind, children);
    const { selection, rootPath } = sharedRootLocation(kind);
    const selectedPath = [...rootPath, "conditions", 1];
    for (const action of ["undo", "redo"]) {
      const harness = createEditorSessionHarness();
      try {
        harness.send(editorState({
          splits: [split, "Other"],
          splitIds: [10, 20],
          canUndo: true,
          canRedo: true,
        }));
        harness.current.select(selection, selectedPath);
        harness.flush();
        assert.deepEqual(harness.current.selectedPath, selectedPath, `${kind} ${action} before`);

        harness.posted.length = 0;
        harness.current.runCommand({ type: action });
        const requestId = assertPostedRequest(harness, {
          type: "command",
          command: { type: action },
        }, `${kind} ${action}`);
        harness.send(editorState({
          splits: [split, "Other"],
          splitIds: [10, 20],
          canUndo: true,
          canRedo: true,
          requestId,
        }));

        assert.deepEqual(harness.current.selection, selection, `${kind} ${action} selection`);
        assert.deepEqual(harness.current.selectedPath, selectedPath, `${kind} ${action} path`);
      } finally {
        harness.unmount();
      }
    }
  }
});

test("shared-file replacement preserves or removes selected resolved-root children", () => {
  const firstChild = { type: "elapsed", duration: "1s" };
  const secondChild = { type: "elapsed", duration: "2s" };
  const children = [firstChild, secondChild];
  const scenarios = [
    { name: "preserved", replacement: children, removed: false },
    { name: "removed", replacement: [firstChild], removed: true },
  ];

  for (const kind of ["rule", "sequence"]) {
    const { selection, rootPath } = sharedRootLocation(kind);
    const selectedPath = [...rootPath, "conditions", 1];
    for (const scenario of scenarios) {
      const harness = createEditorSessionHarness();
      try {
        harness.send(editorState({
          splits: [sharedResolvedRootSplit(kind, children), "Other"],
          splitIds: [10, 20],
          shared: "shared.yaml",
        }));
        harness.current.select(selection, selectedPath);
        harness.flush();
        assert.deepEqual(harness.current.selectedPath, selectedPath, `${kind} ${scenario.name} before`);

        harness.posted.length = 0;
        harness.current.pickSharedDefinitions();
        const requestId = assertPostedRequest(harness, {
          type: "pickSharedDefinitions",
        }, `${kind} ${scenario.name}`);
        harness.send(editorState({
          splits: [sharedResolvedRootSplit(kind, scenario.replacement), "Other"],
          splitIds: [10, 20],
          shared: "replacement.yaml",
          requestId,
        }));

        const expectedPath = scenario.removed ? rootPath : selectedPath;
        assert.deepEqual(harness.current.selection, selection, `${kind} ${scenario.name} selection`);
        assert.deepEqual(harness.current.selectedPath, expectedPath, `${kind} ${scenario.name} path`);
      } finally {
        harness.unmount();
      }
    }
  }
});

test("shared-file replacement preserves or removes selected special condition children", () => {
  const firstChild = { type: "elapsed", duration: "1s" };
  const secondChild = { type: "elapsed", duration: "2s" };
  const children = [firstChild, secondChild];
  const fullRoot = { type: "all", conditions: children };
  const reducedRoot = { type: "all", conditions: [firstChild] };
  const fields = {
    start_condition: ["startCondition", "startResolved"],
    reset_condition: ["resetCondition", "resetResolved"],
    incomplete_condition: ["incompleteCondition", "incompleteResolved"],
  };
  const scenarios = [
    { name: "preserved", resolved: fullRoot, removed: false },
    { name: "removed", resolved: reducedRoot, removed: true },
  ];

  for (const [name, [conditionField, resolvedField]] of Object.entries(fields)) {
    const selection = { kind: "special", name };
    const rootPath = [name];
    const selectedPath = [...rootPath, "conditions", 1];
    for (const scenario of scenarios) {
      const harness = createEditorSessionHarness();
      try {
        harness.send(editorState({
          shared: "shared.yaml",
          [conditionField]: { use: "timed" },
          [resolvedField]: fullRoot,
        }));
        harness.current.select(selection, selectedPath);
        harness.flush();
        assert.deepEqual(
          harness.current.selectedPath,
          selectedPath,
          `${name} ${scenario.name} before`,
        );

        harness.posted.length = 0;
        harness.current.pickSharedDefinitions();
        const requestId = assertPostedRequest(harness, {
          type: "pickSharedDefinitions",
        }, `${name} ${scenario.name}`);
        harness.send(editorState({
          shared: "replacement.yaml",
          [conditionField]: { use: "timed" },
          [resolvedField]: scenario.resolved,
          requestId,
        }));

        const expectedPath = scenario.removed ? rootPath : selectedPath;
        assert.deepEqual(harness.current.selection, selection, `${name} ${scenario.name} selection`);
        assert.deepEqual(harness.current.selectedPath, expectedPath, `${name} ${scenario.name} path`);
      } finally {
        harness.unmount();
      }
    }
  }
});

test("shared-file replacement reconciles same-name external definition children", () => {
  const firstChild = { type: "elapsed", duration: "1s" };
  const secondChild = { type: "elapsed", duration: "2s" };
  const fullRoot = { type: "all", conditions: [firstChild, secondChild] };
  const reducedRoot = { type: "all", conditions: [firstChild] };
  const scenarios = [
    { name: "preserved", condition: fullRoot, resolved: fullRoot, removed: false },
    { name: "removed", condition: reducedRoot, resolved: reducedRoot, removed: true },
    {
      name: "raw tree removed while resolved tree keeps child",
      condition: reducedRoot,
      resolved: fullRoot,
      removed: true,
    },
    {
      name: "raw tree keeps child while resolved tree removes it",
      condition: fullRoot,
      resolved: reducedRoot,
      removed: false,
    },
  ];
  const selection = { kind: "condition-definition", name: "external_condition" };
  const rootPath = ["definitions", "conditions", "external_condition"];
  const selectedPath = [...rootPath, "conditions", 1];

  for (const scenario of scenarios) {
    const harness = createEditorSessionHarness();
    try {
      harness.send(editorState({
        shared: "shared.yaml",
        definitions: {
          conditions: [conditionDefinition(
            "external_condition",
            true,
            fullRoot,
            fullRoot,
          )],
          detectors: [],
        },
      }));
      harness.current.select(selection, selectedPath);
      harness.flush();
      assert.deepEqual(
        harness.current.selectedPath,
        selectedPath,
        `${scenario.name} before`,
      );

      harness.posted.length = 0;
      harness.current.pickSharedDefinitions();
      const requestId = assertPostedRequest(harness, {
        type: "pickSharedDefinitions",
      }, scenario.name);
      harness.send(editorState({
        shared: "replacement.yaml",
        definitions: {
          conditions: [conditionDefinition(
            "external_condition",
            true,
            scenario.condition,
            scenario.resolved,
          )],
          detectors: [],
        },
        requestId,
      }));

      const expectedPath = scenario.removed ? rootPath : selectedPath;
      assert.deepEqual(harness.current.selection, selection, `${scenario.name} selection`);
      assert.deepEqual(harness.current.selectedPath, expectedPath, `${scenario.name} path`);
    } finally {
      harness.unmount();
    }
  }
});

test("save and save as reconcile refreshed condition paths", () => {
  const firstChild = { type: "elapsed", duration: "1s" };
  const secondChild = { type: "elapsed", duration: "2s" };
  const fullRoot = { type: "all", conditions: [firstChild, secondChild] };
  const reducedRoot = { type: "all", conditions: [firstChild] };
  const operations = [
    { name: "save", type: "save" },
    { name: "save as", type: "saveAs" },
  ];
  const results = [
    { name: "preserved", resolved: fullRoot, removed: false },
    { name: "removed", resolved: reducedRoot, removed: true },
  ];
  const locations = [
    {
      name: "start condition",
      selection: { kind: "special", name: "start_condition" },
      rootPath: ["start_condition"],
      state: (resolved) => editorState({
        shared: "shared.yaml",
        startCondition: { use: "timed" },
        startResolved: resolved,
      }),
    },
    {
      name: "reset condition",
      selection: { kind: "special", name: "reset_condition" },
      rootPath: ["reset_condition"],
      state: (resolved) => editorState({
        shared: "shared.yaml",
        resetCondition: { use: "timed" },
        resetResolved: resolved,
      }),
    },
    {
      name: "incomplete condition",
      selection: { kind: "special", name: "incomplete_condition" },
      rootPath: ["incomplete_condition"],
      state: (resolved) => editorState({
        shared: "shared.yaml",
        incompleteCondition: { use: "timed" },
        incompleteResolved: resolved,
      }),
    },
    {
      name: "resolved rule condition",
      selection: { kind: "rule", split: 0, rule: 0 },
      rootPath: ["splits", 0, "rules", 0, "condition"],
      state: (resolved) => editorState({
        shared: "shared.yaml",
        splits: [sharedResolvedRootSplit("rule", resolved.conditions), "Other"],
        splitIds: [10, 20],
      }),
    },
    {
      name: "external condition definition",
      selection: { kind: "condition-definition", name: "external_condition" },
      rootPath: ["definitions", "conditions", "external_condition"],
      state: (resolved) => editorState({
        shared: "shared.yaml",
        definitions: {
          conditions: [conditionDefinition(
            "external_condition",
            true,
            resolved,
            resolved,
          )],
          detectors: [],
        },
      }),
    },
  ];

  for (const location of locations) {
    const selectedPath = [...location.rootPath, "conditions", 1];
    for (const operation of operations) {
      for (const result of results) {
        const label = `${location.name} ${operation.name} ${result.name}`;
        const harness = createEditorSessionHarness();
        try {
          harness.send(location.state(fullRoot));
          harness.current.select(location.selection, selectedPath);
          harness.flush();
          assert.deepEqual(harness.current.selectedPath, selectedPath, `${label} before`);

          harness.posted.length = 0;
          const requestId = sendToHost({ type: operation.type });
          harness.send({
            ...location.state(result.resolved),
            requestId,
          });

          const expectedPath = result.removed ? location.rootPath : selectedPath;
          assert.deepEqual(harness.current.selection, location.selection, `${label} selection`);
          assert.deepEqual(harness.current.selectedPath, expectedPath, `${label} path`);
        } finally {
          harness.unmount();
        }
      }
    }
  }
});

test("shared-definition undo does not invert an earlier split move", () => {
  const harness = createEditorSessionHarness();
  try {
    moveSelectedSplitToFront(harness);

    harness.posted.length = 0;
    harness.current.pickSharedDefinitions();
    const pickId = assertPostedRequest(harness, { type: "pickSharedDefinitions" });
    harness.send(editorState({
      splits: ["B", "A"],
      shared: "shared.yaml",
      canUndo: true,
      requestId: pickId,
    }));
    assert.deepEqual(harness.current.selection, { kind: "split", index: 0 });

    harness.posted.length = 0;
    harness.current.runCommand({ type: "undo" });
    const undoId = assertPostedRequest(harness, {
      type: "command",
      command: { type: "undo" },
    });
    harness.send(editorState({
      splits: ["B", "A"],
      shared: null,
      canUndo: true,
      canRedo: true,
      requestId: undoId,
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
      const requestId = assertPostedRequest(harness, scenario.request, scenario.name);
      harness.send(editorState({
        splits: ["B", "A"],
        shared: scenario.after,
        canUndo: true,
        requestId,
      }));
      assert.deepEqual(
        harness.current.selection,
        { kind: "split", index: 0 },
        scenario.name,
      );

      harness.posted.length = 0;
      harness.current.runCommand({ type: "undo" });
      const undoId = assertPostedRequest(harness, {
        type: "command",
        command: { type: "undo" },
      }, scenario.name);
      harness.send(editorState({
        splits: ["B", "A"],
        shared: scenario.before,
        canUndo: true,
        canRedo: true,
        requestId: undoId,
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

      harness.posted.length = 0;
      harness.current.runCommand({ type: "redo" });
      const redoId = assertPostedRequest(harness, {
        type: "command",
        command: { type: "redo" },
      }, scenario.name);
      harness.send(editorState({
        splits: ["B", "A"],
        shared: scenario.after,
        canUndo: true,
        canRedo: false,
        requestId: redoId,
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
      const requestId = assertPostedRequest(harness, scenario.request, scenario.name);
      harness.send({ ...scenario.reply, requestId });

      harness.posted.length = 0;
      harness.current.runCommand({ type: "undo" });
      const undoId = assertPostedRequest(harness, {
        type: "command",
        command: { type: "undo" },
      }, scenario.name);
      harness.send(editorState({
        splits: ["A", "B"],
        shared: scenario.shared,
        canUndo: false,
        canRedo: true,
        requestId: undoId,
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

test("save pruning reconciles selection on undo and redo without a local transition", () => {
  const harness = createEditorSessionHarness();
  try {
    harness.send(editorState({ splits: ["A", "B"], shared: "shared.yaml" }));
    selectSplit(harness, 1);

    harness.posted.length = 0;
    harness.current.runCommand({
      type: "use_condition",
      path: ["start_condition"],
      name: "wait",
    });
    const useId = assertPostedRequest(harness, {
      type: "command",
      command: {
        type: "use_condition",
        path: ["start_condition"],
        name: "wait",
      },
    });
    harness.send(editorState({
      splits: ["A", "B"],
      shared: "shared.yaml",
      canUndo: true,
      requestId: useId,
    }));

    harness.posted.length = 0;
    harness.current.runCommand({ type: "move_split", from: 1, to: 0 });
    const moveId = assertPostedRequest(harness, {
      type: "command",
      command: { type: "move_split", from: 1, to: 0 },
    });
    harness.send(editorState({
      splits: ["B", "A"],
      shared: "shared.yaml",
      canUndo: true,
      requestId: moveId,
    }));
    assert.deepEqual(harness.current.selection, { kind: "split", index: 0 });

    harness.posted.length = 0;
    harness.current.runCommand({ type: "inline_condition", path: ["start_condition"] });
    const inlineId = assertPostedRequest(harness, {
      type: "command",
      command: { type: "inline_condition", path: ["start_condition"] },
    });
    harness.send(editorState({
      splits: ["B", "A"],
      shared: "shared.yaml",
      canUndo: true,
      requestId: inlineId,
    }));

    harness.posted.length = 0;
    const saveId = sendToHost({ type: "save" });
    harness.send(editorState({
      splits: ["B", "A"],
      shared: "shared.yaml",
      canUndo: true,
      requestId: saveId,
    }));

    harness.posted.length = 0;
    harness.current.runCommand({ type: "undo" });
    const undoId = assertPostedRequest(harness, {
      type: "command",
      command: { type: "undo" },
    });
    harness.send(editorState({
      splits: ["A", "B"],
      shared: "shared.yaml",
      canUndo: false,
      canRedo: true,
      requestId: undoId,
    }));
    assert.deepEqual(splitNames(harness), ["A", "B"]);
    assert.deepEqual(harness.current.selection, { kind: "split", index: 1 });

    harness.posted.length = 0;
    harness.current.runCommand({ type: "redo" });
    const redoId = assertPostedRequest(harness, {
      type: "command",
      command: { type: "redo" },
    });
    harness.send(editorState({
      splits: ["B", "A"],
      shared: "shared.yaml",
      canUndo: true,
      canRedo: false,
      requestId: redoId,
    }));
    assert.deepEqual(splitNames(harness), ["B", "A"]);
    assert.deepEqual(harness.current.selection, { kind: "split", index: 0 });
  } finally {
    harness.unmount();
  }
});

test("an interleaved save reply does not consume a shared-definitions pick", () => {
  const harness = createEditorSessionHarness();
  try {
    moveSelectedSplitToFront(harness);

    harness.posted.length = 0;
    const saveId = sendToHost({ type: "save" });
    harness.current.pickSharedDefinitions();
    assert.equal(harness.posted.length, 2);
    const pickId = harness.posted[1].requestId;
    assert.equal(typeof pickId, "number");
    assert.notEqual(pickId, saveId);

    harness.send({
      ...editorState({
        splits: ["B", "A"],
        shared: null,
        canUndo: true,
      }),
      requestId: saveId,
    });
    harness.send({ type: "cancelled", requestId: pickId });

    harness.posted.length = 0;
    harness.current.runCommand({ type: "undo" });
    const undoId = assertPostedRequest(harness, {
      type: "command",
      command: { type: "undo" },
    });
    harness.send(editorState({
      splits: ["A", "B"],
      shared: null,
      canUndo: false,
      canRedo: true,
      requestId: undoId,
    }));
    assert.deepEqual(splitNames(harness), ["A", "B"]);
    assert.deepEqual(harness.current.selection, { kind: "split", index: 1 });
  } finally {
    harness.unmount();
  }
});

test("redo keeps selection on the original duplicate split", () => {
  const empty = { rules: [] };
  const harness = createEditorSessionHarness();
  try {
    harness.send(editorState({ splits: [empty], splitIds: [1] }));
    selectSplit(harness, 0);

    harness.posted.length = 0;
    harness.current.runCommand({ type: "add_split", index: 1 });
    const addId = assertPostedRequest(harness, {
      type: "command",
      command: { type: "add_split", index: 1 },
    });
    harness.send(editorState({
      splits: [empty, empty],
      splitIds: [1, 2],
      canUndo: true,
      requestId: addId,
    }));
    assert.deepEqual(harness.current.selection, { kind: "split", index: 0 });

    harness.posted.length = 0;
    harness.current.runCommand({ type: "undo" });
    const undoId = assertPostedRequest(harness, {
      type: "command",
      command: { type: "undo" },
    });
    harness.send(editorState({
      splits: [empty],
      splitIds: [1],
      canUndo: false,
      canRedo: true,
      requestId: undoId,
    }));
    assert.deepEqual(harness.current.selection, { kind: "split", index: 0 });

    harness.posted.length = 0;
    harness.current.runCommand({ type: "redo" });
    const redoId = assertPostedRequest(harness, {
      type: "command",
      command: { type: "redo" },
    });
    harness.send(editorState({
      splits: [empty, empty],
      splitIds: [1, 2],
      canUndo: true,
      canRedo: false,
      requestId: redoId,
    }));
    assert.deepEqual(harness.current.selection, { kind: "split", index: 0 });
  } finally {
    harness.unmount();
  }
});

test("undo and redo preserve duplicate split identity for removal and moves", () => {
  const empty = { rules: [] };
  const removalHarness = createEditorSessionHarness();
  try {
    removalHarness.send(editorState({
      splits: [empty, empty],
      splitIds: [1, 2],
      canUndo: true,
    }));
    selectSplit(removalHarness, 0);

    removalHarness.posted.length = 0;
    removalHarness.current.runCommand({ type: "remove_split", index: 1 });
    const removeId = assertPostedRequest(removalHarness, {
      type: "command",
      command: { type: "remove_split", index: 1 },
    });
    removalHarness.send(editorState({
      splits: [empty],
      splitIds: [1],
      canUndo: true,
      requestId: removeId,
    }));
    assert.deepEqual(
      removalHarness.current.selection,
      { kind: "split", index: 0 },
    );

    removalHarness.posted.length = 0;
    removalHarness.current.runCommand({ type: "undo" });
    const undoId = assertPostedRequest(removalHarness, {
      type: "command",
      command: { type: "undo" },
    });
    removalHarness.send(editorState({
      splits: [empty, empty],
      splitIds: [1, 2],
      canUndo: false,
      canRedo: true,
      requestId: undoId,
    }));
    assert.deepEqual(
      removalHarness.current.selection,
      { kind: "split", index: 0 },
    );
  } finally {
    removalHarness.unmount();
  }

  const moveHarness = createEditorSessionHarness();
  try {
    moveHarness.send(editorState({
      splits: [empty, empty, empty],
      splitIds: [1, 2, 3],
      canUndo: true,
    }));
    selectSplit(moveHarness, 0);

    moveHarness.posted.length = 0;
    moveHarness.current.runCommand({ type: "move_split", from: 0, to: 2 });
    const moveId = assertPostedRequest(moveHarness, {
      type: "command",
      command: { type: "move_split", from: 0, to: 2 },
    });
    moveHarness.send(editorState({
      splits: [empty, empty, empty],
      splitIds: [2, 3, 1],
      canUndo: true,
      requestId: moveId,
    }));
    assert.deepEqual(moveHarness.current.selection, { kind: "split", index: 2 });

    moveHarness.posted.length = 0;
    moveHarness.current.runCommand({ type: "undo" });
    const undoId = assertPostedRequest(moveHarness, {
      type: "command",
      command: { type: "undo" },
    });
    moveHarness.send(editorState({
      splits: [empty, empty, empty],
      splitIds: [1, 2, 3],
      canUndo: false,
      canRedo: true,
      requestId: undoId,
    }));
    assert.deepEqual(moveHarness.current.selection, { kind: "split", index: 0 });

    moveHarness.posted.length = 0;
    moveHarness.current.runCommand({ type: "redo" });
    const redoId = assertPostedRequest(moveHarness, {
      type: "command",
      command: { type: "redo" },
    });
    moveHarness.send(editorState({
      splits: [empty, empty, empty],
      splitIds: [2, 3, 1],
      canUndo: true,
      canRedo: false,
      requestId: redoId,
    }));
    assert.deepEqual(moveHarness.current.selection, { kind: "split", index: 2 });
  } finally {
    moveHarness.unmount();
  }
});

test("a failed shared-definitions clear keeps a queued asset callback", () => {
  const harness = createEditorSessionHarness();
  try {
    harness.send(editorState({ shared: "shared.yaml" }));
    harness.posted.length = 0;
    harness.current.clearSharedDefinitions();
    assert.equal(harness.posted.length, 1);
    const clearId = harness.posted[0].requestId;
    assert.equal(typeof clearId, "number");
    assert.deepEqual(
      { ...harness.posted[0], requestId: undefined },
      { type: "clearSharedDefinitions", requestId: undefined },
    );

    const applied = [];
    harness.current.addAsset((asset) => applied.push(asset));
    assert.equal(harness.posted.length, 2);
    const assetId = harness.posted[1].requestId;
    assert.equal(typeof assetId, "number");
    assert.notEqual(assetId, clearId);
    assert.deepEqual(
      { ...harness.posted[1], requestId: undefined },
      { type: "addAsset", requestId: undefined },
    );

    harness.send({
      type: "error",
      message: "could not clear shared definitions",
      requestId: clearId,
    });
    harness.send({
      type: "assetAdded",
      asset: "Asset/mismatched.png",
      requestId: clearId,
    });
    assert.deepEqual(applied, []);

    harness.send({
      type: "assetAdded",
      asset: "Asset/source.png",
      requestId: assetId,
    });
    assert.deepEqual(applied, ["Asset/source.png"]);
  } finally {
    harness.unmount();
  }
});

test("a state-publication error still delivers the matching asset acknowledgment", () => {
  const harness = createEditorSessionHarness();
  try {
    harness.posted.length = 0;
    const applied = [];
    harness.current.addAsset((asset) => applied.push(asset));
    const assetId = assertPostedRequest(harness, { type: "addAsset" });

    harness.send({
      type: "error",
      message: "could not list workspace scenarios",
      scope: "state",
      requestId: assetId,
    });
    harness.send({
      type: "assetAdded",
      asset: "Asset/source.png",
      requestId: assetId,
    });
    assert.deepEqual(applied, ["Asset/source.png"]);
  } finally {
    harness.unmount();
  }
});

test("an asset import error cancels only its matching queued callback", () => {
  const harness = createEditorSessionHarness();
  try {
    harness.posted.length = 0;
    const applied = [];
    harness.current.addAsset((asset) => applied.push(["first", asset]));
    const firstId = assertPostedRequest(harness, { type: "addAsset" });

    harness.posted.length = 0;
    harness.current.addAsset((asset) => applied.push(["second", asset]));
    const secondId = assertPostedRequest(harness, { type: "addAsset" });

    harness.send({
      type: "error",
      message: "could not import image",
      requestId: firstId,
    });
    harness.send({
      type: "assetAdded",
      asset: "Asset/first.png",
      requestId: firstId,
    });
    harness.send({
      type: "assetAdded",
      asset: "Asset/second.png",
      requestId: secondId,
    });
    assert.deepEqual(applied, [["second", "Asset/second.png"]]);
  } finally {
    harness.unmount();
  }
});

test("pruned undo remaps selection by split identity across several edits", () => {
  const harness = createEditorSessionHarness();
  try {
    harness.send(editorState({
      splits: ["C", "B", "A"],
      splitIds: [3, 2, 1],
      canUndo: true,
    }));
    selectSplit(harness, 2);

    harness.posted.length = 0;
    harness.current.runCommand({ type: "undo" });
    const undoId = assertPostedRequest(harness, {
      type: "command",
      command: { type: "undo" },
    });
    harness.send(editorState({
      splits: ["A", "B", "C"],
      splitIds: [1, 2, 3],
      canUndo: false,
      canRedo: true,
      requestId: undoId,
    }));
    assert.deepEqual(harness.current.selection, { kind: "split", index: 0 });
  } finally {
    harness.unmount();
  }
});

test("pruned undo clears a nested rule selection when the replacement split disappears", () => {
  const harness = createEditorSessionHarness();
  try {
    const empty = { rules: [] };
    const withRule = {
      rules: [{ condition: { type: "elapsed" }, action: "split" }],
    };
    harness.send(editorState({
      splits: [empty, empty, withRule],
      splitIds: [1, 2, 4],
      canUndo: true,
    }));
    harness.current.select({ kind: "rule", split: 2, rule: 0 });
    harness.flush();
    assert.deepEqual(harness.current.selectedPath, [
      "splits",
      2,
      "rules",
      0,
      "condition",
    ]);

    harness.posted.length = 0;
    harness.current.runCommand({ type: "undo" });
    const undoId = assertPostedRequest(harness, {
      type: "command",
      command: { type: "undo" },
    });
    harness.send(editorState({
      splits: [empty, empty, empty],
      splitIds: [1, 2, 3],
      canUndo: false,
      canRedo: true,
      requestId: undoId,
    }));
    assert.deepEqual(harness.current.selection, { kind: "split", index: 2 });
    assert.equal(harness.current.selectedPath, null);
  } finally {
    harness.unmount();
  }
});

test("pruned undo and redo validate remapped condition child paths", () => {
  const firstChild = { type: "elapsed", duration: "1s" };
  const removedChild = { type: "elapsed", duration: "2s" };
  const expanded = {
    rules: [{
      condition: { type: "all", conditions: [firstChild, removedChild] },
      action: "continue",
    }],
  };
  const reduced = {
    rules: [{
      condition: { type: "all", conditions: [firstChild] },
      action: "continue",
    }],
  };
  const empty = { rules: [] };

  for (const action of ["undo", "redo"]) {
    const harness = createEditorSessionHarness();
    try {
      harness.send(editorState({
        splits: [expanded, empty],
        splitIds: [2, 1],
        canUndo: true,
        canRedo: true,
      }));
      harness.current.select(
        { kind: "rule", split: 0, rule: 0 },
        ["splits", 0, "rules", 0, "condition", "conditions", 1],
      );
      harness.flush();
      assert.deepEqual(harness.current.selectedPath, [
        "splits",
        0,
        "rules",
        0,
        "condition",
        "conditions",
        1,
      ]);

      harness.posted.length = 0;
      harness.current.runCommand({ type: action });
      const requestId = assertPostedRequest(harness, {
        type: "command",
        command: { type: action },
      }, action);
      harness.send(editorState({
        splits: [empty, reduced],
        splitIds: [1, 2],
        canUndo: false,
        canRedo: false,
        requestId,
      }));

      assert.deepEqual(
        harness.current.selection,
        { kind: "rule", split: 1, rule: 0 },
        action,
      );
      assert.deepEqual(
        harness.current.selectedPath,
        ["splits", 1, "rules", 0, "condition"],
        action,
      );
    } finally {
      harness.unmount();
    }
  }
});

test("a cancelled asset import retires only its queued callback before a later import", () => {
  const harness = createEditorSessionHarness();
  try {
    harness.posted.length = 0;
    const applied = [];
    harness.current.addAsset((asset) => applied.push(["first", asset]));
    const firstId = assertPostedRequest(harness, { type: "addAsset" });
    harness.send({ type: "cancelled", requestId: firstId });

    harness.posted.length = 0;
    harness.current.addAsset((asset) => applied.push(["second", asset]));
    const secondId = assertPostedRequest(harness, { type: "addAsset" });
    harness.send({
      type: "assetAdded",
      asset: "Asset/second.png",
      requestId: secondId,
    });
    harness.send({
      type: "assetAdded",
      asset: "Asset/stale.png",
    });
    assert.deepEqual(applied, [["second", "Asset/second.png"]]);
  } finally {
    harness.unmount();
  }
});
