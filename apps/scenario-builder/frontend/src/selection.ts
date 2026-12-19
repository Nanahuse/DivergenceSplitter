import {
  conditionAtPath,
  isSharedUse,
  resolvedRootAtPath,
  type JsonValue,
  type Path,
  type ScenarioDocument,
} from "./model.ts";

export type SpecialCondition =
  | "start_condition"
  | "reset_condition"
  | "incomplete_condition";

export type Selection =
  | { kind: "condition-definition"; name: string }
  | { kind: "detector-definition"; name: string }
  | { kind: "special"; name: SpecialCondition }
  | { kind: "split"; index: number }
  | { kind: "rule"; split: number; rule: number }
  | { kind: "sequence-rule"; split: number; rule: number; step: number }
  | null;

export type SplitMutation =
  | { kind: "add"; index: number }
  | { kind: "remove"; index: number }
  | { kind: "move"; from: number; to: number };

type Split = ScenarioDocument["splits"][number];

export function selectedSplitIndex(selection: Selection): number | null {
  if (!selection) {
    return null;
  }
  switch (selection.kind) {
    case "split":
      return selection.index;
    case "rule":
    case "sequence-rule":
      return selection.split;
    default:
      return null;
  }
}

export function selectionPath(selection: Selection): Path | null {
  if (!selection) {
    return null;
  }
  switch (selection.kind) {
    case "condition-definition":
      return ["definitions", "conditions", selection.name];
    case "detector-definition":
      return ["definitions", "detectors", selection.name];
    case "special":
      return [selection.name];
    case "rule":
      return ["splits", selection.split, "rules", selection.rule, "condition"];
    case "sequence-rule":
      return [
        "splits",
        selection.split,
        "rules",
        selection.rule,
        "sequence",
        selection.step,
        "condition",
      ];
    case "split":
      return null;
  }
}

export function splitMutationForCommand(
  command: Record<string, unknown>,
): SplitMutation | null {
  const type = typeof command.type === "string" ? command.type : "";
  if (type === "add_split" && typeof command.index === "number") {
    return { kind: "add", index: command.index };
  }
  if (type === "remove_split" && typeof command.index === "number") {
    return { kind: "remove", index: command.index };
  }
  if (type === "move_split"
      && typeof command.from === "number"
      && typeof command.to === "number") {
    return { kind: "move", from: command.from, to: command.to };
  }
  return null;
}

function remapSplitIndex(index: number, mutation: SplitMutation): number {
  if (mutation.kind === "add") {
    return index >= mutation.index ? index + 1 : index;
  }
  if (mutation.kind === "remove") {
    return index > mutation.index ? index - 1 : index;
  }
  if (index === mutation.from) {
    return mutation.to;
  }
  if (mutation.from < index && index <= mutation.to) {
    return index - 1;
  }
  if (mutation.to <= index && index < mutation.from) {
    return index + 1;
  }
  return index;
}

export function adjustSelectionForSplitMutation(
  selection: Selection,
  selectedPath: Path | null,
  mutation: SplitMutation | null,
  nextSplitCount: number,
): { selection: Selection; selectedPath: Path | null } {
  if (!mutation || !selection
      || (selection.kind !== "split" && selection.kind !== "rule"
        && selection.kind !== "sequence-rule")) {
    return { selection, selectedPath };
  }
  const oldIndex = selection.kind === "split" ? selection.index : selection.split;
  let nextIndex = oldIndex;
  let selectSplit = false;

  if (mutation.kind === "remove" && oldIndex === mutation.index) {
    if (nextSplitCount === 0) {
      return { selection: null, selectedPath: null };
    }
    nextIndex = Math.min(mutation.index, nextSplitCount - 1);
    selectSplit = true;
  } else {
    nextIndex = remapSplitIndex(oldIndex, mutation);
  }

  if (nextIndex === oldIndex && !selectSplit) {
    return { selection, selectedPath };
  }

  let nextSelection: Selection;
  if (selectSplit || selection.kind === "split") {
    nextSelection = { kind: "split", index: nextIndex };
  } else if (selection.kind === "rule") {
    nextSelection = { ...selection, split: nextIndex };
  } else {
    nextSelection = { ...selection, split: nextIndex };
  }

  const nextPath = selectSplit
    ? null
    : selectedPath && selectedPath[0] === "splits"
      ? selectedPath.map((part, index) => index === 1 ? nextIndex : part)
      : selectedPath;
  return { selection: nextSelection, selectedPath: nextPath };
}

export function inverseSplitMutation(mutation: SplitMutation): SplitMutation {
  if (mutation.kind === "add") {
    return { kind: "remove", index: mutation.index };
  }
  if (mutation.kind === "remove") {
    return { kind: "add", index: mutation.index };
  }
  return { kind: "move", from: mutation.to, to: mutation.from };
}

function sameJsonValue(left: unknown, right: unknown): boolean {
  if (Object.is(left, right)) {
    return true;
  }
  if (left === null || right === null
      || typeof left !== "object" || typeof right !== "object") {
    return false;
  }
  if (Array.isArray(left) || Array.isArray(right)) {
    return Array.isArray(left) && Array.isArray(right)
      && left.length === right.length
      && left.every((item, index) => sameJsonValue(item, right[index]));
  }
  const leftRecord = left as Record<string, unknown>;
  const rightRecord = right as Record<string, unknown>;
  const leftKeys = Object.keys(leftRecord);
  if (leftKeys.length !== Object.keys(rightRecord).length) {
    return false;
  }
  return leftKeys.every((key) =>
    Object.prototype.hasOwnProperty.call(rightRecord, key)
      && sameJsonValue(leftRecord[key], rightRecord[key]));
}

function sameSplits(left: readonly Split[], right: readonly Split[]): boolean {
  return left.length === right.length
    && left.every((split, index) => sameJsonValue(split, right[index]));
}

function validSplitIds(
  splits: readonly Split[],
  ids: readonly number[] | null | undefined,
): ids is readonly number[] {
  return Array.isArray(ids)
    && ids.length === splits.length
    && ids.every((id) => typeof id === "number" && Number.isFinite(id))
    && new Set(ids).size === ids.length;
}

function sameSplitIds(left: readonly number[], right: readonly number[]): boolean {
  return left.length === right.length
    && left.every((id, index) => Object.is(id, right[index]));
}

function inferSplitMutationFromIds(
  previousIds: readonly number[],
  nextIds: readonly number[],
): SplitMutation | null {
  if (sameSplitIds(previousIds, nextIds)) {
    return null;
  }
  if (nextIds.length === previousIds.length + 1) {
    for (let index = 0; index < nextIds.length; index += 1) {
      const withoutInserted = [
        ...nextIds.slice(0, index),
        ...nextIds.slice(index + 1),
      ];
      if (sameSplitIds(previousIds, withoutInserted)) {
        return { kind: "add", index };
      }
    }
    return null;
  }
  if (previousIds.length === nextIds.length + 1) {
    for (let index = 0; index < previousIds.length; index += 1) {
      const withoutRemoved = [
        ...previousIds.slice(0, index),
        ...previousIds.slice(index + 1),
      ];
      if (sameSplitIds(withoutRemoved, nextIds)) {
        return { kind: "remove", index };
      }
    }
    return null;
  }
  if (previousIds.length === nextIds.length) {
    for (let from = 0; from < previousIds.length; from += 1) {
      for (let to = 0; to < previousIds.length; to += 1) {
        if (from === to) {
          continue;
        }
        const reordered = [...previousIds];
        const [moved] = reordered.splice(from, 1);
        reordered.splice(to, 0, moved);
        if (sameSplitIds(reordered, nextIds)) {
          return { kind: "move", from, to };
        }
      }
    }
  }
  return null;
}

export function inferSplitMutation(
  previousSplits: readonly Split[],
  nextSplits: readonly Split[],
  previousSplitIds?: readonly number[] | null,
  nextSplitIds?: readonly number[] | null,
): SplitMutation | null {
  if (validSplitIds(previousSplits, previousSplitIds)
      && validSplitIds(nextSplits, nextSplitIds)) {
    return inferSplitMutationFromIds(previousSplitIds, nextSplitIds);
  }
  if (sameSplits(previousSplits, nextSplits)) {
    return null;
  }
  if (nextSplits.length === previousSplits.length + 1) {
    for (let index = 0; index < nextSplits.length; index += 1) {
      const withoutInserted = [
        ...nextSplits.slice(0, index),
        ...nextSplits.slice(index + 1),
      ];
      if (sameSplits(previousSplits, withoutInserted)) {
        return { kind: "add", index };
      }
    }
    return null;
  }
  if (previousSplits.length === nextSplits.length + 1) {
    for (let index = 0; index < previousSplits.length; index += 1) {
      const withoutRemoved = [
        ...previousSplits.slice(0, index),
        ...previousSplits.slice(index + 1),
      ];
      if (sameSplits(withoutRemoved, nextSplits)) {
        return { kind: "remove", index };
      }
    }
    return null;
  }
  if (previousSplits.length === nextSplits.length) {
    for (let from = 0; from < previousSplits.length; from += 1) {
      for (let to = 0; to < previousSplits.length; to += 1) {
        if (from === to) {
          continue;
        }
        const reordered = [...previousSplits];
        const [moved] = reordered.splice(from, 1);
        reordered.splice(to, 0, moved);
        if (sameSplits(reordered, nextSplits)) {
          return { kind: "move", from, to };
        }
      }
    }
  }
  return null;
}

export function adjustSelectionForSplitIdentity(
  selection: Selection,
  selectedPath: Path | null,
  previousSplitIds: readonly number[],
  nextSplitIds: readonly number[],
): { selection: Selection; selectedPath: Path | null } {
  if (!selection
      || (selection.kind !== "split" && selection.kind !== "rule"
        && selection.kind !== "sequence-rule")) {
    return { selection, selectedPath };
  }
  const oldIndex = selectedSplitIndex(selection);
  if (oldIndex === null || oldIndex < 0 || oldIndex >= previousSplitIds.length) {
    return { selection, selectedPath };
  }
  const selectedId = previousSplitIds[oldIndex];
  const nextIndex = nextSplitIds.indexOf(selectedId);
  if (nextIndex === -1) {
    if (nextSplitIds.length === 0) {
      return { selection: null, selectedPath: null };
    }
    return {
      selection: {
        kind: "split",
        index: Math.min(oldIndex, nextSplitIds.length - 1),
      },
      selectedPath: null,
    };
  }
  if (nextIndex === oldIndex) {
    return { selection, selectedPath };
  }
  let nextSelection: Selection;
  if (selection.kind === "split") {
    nextSelection = { kind: "split", index: nextIndex };
  } else if (selection.kind === "rule") {
    nextSelection = { ...selection, split: nextIndex };
  } else {
    nextSelection = { ...selection, split: nextIndex };
  }
  const nextPath = selectedPath && selectedPath[0] === "splits"
    ? selectedPath.map((part, index) => index === 1 ? nextIndex : part)
    : selectedPath;
  return { selection: nextSelection, selectedPath: nextPath };
}

function pathStartsWith(path: Path, prefix: Path): boolean {
  return path.length >= prefix.length
    && prefix.every((part, index) => Object.is(part, path[index]));
}

function jsonPathExists(root: JsonValue | undefined, path: Path): boolean {
  let current = root;
  if (current === undefined) {
    return false;
  }
  for (const part of path) {
    if (typeof part === "number") {
      if (!Array.isArray(current)
          || !Number.isInteger(part)
          || part < 0
          || part >= current.length) {
        return false;
      }
      current = current[part];
    } else {
      if (current === null
          || Array.isArray(current)
          || typeof current !== "object"
          || !Object.prototype.hasOwnProperty.call(current, part)) {
        return false;
      }
      current = current[part];
    }
    if (current === undefined) {
      return false;
    }
  }
  return true;
}

function isConditionNodePath(path: Path): boolean {
  if (path.length === 0) {
    return true;
  }
  const last = path[path.length - 1];
  const parent = path[path.length - 2];
  if (last === "condition" || last === "reset_condition") {
    return true;
  }
  return parent === "conditions" && typeof last === "number";
}

function displayedConditionRoot(
  root: { condition?: JsonValue; condition_resolved?: JsonValue } | undefined,
): JsonValue | undefined {
  if (!root) {
    return undefined;
  }
  return isSharedUse(root.condition)
    ? (root.condition_resolved ?? root.condition)
    : root.condition;
}

function conditionRootForSelection(
  selection: Selection,
  rootPath: Path,
  splits: readonly Split[],
  document?: ScenarioDocument,
): JsonValue | undefined {
  if (!selection) {
    return undefined;
  }
  if (selection.kind === "rule") {
    return displayedConditionRoot(splits[selection.split]?.rules[selection.rule]);
  }
  if (selection.kind === "sequence-rule") {
    return displayedConditionRoot(
      splits[selection.split]?.rules[selection.rule]?.sequence?.[selection.step],
    );
  }
  if (selection.kind === "special") {
    if (!document) {
      return undefined;
    }
    return displayedConditionRoot({
      condition: conditionAtPath(document, rootPath),
      condition_resolved: resolvedRootAtPath(document, rootPath),
    });
  }
  if (selection.kind === "condition-definition") {
    if (!document) {
      return undefined;
    }
    return conditionAtPath(document, rootPath);
  }
  return undefined;
}

function normalizeSelectedConditionPath(
  selection: Selection,
  selectedPath: Path | null,
  splits: readonly Split[],
  document?: ScenarioDocument,
): Path | null {
  if (!selectedPath
      || !selection
      || (selection.kind !== "rule"
        && selection.kind !== "sequence-rule"
        && selection.kind !== "special"
        && selection.kind !== "condition-definition")) {
    return selectedPath;
  }
  const rootPath = selectionPath(selection);
  if (!rootPath) {
    return selectedPath;
  }
  if (!document
      && (selection.kind === "special" || selection.kind === "condition-definition")) {
    return selectedPath;
  }
  if (!pathStartsWith(selectedPath, rootPath)) {
    return rootPath;
  }
  const conditionRoot = conditionRootForSelection(selection, rootPath, splits, document);
  const relative = selectedPath.slice(rootPath.length);
  if (jsonPathExists(conditionRoot, relative)) {
    return selectedPath;
  }
  for (let length = relative.length - 1; length >= 0; length -= 1) {
    const candidate = relative.slice(0, length);
    if (isConditionNodePath(candidate) && jsonPathExists(conditionRoot, candidate)) {
      return [...rootPath, ...candidate];
    }
  }
  return rootPath;
}

export function adjustSelectionForSplitStateChange(
  selection: Selection,
  selectedPath: Path | null,
  previousSplits: readonly Split[],
  nextSplits: readonly Split[],
  previousSplitIds?: readonly number[] | null,
  nextSplitIds?: readonly number[] | null,
  fallbackMutation?: SplitMutation | null,
  nextDocument?: ScenarioDocument,
): { selection: Selection; selectedPath: Path | null } {
  let adjusted: { selection: Selection; selectedPath: Path | null };
  if (validSplitIds(previousSplits, previousSplitIds)
      && validSplitIds(nextSplits, nextSplitIds)) {
    adjusted = adjustSelectionForSplitIdentity(
      selection,
      selectedPath,
      previousSplitIds,
      nextSplitIds,
    );
  } else {
    adjusted = adjustSelectionForSplitMutation(
      selection,
      selectedPath,
      fallbackMutation === undefined
        ? inferSplitMutation(
            previousSplits,
            nextSplits,
            previousSplitIds,
            nextSplitIds,
          )
        : fallbackMutation,
      nextSplits.length,
    );
  }
  return {
    selection: adjusted.selection,
    selectedPath: normalizeSelectedConditionPath(
      adjusted.selection,
      adjusted.selectedPath,
      nextSplits,
      nextDocument,
    ),
  };
}

export function reconcileSelectedConditionPath(
  selection: Selection,
  selectedPath: Path | null,
  document: ScenarioDocument,
): { selection: Selection; selectedPath: Path | null };
export function reconcileSelectedConditionPath(
  selection: Selection,
  selectedPath: Path | null,
  splits: readonly Split[],
  document?: ScenarioDocument,
): { selection: Selection; selectedPath: Path | null };
export function reconcileSelectedConditionPath(
  selection: Selection,
  selectedPath: Path | null,
  splitsOrDocument: readonly Split[] | ScenarioDocument,
  document?: ScenarioDocument,
): { selection: Selection; selectedPath: Path | null } {
  const splits = Array.isArray(splitsOrDocument)
    ? splitsOrDocument as readonly Split[]
    : (splitsOrDocument as ScenarioDocument).splits;
  const nextDocument = Array.isArray(splitsOrDocument)
    ? document
    : splitsOrDocument as ScenarioDocument;
  return {
    selection,
    selectedPath: normalizeSelectedConditionPath(
      selection,
      selectedPath,
      splits,
      nextDocument,
    ),
  };
}
