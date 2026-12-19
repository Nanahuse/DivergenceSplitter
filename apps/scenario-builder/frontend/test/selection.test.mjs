import test from "node:test";
import assert from "node:assert/strict";

import {
  adjustSelectionForSplitIdentity,
  adjustSelectionForSplitMutation,
  adjustSelectionForSplitStateChange,
  inferSplitMutation,
  inverseSplitMutation,
  reconcileSelectedConditionPath,
  selectedSplitIndex,
} from "../src/selection.ts";

const rulePath = ["splits", 1, "rules", 0, "condition"];
const splitPath = ["splits", 1];

test("selected split is reported for split and nested rule selections", () => {
  assert.equal(selectedSplitIndex(null), null);
  assert.equal(
    selectedSplitIndex({ kind: "condition-definition", name: "ready" }),
    null,
  );
  assert.equal(selectedSplitIndex({ kind: "split", index: 2 }), 2);
  assert.equal(
    selectedSplitIndex({ kind: "rule", split: 1, rule: 0 }),
    1,
  );
  assert.equal(
    selectedSplitIndex({ kind: "sequence-rule", split: 3, rule: 2, step: 1 }),
    3,
  );
});

test("condition edits leave the selection unchanged", () => {
  const selection = { kind: "rule", split: 1, rule: 0 };
  const result = adjustSelectionForSplitMutation(
    selection,
    rulePath,
    null,
    3,
  );
  assert.equal(result.selection, selection);
  assert.equal(result.selectedPath, rulePath);
});

test("removing the selected rule selects the next split", () => {
  const result = adjustSelectionForSplitMutation(
    { kind: "rule", split: 1, rule: 0 },
    rulePath,
    { kind: "remove", index: 1 },
    2,
  );
  assert.deepEqual(result.selection, { kind: "split", index: 1 });
  assert.equal(result.selectedPath, null);
});

test("removing the last selected split selects the previous split", () => {
  const result = adjustSelectionForSplitMutation(
    { kind: "split", index: 2 },
    null,
    { kind: "remove", index: 2 },
    2,
  );
  assert.deepEqual(result.selection, { kind: "split", index: 1 });
  assert.equal(result.selectedPath, null);
});

test("removing the only split clears the selection", () => {
  const result = adjustSelectionForSplitMutation(
    { kind: "split", index: 0 },
    null,
    { kind: "remove", index: 0 },
    0,
  );
  assert.equal(result.selection, null);
  assert.equal(result.selectedPath, null);
});

test("removing an earlier split shifts the selected index and path", () => {
  const result = adjustSelectionForSplitMutation(
    { kind: "sequence-rule", split: 2, rule: 0, step: 1 },
    ["splits", 2, "rules", 0, "sequence", 1, "condition"],
    { kind: "remove", index: 0 },
    2,
  );
  assert.deepEqual(result.selection, {
    kind: "sequence-rule",
    split: 1,
    rule: 0,
    step: 1,
  });
  assert.equal(result.selectedPath[1], 1);
});

test("adding before the selection shifts it and adding after does not", () => {
  const before = adjustSelectionForSplitMutation(
    { kind: "rule", split: 1, rule: 0 },
    rulePath,
    { kind: "add", index: 0 },
    3,
  );
  assert.equal(before.selection.split, 2);
  assert.equal(before.selectedPath[1], 2);

  const after = adjustSelectionForSplitMutation(
    { kind: "rule", split: 1, rule: 0 },
    rulePath,
    { kind: "add", index: 2 },
    3,
  );
  assert.equal(after.selection.split, 1);
  assert.equal(after.selectedPath[1], 1);
});

test("moving the selected split tracks the destination", () => {
  const result = adjustSelectionForSplitMutation(
    { kind: "split", index: 1 },
    splitPath,
    { kind: "move", from: 1, to: 3 },
    4,
  );
  assert.deepEqual(result.selection, { kind: "split", index: 3 });
  assert.equal(result.selectedPath[1], 3);
});

test("moving another split keeps the selected split identity", () => {
  const result = adjustSelectionForSplitMutation(
    { kind: "rule", split: 2, rule: 0 },
    ["splits", 2, "rules", 0, "condition"],
    { kind: "move", from: 0, to: 3 },
    4,
  );
  assert.equal(result.selection.split, 1);
  assert.equal(result.selectedPath[1], 1);
});

test("undone moves restore the tracked index", () => {
  const moved = adjustSelectionForSplitMutation(
    { kind: "split", index: 2 },
    ["splits", 2],
    { kind: "move", from: 0, to: 3 },
    4,
  );
  assert.equal(moved.selection.index, 1);
  const undone = adjustSelectionForSplitMutation(
    moved.selection,
    moved.selectedPath,
    inverseSplitMutation({ kind: "move", from: 0, to: 3 }),
    4,
  );
  assert.equal(undone.selection.index, 2);
  assert.equal(undone.selectedPath[1], 2);
});

test("differs split snapshots to recover add, remove, move, and content edits", () => {
  const first = { rules: [] };
  const second = { rules: [{ condition: { type: "elapsed" }, action: "A" }] };
  const third = { rules: [{ condition: { type: "elapsed" }, action: "B" }] };

  assert.deepEqual(
    inferSplitMutation([first, second], [first, second, third]),
    { kind: "add", index: 2 },
  );
  assert.deepEqual(
    inferSplitMutation([first, second, third], [first, third]),
    { kind: "remove", index: 1 },
  );
  const reordered = inferSplitMutation([second, first], [first, second]);
  assert.equal(reordered?.kind, "move");
  const moved = [second, first];
  const [item] = moved.splice(reordered.from, 1);
  moved.splice(reordered.to, 0, item);
  assert.deepEqual(moved, [first, second]);

  assert.equal(
    inferSplitMutation(
      [{ rules: [] }, second],
      [{ rules: [] }, third],
    ),
    null,
  );
});

test("uses split identities to disambiguate duplicate native split shapes", () => {
  const empty = { rules: [] };
  const withRule = { rules: [{ condition: { type: "elapsed" }, action: "A" }] };

  assert.deepEqual(
    inferSplitMutation([empty], [empty, empty], [1], [1, 2]),
    { kind: "add", index: 1 },
  );
  assert.deepEqual(
    inferSplitMutation([empty, empty], [empty], [1, 2], [1]),
    { kind: "remove", index: 1 },
  );
  assert.deepEqual(
    inferSplitMutation(
      [empty, empty, empty],
      [empty, empty, empty],
      [1, 2, 3],
      [2, 3, 1],
    ),
    { kind: "move", from: 0, to: 2 },
  );
  assert.equal(
    inferSplitMutation([empty, empty, empty], [empty, empty, empty]),
    null,
  );
  assert.equal(
    inferSplitMutation([empty], [withRule], [1], [1]),
    null,
  );
});

test("reconciles selection by split identity across multiple structural edits", () => {
  const result = adjustSelectionForSplitIdentity(
    { kind: "rule", split: 2, rule: 1 },
    ["splits", 2, "rules", 1, "condition"],
    [3, 2, 1],
    [1, 2, 3],
  );
  assert.deepEqual(result.selection, { kind: "rule", split: 0, rule: 1 });
  assert.deepEqual(
    result.selectedPath,
    ["splits", 0, "rules", 1, "condition"],
  );
});

test("clears a nested selection path when the selected split identity disappears", () => {
  const result = adjustSelectionForSplitIdentity(
    { kind: "sequence-rule", split: 2, rule: 0, step: 1 },
    ["splits", 2, "rules", 0, "sequence", 1, "condition"],
    [1, 2, 4],
    [1, 2, 3],
  );
  assert.deepEqual(result.selection, { kind: "split", index: 2 });
  assert.equal(result.selectedPath, null);

  const shortened = adjustSelectionForSplitIdentity(
    { kind: "split", index: 2 },
    null,
    [1, 2, 4],
    [1, 2],
  );
  assert.deepEqual(shortened.selection, { kind: "split", index: 1 });
  assert.equal(shortened.selectedPath, null);
});

test("reconciles state changes by identity and falls back for legacy snapshots", () => {
  const empty = { rules: [] };
  const reordered = adjustSelectionForSplitStateChange(
    { kind: "split", index: 2 },
    null,
    [empty, empty, empty],
    [empty, empty, empty],
    [3, 2, 1],
    [1, 2, 3],
  );
  assert.deepEqual(reordered.selection, { kind: "split", index: 0 });

  const first = { rules: [{ action: "first" }] };
  const second = { rules: [{ action: "second" }] };
  const inferred = adjustSelectionForSplitStateChange(
    { kind: "split", index: 1 },
    null,
    [first, second],
    [second, first],
  );
  assert.deepEqual(inferred.selection, { kind: "split", index: 0 });

  const hinted = adjustSelectionForSplitStateChange(
    { kind: "split", index: 0 },
    null,
    [empty],
    [empty, empty],
    null,
    null,
    { kind: "add", index: 1 },
  );
  assert.deepEqual(hinted.selection, { kind: "split", index: 0 });
});

test("falls back to the rule root when a remapped condition child disappears", () => {
  const firstChild = { type: "elapsed", duration: "1s" };
  const removedChild = { type: "elapsed", duration: "2s" };
  const previous = [
    {
      rules: [{
        condition: { type: "all", conditions: [firstChild, removedChild] },
        action: "continue",
      }],
    },
    { rules: [] },
  ];
  const next = [
    { rules: [] },
    {
      rules: [{
        condition: { type: "all", conditions: [firstChild] },
        action: "continue",
      }],
    },
  ];

  const result = adjustSelectionForSplitStateChange(
    { kind: "rule", split: 0, rule: 0 },
    ["splits", 0, "rules", 0, "condition", "conditions", 1],
    previous,
    next,
    [2, 1],
    [1, 2],
  );

  assert.deepEqual(result.selection, { kind: "rule", split: 1, rule: 0 });
  assert.deepEqual(result.selectedPath, ["splits", 1, "rules", 0, "condition"]);
});

test("falls back to the nearest surviving nested condition", () => {
  const previous = [{
    rules: [{
      condition: {
        type: "not",
        condition: { type: "elapsed", duration: "1s" },
      },
      action: "continue",
    }],
  }];
  const next = [{
    rules: [{
      condition: {
        type: "not",
        condition: { type: "elapsed" },
      },
      action: "continue",
    }],
  }];

  const result = adjustSelectionForSplitStateChange(
    { kind: "rule", split: 0, rule: 0 },
    ["splits", 0, "rules", 0, "condition", "condition", "duration"],
    previous,
    next,
    [5],
    [5],
  );

  assert.deepEqual(result.selection, { kind: "rule", split: 0, rule: 0 });
  assert.deepEqual(
    result.selectedPath,
    ["splits", 0, "rules", 0, "condition", "condition"],
  );
});

test("keeps a valid remapped descendant path in the destination state", () => {
  const firstChild = { type: "elapsed", duration: "1s" };
  const secondChild = { type: "elapsed", duration: "2s" };
  const moved = {
    rules: [{
      condition: { type: "all", conditions: [firstChild, secondChild] },
      action: "continue",
    }],
  };

  const result = adjustSelectionForSplitStateChange(
    { kind: "rule", split: 0, rule: 0 },
    ["splits", 0, "rules", 0, "condition", "conditions", 1, "duration"],
    [moved, { rules: [] }],
    [{ rules: [] }, moved],
    [4, 3],
    [3, 4],
  );

  assert.deepEqual(result.selection, { kind: "rule", split: 1, rule: 0 });
  assert.deepEqual(result.selectedPath, [
    "splits",
    1,
    "rules",
    0,
    "condition",
    "conditions",
    1,
    "duration",
  ]);
});

test("validates selected children against resolved shared rule trees", () => {
  const firstChild = { type: "elapsed", duration: "1s" };
  const secondChild = { type: "elapsed", duration: "2s" };
  const fullRoot = { type: "all", conditions: [firstChild, secondChild] };
  const reducedRoot = { type: "all", conditions: [firstChild] };

  for (const kind of ["rule", "sequence"]) {
    const makeSplit = (resolvedRoot) => {
      const rule = {
        condition: { use: "timed" },
        condition_resolved: resolvedRoot,
        action: "continue",
      };
      return { rules: kind === "rule" ? [rule] : [{ sequence: [rule] }] };
    };
    const selection = kind === "rule"
      ? { kind: "rule", split: 0, rule: 0 }
      : { kind: "sequence-rule", split: 0, rule: 0, step: 0 };
    const rootPath = kind === "rule"
      ? ["splits", 0, "rules", 0, "condition"]
      : ["splits", 0, "rules", 0, "sequence", 0, "condition"];
    const selectedPath = [...rootPath, "conditions", 1];

    const preserved = adjustSelectionForSplitStateChange(
      selection,
      selectedPath,
      [makeSplit(fullRoot)],
      [makeSplit(fullRoot)],
      [8],
      [8],
    );
    assert.deepEqual(preserved.selectedPath, selectedPath, `${kind} preserved`);

    const removed = adjustSelectionForSplitStateChange(
      selection,
      selectedPath,
      [makeSplit(fullRoot)],
      [makeSplit(reducedRoot)],
      [8],
      [8],
    );
    assert.deepEqual(removed.selectedPath, rootPath, `${kind} removed`);
  }
});

function scenarioDocument({
  conditions = [],
  start_condition = null,
  start_condition_resolved = null,
  reset_condition = null,
  reset_condition_resolved = null,
  incomplete_condition = null,
  incomplete_condition_resolved = null,
} = {}) {
  return {
    path: "",
    dirty: false,
    shared_definitions: "shared.yaml",
    extra_root: {},
    condition_usages: [],
    definitions: { conditions, detectors: [] },
    start_condition,
    start_condition_resolved,
    reset_condition,
    reset_condition_resolved,
    incomplete_condition,
    incomplete_condition_resolved,
    splits: [],
    split_ids: [],
  };
}

function externalConditionDefinition(name, condition, conditionResolved = condition) {
  return {
    name,
    parameters: [],
    condition,
    condition_resolved: conditionResolved,
    read_only: true,
    external: true,
  };
}

test("reconciles selected children against displayed special and definition trees", () => {
  const firstChild = { type: "elapsed", duration: "1s" };
  const secondChild = { type: "elapsed", duration: "2s" };
  const fullRoot = { type: "all", conditions: [firstChild, secondChild] };
  const reducedRoot = { type: "all", conditions: [firstChild] };
  const changedFirstChild = {
    type: "all",
    conditions: [{ type: "elapsed" }, secondChild],
  };

  for (const name of ["start_condition", "reset_condition", "incomplete_condition"]) {
    const resolvedField = `${name}_resolved`;
    const selection = { kind: "special", name };
    const rootPath = [name];
    const selectedPath = [...rootPath, "conditions", 1];

    const preserved = reconcileSelectedConditionPath(
      selection,
      selectedPath,
      scenarioDocument({
        [name]: { use: "timed" },
        [resolvedField]: fullRoot,
      }),
    );
    assert.deepEqual(preserved.selectedPath, selectedPath, `${name} preserved`);

    const removed = reconcileSelectedConditionPath(
      selection,
      selectedPath,
      scenarioDocument({
        [name]: { use: "timed" },
        [resolvedField]: reducedRoot,
      }),
    );
    assert.deepEqual(removed.selectedPath, rootPath, `${name} removed`);

    const nested = reconcileSelectedConditionPath(
      selection,
      [...rootPath, "conditions", 0, "duration"],
      scenarioDocument({
        [name]: { use: "timed" },
        [resolvedField]: changedFirstChild,
      }),
    );
    assert.deepEqual(
      nested.selectedPath,
      [...rootPath, "conditions", 0],
      `${name} nearest surviving condition`,
    );
  }

  const selection = { kind: "condition-definition", name: "external_condition" };
  const rootPath = ["definitions", "conditions", "external_condition"];
  const selectedPath = [...rootPath, "conditions", 1];

  const preserved = reconcileSelectedConditionPath(
    selection,
    selectedPath,
    scenarioDocument({
      conditions: [externalConditionDefinition(
        "external_condition",
        fullRoot,
        reducedRoot,
      )],
    }),
  );
  assert.deepEqual(preserved.selectedPath, selectedPath, "raw tree preserved");

  const removed = reconcileSelectedConditionPath(
    selection,
    selectedPath,
    scenarioDocument({
      conditions: [externalConditionDefinition(
        "external_condition",
        reducedRoot,
        fullRoot,
      )],
    }),
  );
  assert.deepEqual(removed.selectedPath, rootPath, "raw tree removed");

  const nested = reconcileSelectedConditionPath(
    selection,
    [...rootPath, "conditions", 0, "duration"],
    scenarioDocument({
      conditions: [externalConditionDefinition(
        "external_condition",
        changedFirstChild,
        fullRoot,
      )],
    }),
  );
  assert.deepEqual(
    nested.selectedPath,
    [...rootPath, "conditions", 0],
    "raw tree nearest surviving condition",
  );
});
