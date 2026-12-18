import test from "node:test";
import assert from "node:assert/strict";

import { conditionInspectorRoots } from "../src/conditionExposure.ts";
import {
  buildNestedConditionUsageActions,
  buildPropertyActions,
} from "../src/conditionPropertyActions.ts";
import { isDefinitionReadOnly } from "../src/model.ts";

const schema = { conditionFields: {}, detectorFields: {} };

function makeDocument() {
  return {
    path: "/workspace/scenario.yaml",
    dirty: false,
    shared_definitions: "shared-definitions.yaml",
    extra_root: {},
    condition_usages: [],
    definitions: {
      conditions: [
        {
          name: "ext_cond",
          read_only: true,
          external: true,
          parameters: [{ name: "threshold", default: 0.5 }],
          condition: {
            type: "detected",
            minimum_score: { $param: "threshold" },
            detector: { type: "mean_brightness" },
          },
          condition_resolved: {
            type: "detected",
            minimum_score: 0.5,
            detector: { type: "mean_brightness" },
          },
        },
        {
          name: "local_cond",
          read_only: false,
          external: false,
          parameters: [],
          condition: { use: "ext_cond", with: { threshold: 0.8 } },
          condition_resolved: {
            type: "detected",
            minimum_score: 0.8,
            detector: { type: "mean_brightness" },
          },
        },
      ],
      detectors: [],
    },
    start_condition: { use: "ext_cond", with: { threshold: 0.6 } },
    start_condition_resolved: {
      type: "detected",
      minimum_score: 0.6,
      detector: { type: "mean_brightness" },
    },
    reset_condition: null,
    reset_condition_resolved: null,
    incomplete_condition: null,
    incomplete_condition_resolved: null,
    splits: [],
  };
}

function makeContext(document, rootPath, sent) {
  return {
    document,
    schema,
    workspace: null,
    rootPath,
    sendCommand: (command) => sent.push(command),
  };
}

test("isDefinitionReadOnly recognizes external definitions only", () => {
  assert.equal(isDefinitionReadOnly({ read_only: true, external: true }), true);
  assert.equal(isDefinitionReadOnly({ read_only: true }), true);
  assert.equal(isDefinitionReadOnly({ external: true }), true);
  assert.equal(isDefinitionReadOnly({ read_only: false, external: false }), false);
  assert.equal(isDefinitionReadOnly(undefined), false);
});

test("external condition definition cannot be edited", () => {
  const document = makeDocument();
  const rootPath = ["definitions", "conditions", "ext_cond"];
  const sent = [];
  const roots = conditionInspectorRoots(document, "definition-condition", rootPath);
  const actions = buildPropertyActions(
    makeContext(document, rootPath, sent),
    "definition-condition",
    [],
    roots,
  );

  assert.equal(actions.readOnly([]), true);
  assert.equal(actions.readOnly(["minimum_score"]), true);
  assert.equal(actions.structureEditable([]), false);
  assert.equal(actions.changeConditionType, undefined);
  assert.equal(actions.changeDetectorType, undefined);
  assert.equal(actions.useDetector, undefined);
  assert.equal(actions.inlineDetector, undefined);
  assert.equal(actions.setDetectorUsage, undefined);
  assert.equal(actions.resetDetectorUsage, undefined);
  assert.equal(actions.toggleExposure, undefined);
  assert.equal(actions.canExpose(["minimum_score"]), false);

  actions.set(["minimum_score"], 0.7);
  actions.remove?.(["minimum_score"]);
  assert.deepEqual(sent, []);
});

test("local condition definition remains editable", () => {
  const document = makeDocument();
  document.definitions.conditions.push({
    name: "plain_local",
    read_only: false,
    external: false,
    parameters: [],
    condition: { type: "elapsed", duration: "1s" },
    condition_resolved: { type: "elapsed", duration: "1s" },
  });
  const rootPath = ["definitions", "conditions", "plain_local"];
  const sent = [];
  const roots = conditionInspectorRoots(document, "definition-condition", rootPath);
  const actions = buildPropertyActions(
    makeContext(document, rootPath, sent),
    "definition-condition",
    [],
    roots,
  );

  assert.equal(actions.readOnly(["duration"]), false);
  assert.equal(actions.structureEditable([]), true);
  actions.changeConditionType?.("hold");
  assert.equal(sent[0]?.type, "set_condition_type");
});

test("scenario usage of an external definition keeps overrides editable", () => {
  const document = makeDocument();
  const rootPath = ["start_condition"];
  const sent = [];
  const roots = conditionInspectorRoots(document, "usage-condition", rootPath);
  const actions = buildPropertyActions(
    makeContext(document, rootPath, sent),
    "usage-condition",
    [],
    roots,
  );

  assert.equal(actions.readOnly(["type"]), true);
  assert.equal(actions.readOnly(["minimum_score"]), false);
  assert.equal(actions.structureEditable([]), false);
  actions.set(["minimum_score"], 0.7);
  actions.reset?.(["minimum_score"]);
  assert.deepEqual(
    sent.map((command) => command.type),
    ["set_usage_setting", "reset_usage_setting"],
  );
});

test("nested usage inside an external definition cannot be edited", () => {
  const document = makeDocument();
  document.definitions.conditions.push({
    name: "ext_parent",
    read_only: true,
    external: true,
    parameters: [],
    condition: {
      type: "all",
      conditions: [{ use: "ext_cond", with: { threshold: 0.8 } }],
    },
    condition_resolved: {
      type: "all",
      conditions: [{
        type: "detected",
        minimum_score: 0.8,
        detector: { type: "mean_brightness" },
      }],
    },
  });
  const rootPath = ["definitions", "conditions", "ext_parent"];
  const usagePath = [...rootPath, "conditions", 0];
  const sent = [];
  const actions = buildNestedConditionUsageActions(
    makeContext(document, rootPath, sent),
    "definition-condition",
    usagePath,
    { use: "ext_cond", with: { threshold: 0.8 } },
  );

  assert.equal(actions.readOnly(["minimum_score"]), true);
  assert.equal(actions.canExpose(["minimum_score"]), false);
  assert.equal(actions.toggleExposure, undefined);
  assert.equal(actions.reset, undefined);
  actions.set(["minimum_score"], 0.6);
  assert.deepEqual(sent, []);
});

test("nested usage inside a local definition keeps overrides editable", () => {
  const document = makeDocument();
  document.definitions.conditions.push({
    name: "local_parent",
    read_only: false,
    external: false,
    parameters: [],
    condition: {
      type: "all",
      conditions: [{ use: "ext_cond", with: { threshold: 0.8 } }],
    },
    condition_resolved: {
      type: "all",
      conditions: [{
        type: "detected",
        minimum_score: 0.8,
        detector: { type: "mean_brightness" },
      }],
    },
  });
  const rootPath = ["definitions", "conditions", "local_parent"];
  const usagePath = [...rootPath, "conditions", 0];
  const sent = [];
  const actions = buildNestedConditionUsageActions(
    makeContext(document, rootPath, sent),
    "definition-condition",
    usagePath,
    { use: "ext_cond", with: { threshold: 0.8 } },
  );

  assert.equal(actions.readOnly(["minimum_score"]), false);
  actions.set(["minimum_score"], 0.6);
  assert.equal(sent[0]?.type, "set_usage_setting");
  assert.equal(sent[0]?.path, usagePath);
});
