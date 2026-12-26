import test from "node:test";
import assert from "node:assert/strict";

import { conditionInspectorRoots } from "../src/conditionExposure.ts";
import {
  buildDetectorUsageActions,
  buildNestedConditionUsageActions,
  buildPropertyActions,
  parentDetectorActionsRequired,
} from "../src/conditionPropertyActions.ts";
import {
  exposureControl,
  schemaFieldRemoveControl,
} from "../src/conditionSettingsUtils.ts";
import { isDefinitionReadOnly, pathKey } from "../src/model.ts";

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

function makeContext(document, rootPath, sent, fieldSchema = schema) {
  return {
    document,
    schema: fieldSchema,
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

function addSharedDetector(document) {
  document.definitions.detectors.push({
    name: "shared_det",
    read_only: true,
    external: true,
    parameters: [{ name: "hash_size", default: 16 }],
    detector: {
      type: "difference_hash_similarity",
      hash_size: { $param: "hash_size" },
    },
    detector_resolved: {
      type: "difference_hash_similarity",
      hash_size: 16,
    },
  });
}

test("local condition detector usage edits and resets its own literal override", () => {
  const document = makeDocument();
  addSharedDetector(document);
  document.definitions.conditions.push({
    name: "local_detector_cond",
    read_only: false,
    external: false,
    parameters: [],
    condition: {
      type: "detected",
      minimum_score: 0.9,
      detector: { use: "shared_det", with: { hash_size: 16 } },
    },
    condition_resolved: {
      type: "detected",
      minimum_score: 0.9,
      detector: { type: "difference_hash_similarity", hash_size: 16 },
    },
  });
  const rootPath = ["definitions", "conditions", "local_detector_cond"];
  const sent = [];
  const roots = conditionInspectorRoots(document, "definition-condition", rootPath);
  const actions = buildPropertyActions(
    makeContext(document, rootPath, sent),
    "definition-condition",
    [],
    roots,
  );
  assert.equal(parentDetectorActionsRequired(actions), false);

  const routing = buildDetectorUsageActions(
    actions,
    ["detector"],
    roots.rawRoot.detector,
    document.definitions.conditions.at(-1).condition_resolved.detector,
    "shared_det",
  );
  assert.equal(routing.nested.overrides.has(pathKey(["hash_size"])), true);
  const target = routing.fieldActions(["hash_size"]);
  assert.equal(target.actions, routing.nested);
  assert.deepEqual(target.path, ["hash_size"]);
  assert.equal(target.actions.readOnly(target.path), false);

  target.actions.set(target.path, 32);
  assert.deepEqual(sent, [{
    type: "set_detector_usage_setting",
    path: [...rootPath, "detector"],
    setting_path: ["hash_size"],
    value: 32,
  }]);
  target.actions.reset?.(target.path);
  assert.deepEqual(sent.at(-1), {
    type: "reset_detector_usage_setting",
    path: [...rootPath, "detector"],
    setting_path: ["hash_size"],
  });
  assert.equal(actions.inlineDetector !== undefined, true);
  assert.equal(actions.structureEditable(["detector"]), false);
  assert.equal(target.actions.inlineDetector, undefined);
  assert.equal(target.actions.canExpose(target.path), true);
  assert.equal(target.actions.isExposed(target.path), false);
  const control = exposureControl(target.actions, target.path);
  assert.equal(control?.exposed, false);
  assert.equal(control?.disabled, false);
  control?.onChange(true);
  assert.deepEqual(sent.at(-1), {
    type: "expose_parameter",
    kind: "condition",
    name: "local_detector_cond",
    setting_path: ["detector", "hash_size"],
  });
});

test("missing optional detector field can be exposed from a local condition", () => {
  const document = makeDocument();
  document.definitions.detectors.push({
    name: "shared_det_optional",
    read_only: true,
    external: true,
    parameters: [
      { name: "hash_size", default: 16 },
      { name: "extra_threshold", default: 0.7 },
    ],
    detector: {
      type: "difference_hash_similarity",
      hash_size: { $param: "hash_size" },
      extra_threshold: { $param: "extra_threshold" },
    },
    detector_resolved: {
      type: "difference_hash_similarity",
      hash_size: 16,
      extra_threshold: 0.7,
    },
  });
  document.definitions.conditions.push({
    name: "local_detector_optional_cond",
    read_only: false,
    external: false,
    parameters: [],
    condition: {
      type: "detected",
      minimum_score: 0.9,
      detector: { use: "shared_det_optional", with: { hash_size: 16 } },
    },
    condition_resolved: {
      type: "detected",
      minimum_score: 0.9,
      detector: {
        type: "difference_hash_similarity",
        hash_size: 16,
        extra_threshold: 0.7,
      },
    },
  });
  const rootPath = ["definitions", "conditions", "local_detector_optional_cond"];
  const sent = [];
  const roots = conditionInspectorRoots(document, "definition-condition", rootPath);
  const actions = buildPropertyActions(
    makeContext(document, rootPath, sent),
    "definition-condition",
    [],
    roots,
  );
  const routing = buildDetectorUsageActions(
    actions,
    ["detector"],
    roots.rawRoot.detector,
    document.definitions.conditions.at(-1).condition_resolved.detector,
    "shared_det_optional",
  );
  assert.equal(routing.nested.usageMode, true);
  assert.equal(routing.nested.readOnly(["extra_threshold"]), false);
  assert.equal(routing.nested.isExposed(["extra_threshold"]), false);
  assert.equal(routing.nested.canExpose(["extra_threshold"]), true);
  const control = exposureControl(routing.nested, ["extra_threshold"]);
  assert.equal(control?.exposed, false);
  assert.equal(control?.disabled, false);
  control?.onChange(true);
  assert.deepEqual(sent.at(-1), {
    type: "expose_parameter",
    kind: "condition",
    name: "local_detector_optional_cond",
    setting_path: ["detector", "extra_threshold"],
  });
});

test("inline detector usage keeps its inline action available", () => {
  const document = makeDocument();
  addSharedDetector(document);
  document.start_condition = {
    type: "detected",
    minimum_score: 0.9,
    detector: { use: "shared_det", with: { hash_size: 16 } },
  };
  document.start_condition_resolved = {
    type: "detected",
    minimum_score: 0.9,
    detector: { type: "difference_hash_similarity", hash_size: 16 },
  };
  const rootPath = ["start_condition"];
  const sent = [];
  const roots = conditionInspectorRoots(document, "inline", rootPath);
  const actions = buildPropertyActions(
    makeContext(document, rootPath, sent),
    "inline",
    [],
    roots,
  );
  assert.equal(parentDetectorActionsRequired(actions), false);
  const routing = buildDetectorUsageActions(
    actions,
    ["detector"],
    roots.rawRoot.detector,
    document.start_condition_resolved.detector,
    "shared_det",
  );
  assert.equal(actions.structureEditable(["detector"]), true);
  assert.equal(routing.nested.toggleExposure, undefined);
  assert.equal(routing.nested.canExpose(["hash_size"]), false);
  assert.equal(typeof routing.nested.inlineDetector, "function");
  routing.nested.inlineDetector();
  assert.deepEqual(sent, [{
    type: "inline_detector",
    path: ["start_condition", "detector"],
  }]);
});

test("detector usage in a local condition keeps forwarded parameters on condition settings", () => {
  const document = makeDocument();
  addSharedDetector(document);
  document.definitions.conditions.push({
    name: "forward_detector_cond",
    read_only: false,
    external: false,
    parameters: [{ name: "parent_hash_size", default: 16 }],
    condition: {
      type: "detected",
      minimum_score: 0.9,
      detector: {
        use: "shared_det",
        with: { hash_size: { $param: "parent_hash_size" } },
      },
    },
    condition_resolved: {
      type: "detected",
      minimum_score: 0.9,
      detector: { type: "difference_hash_similarity", hash_size: 16 },
    },
  });
  const rootPath = ["definitions", "conditions", "forward_detector_cond"];
  const sent = [];
  const roots = conditionInspectorRoots(document, "definition-condition", rootPath);
  const actions = buildPropertyActions(
    makeContext(document, rootPath, sent),
    "definition-condition",
    [],
    roots,
  );
  assert.equal(parentDetectorActionsRequired(actions), false);

  const routing = buildDetectorUsageActions(
    actions,
    ["detector"],
    roots.rawRoot.detector,
    document.definitions.conditions.at(-1).condition_resolved.detector,
    "shared_det",
  );
  assert.equal(routing.nested.overrides.has(pathKey(["hash_size"])), false);
  const target = routing.fieldActions(["hash_size"]);
  assert.equal(target.actions, actions);
  assert.deepEqual(target.path, ["detector", "hash_size"]);
  assert.equal(target.actions.readOnly(target.path), false);
  assert.equal(target.actions.isExposed(target.path), true);
  assert.equal(target.actions.reset, undefined);
  const forwardedControl = exposureControl(target.actions, target.path);
  assert.equal(forwardedControl?.exposed, true);
  assert.equal(forwardedControl?.disabled, false);

  target.actions.set(target.path, 32);
  assert.deepEqual(sent, [{
    type: "set_definition_setting",
    kind: "condition",
    name: "forward_detector_cond",
    setting_path: ["detector", "hash_size"],
    value: 32,
  }]);
});

test("forwarded ROI coordinates edit the local condition parameter", () => {
  const document = makeDocument();
  document.definitions.detectors.push({
    name: "shared_roi_det",
    read_only: true,
    external: true,
    parameters: [
      { name: "roi_x", default: 10 },
      { name: "roi_y", default: 20 },
      { name: "roi_width", default: 30 },
      { name: "roi_height", default: 40 },
    ],
    detector: {
      type: "template_match",
      roi: {
        x: { $param: "roi_x" },
        y: { $param: "roi_y" },
        width: { $param: "roi_width" },
        height: { $param: "roi_height" },
      },
    },
    detector_resolved: {
      type: "template_match",
      roi: { x: 10, y: 20, width: 30, height: 40 },
    },
  });
  document.definitions.conditions.push({
    name: "forward_roi_cond",
    read_only: false,
    external: false,
    parameters: [
      { name: "parent_roi_x", default: 10 },
      { name: "parent_roi_y", default: 20 },
      { name: "parent_roi_width", default: 30 },
      { name: "parent_roi_height", default: 40 },
    ],
    condition: {
      type: "detected",
      minimum_score: 0.9,
      detector: {
        use: "shared_roi_det",
        with: {
          roi_x: { $param: "parent_roi_x" },
          roi_y: { $param: "parent_roi_y" },
          roi_width: 30,
          roi_height: 40,
        },
      },
    },
    condition_resolved: {
      type: "detected",
      minimum_score: 0.9,
      detector: {
        type: "template_match",
        roi: { x: 10, y: 20, width: 30, height: 40 },
      },
    },
  });
  const rootPath = ["definitions", "conditions", "forward_roi_cond"];
  const sent = [];
  const roots = conditionInspectorRoots(document, "definition-condition", rootPath);
  const actions = buildPropertyActions(
    makeContext(document, rootPath, sent),
    "definition-condition",
    [],
    roots,
  );
  const routing = buildDetectorUsageActions(
    actions,
    ["detector"],
    roots.rawRoot.detector,
    document.definitions.conditions.at(-1).condition_resolved.detector,
    "shared_roi_det",
  );
  const roi = routing.fieldActions(["roi"]);
  assert.equal(roi.actions, routing.nested);
  assert.deepEqual(roi.path, ["roi"]);
  assert.equal(roi.actions.overrides.has(pathKey(["roi", "x"])), false);
  assert.equal(roi.actions.overrides.has(pathKey(["roi", "width"])), true);
  assert.equal(roi.actions.readOnly(["roi", "x"]), false);
  assert.equal(roi.actions.isExposed(["roi", "x"]), true);
  assert.equal(roi.actions.isExposed(["roi", "width"]), false);

  roi.actions.set(["roi", "x"], 15);
  assert.deepEqual(sent.at(-1), {
    type: "set_definition_setting",
    kind: "condition",
    name: "forward_roi_cond",
    setting_path: ["detector", "roi", "x"],
    value: 15,
  });
  routing.nested.reset?.(["roi", "x"]);
  assert.equal(sent.length, 1);
  roi.actions.set(["roi", "width"], 35);
  assert.deepEqual(sent.at(-1), {
    type: "set_detector_usage_setting",
    path: [...rootPath, "detector"],
    setting_path: ["roi", "width"],
    value: 35,
  });
});

test("forwarded optional detector field absent from resolved value edits the local condition parameter", () => {
  const document = makeDocument();
  document.definitions.detectors.push({
    name: "shared_optional_det",
    read_only: true,
    external: true,
    parameters: [{ name: "hash_size", default: 64 }],
    detector: {
      type: "difference_hash_similarity",
      hash_size: { $param: "hash_size" },
    },
    detector_resolved: {
      type: "difference_hash_similarity",
      hash_size: 64,
    },
  });
  document.definitions.conditions.push({
    name: "optional_forward_cond",
    read_only: false,
    external: false,
    parameters: [{ name: "hash_size", default: null }],
    condition: {
      type: "detected",
      minimum_score: 0.9,
      detector: {
        use: "shared_optional_det",
        with: { hash_size: { $param: "hash_size" } },
      },
    },
    condition_resolved: {
      type: "detected",
      minimum_score: 0.9,
      detector: { type: "difference_hash_similarity" },
    },
  });
  const rootPath = ["definitions", "conditions", "optional_forward_cond"];
  const sent = [];
  const roots = conditionInspectorRoots(document, "definition-condition", rootPath);
  const actions = buildPropertyActions(
    makeContext(document, rootPath, sent),
    "definition-condition",
    [],
    roots,
  );
  const resolvedDetector = document.definitions.conditions.at(-1).condition_resolved.detector;
  const routing = buildDetectorUsageActions(
    actions,
    ["detector"],
    roots.rawRoot.detector,
    resolvedDetector,
    "shared_optional_det",
  );
  assert.equal(Object.prototype.hasOwnProperty.call(resolvedDetector, "hash_size"), false);
  assert.equal(routing.nested.usageMode, true);
  assert.equal(routing.nested.overrides.has(pathKey(["hash_size"])), false);
  assert.equal(routing.nested.readOnly(["hash_size"]), false);
  assert.equal(routing.nested.isExposed(["hash_size"]), true);
  const control = exposureControl(routing.nested, ["hash_size"]);
  assert.equal(control?.exposed, true);
  assert.equal(control?.disabled, false);

  routing.nested.set(["hash_size"], 64);
  assert.deepEqual(sent, [{
    type: "set_definition_setting",
    kind: "condition",
    name: "optional_forward_cond",
    setting_path: ["detector", "hash_size"],
    value: 64,
  }]);
  routing.nested.reset?.(["hash_size"]);
  assert.equal(sent.length, 1);
});

test("literal null override absent from resolved detector keeps its reset action", () => {
  const document = makeDocument();
  document.definitions.detectors.push({
    name: "shared_optional_det",
    read_only: true,
    external: true,
    parameters: [{ name: "hash_size", default: 64 }],
    detector: {
      type: "difference_hash_similarity",
      hash_size: { $param: "hash_size" },
    },
    detector_resolved: {
      type: "difference_hash_similarity",
      hash_size: 64,
    },
  });
  document.definitions.conditions.push({
    name: "optional_null_override_cond",
    read_only: false,
    external: false,
    parameters: [],
    condition: {
      type: "detected",
      minimum_score: 0.9,
      detector: {
        use: "shared_optional_det",
        with: { hash_size: null },
      },
    },
    condition_resolved: {
      type: "detected",
      minimum_score: 0.9,
      detector: { type: "difference_hash_similarity" },
    },
  });
  const rootPath = ["definitions", "conditions", "optional_null_override_cond"];
  const sent = [];
  const roots = conditionInspectorRoots(document, "definition-condition", rootPath);
  const actions = buildPropertyActions(
    makeContext(document, rootPath, sent),
    "definition-condition",
    [],
    roots,
  );
  const resolvedDetector = document.definitions.conditions.at(-1).condition_resolved.detector;
  const routing = buildDetectorUsageActions(
    actions,
    ["detector"],
    roots.rawRoot.detector,
    resolvedDetector,
    "shared_optional_det",
  );
  assert.equal(Object.prototype.hasOwnProperty.call(resolvedDetector, "hash_size"), false);
  assert.equal(routing.nested.usageMode, true);
  assert.equal(routing.nested.overrides.has(pathKey(["hash_size"])), true);
  assert.equal(routing.nested.readOnly(["hash_size"]), false);
  assert.equal(routing.nested.isExposed(["hash_size"]), false);
  assert.equal(routing.nested.reset !== undefined, true);

  routing.nested.reset?.(["hash_size"]);
  assert.deepEqual(sent, [{
    type: "reset_detector_usage_setting",
    path: [...rootPath, "detector"],
    setting_path: ["hash_size"],
  }]);
});

test("detector usage in an external condition definition remains read-only", () => {
  const document = makeDocument();
  addSharedDetector(document);
  document.definitions.conditions.push({
    name: "external_detector_cond",
    read_only: true,
    external: true,
    parameters: [],
    condition: {
      type: "detected",
      minimum_score: 0.9,
      detector: { use: "shared_det", with: { hash_size: 16 } },
    },
    condition_resolved: {
      type: "detected",
      minimum_score: 0.9,
      detector: { type: "difference_hash_similarity", hash_size: 16 },
    },
  });
  const rootPath = ["definitions", "conditions", "external_detector_cond"];
  const sent = [];
  const roots = conditionInspectorRoots(document, "definition-condition", rootPath);
  const actions = buildPropertyActions(
    makeContext(document, rootPath, sent),
    "definition-condition",
    [],
    roots,
  );

  assert.equal(parentDetectorActionsRequired(actions), true);
  assert.equal(actions.setDetectorUsage, undefined);
  assert.equal(actions.resetDetectorUsage, undefined);
  assert.equal(actions.readOnly(["detector", "hash_size"]), true);
  actions.set(["detector", "hash_size"], 32);
  assert.deepEqual(sent, []);
});

test("present optional shared detector overrides get no dead remove control", () => {
  const document = makeDocument();
  addSharedDetector(document);
  const sharedResolved = { type: "difference_hash_similarity", hash_size: 16 };
  const optionalField = {
    name: "hash_size",
    kind: "integer",
    required: false,
    default: 16,
  };
  const detectorFieldSchema = {
    conditionFields: {},
    detectorFields: {
      difference_hash_similarity: [optionalField],
    },
  };

  document.start_condition = {
    type: "detected",
    minimum_score: 0.9,
    detector: { use: "shared_det", with: { hash_size: 16 } },
  };
  document.start_condition_resolved = {
    type: "detected",
    minimum_score: 0.9,
    detector: sharedResolved,
  };
  const inlineRoot = ["start_condition"];
  const inlineRoots = conditionInspectorRoots(document, "inline", inlineRoot);
  const inlineActions = buildPropertyActions(
    makeContext(document, inlineRoot, [], detectorFieldSchema),
    "inline",
    [],
    inlineRoots,
  );
  const inlineRouting = buildDetectorUsageActions(
    inlineActions,
    ["detector"],
    inlineRoots.rawRoot.detector,
    sharedResolved,
    "shared_det",
  );
  const inlineTarget = inlineRouting.fieldActions(["hash_size"]);
  assert.equal(typeof inlineActions.remove, "function");
  assert.equal(inlineTarget.actions.remove, undefined);
  assert.equal(inlineTarget.actions.readOnly(inlineTarget.path), false);
  assert.equal(inlineTarget.actions.isExposed(inlineTarget.path), false);
  assert.equal(
    schemaFieldRemoveControl(inlineTarget.actions, optionalField, inlineTarget.path),
    undefined,
  );

  document.definitions.conditions.push({
    name: "optional_detector_override_cond",
    read_only: false,
    external: false,
    parameters: [],
    condition: {
      type: "detected",
      minimum_score: 0.9,
      detector: { use: "shared_det", with: { hash_size: 16 } },
    },
    condition_resolved: {
      type: "detected",
      minimum_score: 0.9,
      detector: sharedResolved,
    },
  });
  const definitionRoot = [
    "definitions",
    "conditions",
    "optional_detector_override_cond",
  ];
  const definitionRoots = conditionInspectorRoots(
    document,
    "definition-condition",
    definitionRoot,
  );
  const definitionActions = buildPropertyActions(
    makeContext(document, definitionRoot, [], detectorFieldSchema),
    "definition-condition",
    [],
    definitionRoots,
  );
  const definitionRouting = buildDetectorUsageActions(
    definitionActions,
    ["detector"],
    definitionRoots.rawRoot.detector,
    sharedResolved,
    "shared_det",
  );
  const definitionTarget = definitionRouting.fieldActions(["hash_size"]);
  assert.equal(typeof definitionActions.remove, "function");
  assert.equal(definitionTarget.actions, definitionRouting.nested);
  assert.equal(definitionTarget.actions.remove, undefined);
  assert.equal(definitionTarget.actions.readOnly(definitionTarget.path), false);
  assert.equal(definitionTarget.actions.isExposed(definitionTarget.path), false);
  assert.equal(
    schemaFieldRemoveControl(
      definitionTarget.actions,
      optionalField,
      definitionTarget.path,
    ),
    undefined,
  );

  document.start_condition = {
    type: "detected",
    minimum_score: 0.9,
    detector: { type: "difference_hash_similarity", hash_size: 16 },
  };
  document.start_condition_resolved = {
    type: "detected",
    minimum_score: 0.9,
    detector: sharedResolved,
  };
  const directRoots = conditionInspectorRoots(document, "inline", inlineRoot);
  const directSent = [];
  const directActions = buildPropertyActions(
    makeContext(document, inlineRoot, directSent, detectorFieldSchema),
    "inline",
    [],
    directRoots,
  );
  const directPath = ["detector", "hash_size"];
  const remove = schemaFieldRemoveControl(directActions, optionalField, directPath);
  assert.equal(typeof remove, "function");
  remove();
  assert.deepEqual(directSent, [{
    type: "remove_setting",
    path: ["start_condition", "detector"],
    key: "hash_size",
  }]);
});
