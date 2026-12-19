import {
  conditionDefinitionByName,
  detectorDefinitionByName,
  isDefinitionReadOnly,
  pathFromKey,
  pathKey,
  sharedUseWith,
  valueAtPath,
  definitionExposureInfo,
  isNestedExposurePath,
  type DefinitionExposureInfo,
  type EditorSchema,
  type JsonValue,
  type Path,
  type PreviewImage,
  type ScenarioDocument,
  type SharedDetectorDefinition,
  type WorkspaceInfo,
} from "./model.ts";
import {
  conditionUsageName,
  nestedConditionUsageExposure,
  type ConditionInspectorMode,
  type ConditionInspectorRoots,
  type NestedConditionRootMode,
} from "./conditionExposure.ts";

export interface PropertyActions {
  schema: EditorSchema;
  detectorDefinitions: SharedDetectorDefinition[];
  assets: string[];
  addAsset?: (apply: (asset: string) => void) => void;
  inputImage?: PreviewImage | null;
  referenceImages?: Record<string, string>;
  onPickInputImage?: () => void;
  onRequestReferenceImage?: (reference: string) => void;
  overrides: Set<string>;
  exposure: DefinitionExposureInfo | null;
  document: ScenarioDocument;
  usageMode: boolean;
  definitionMode: boolean;
  rawValue: (path: Path) => JsonValue | undefined;
  set: (path: Path, value: JsonValue) => void;
  remove?: (path: Path) => void;
  reset?: (path: Path) => void;
  readOnly: (path: Path) => boolean;
  isExposed: (path: Path) => boolean;
  canExpose: (path: Path) => boolean;
  toggleExposure?: (path: Path, exposed: boolean) => void;
  structureEditable: (path: Path) => boolean;
  changeConditionType?: (type: string) => void;
  changeDetectorType?: (path: Path, type: string) => void;
  useDetector?: (path: Path, name: string) => void;
  inlineDetector?: (path: Path) => void;
  setDetectorUsage?: (path: Path, settingPath: Path, value: JsonValue) => void;
  resetDetectorUsage?: (path: Path, settingPath: Path) => void;
}

export interface PropertyContext {
  document: ScenarioDocument;
  schema: EditorSchema;
  workspace: WorkspaceInfo | null;
  rootPath: Path;
  sendCommand: (command: Record<string, unknown>) => void;
  onAddAsset?: (apply: (asset: string) => void) => void;
}

export function parentDetectorActionsRequired(actions: PropertyActions): boolean {
  return actions.usageMode
    || (actions.definitionMode && !actions.setDetectorUsage);
}

export interface DetectorUsageActionRouting {
  nested: PropertyActions;
  fieldActions: (path: Path) => { actions: PropertyActions; path: Path };
}

export function buildDetectorUsageActions(
  actions: PropertyActions,
  usagePath: Path,
  rawUsage: JsonValue | undefined,
  value: JsonValue | undefined,
  name: string,
): DetectorUsageActionRouting {
  const nestedExposure = definitionExposureInfo(actions.document, "detector", name);
  const isForwarded = (itemPath: Path) => (
    actions.definitionMode
    && (actions.exposure?.exposed.has(pathKey([...usagePath, ...itemPath])) ?? false)
  );
  const overrides = new Set<string>();
  const withValues = sharedUseWith(rawUsage);
  for (const [exposedPath, parameter] of nestedExposure.exposed) {
    if (!Object.prototype.hasOwnProperty.call(withValues, parameter)) {
      continue;
    }
    if (isForwarded(pathFromKey(exposedPath))) {
      continue;
    }
    overrides.add(exposedPath);
  }
  const parentPath = (itemPath: Path) => [...usagePath, ...itemPath];
  const nested: PropertyActions = {
    schema: actions.schema,
    detectorDefinitions: actions.detectorDefinitions,
    assets: actions.assets,
    addAsset: actions.addAsset,
    inputImage: actions.inputImage,
    referenceImages: actions.referenceImages,
    onPickInputImage: actions.onPickInputImage,
    onRequestReferenceImage: actions.onRequestReferenceImage,
    overrides,
    exposure: nestedExposure,
    usageMode: true,
    definitionMode: false,
    document: actions.document,
    rawValue: (itemPath) => valueAtPath(value, itemPath),
    set: (itemPath, next) => {
      if (isForwarded(itemPath)) {
        actions.set(parentPath(itemPath), next);
        return;
      }
      actions.setDetectorUsage?.(usagePath, itemPath, next);
    },
    reset: actions.resetDetectorUsage || actions.reset
      ? (itemPath) => {
          if (isForwarded(itemPath)) {
            actions.reset?.(parentPath(itemPath));
            return;
          }
          actions.resetDetectorUsage?.(usagePath, itemPath);
        }
      : undefined,
    readOnly: (itemPath) => (
      isForwarded(itemPath)
        ? actions.readOnly(parentPath(itemPath))
        : !nestedExposure.exposed.has(pathKey(itemPath))
    ),
    isExposed: (itemPath) => actions.isExposed(parentPath(itemPath)),
    canExpose: (itemPath) => actions.canExpose(parentPath(itemPath)),
    toggleExposure: actions.toggleExposure
      ? (itemPath, exposed) => actions.toggleExposure?.(parentPath(itemPath), exposed)
      : undefined,
    structureEditable: () => false,
    inlineDetector: actions.inlineDetector && actions.structureEditable(usagePath)
      ? () => actions.inlineDetector?.(usagePath)
      : undefined,
  };
  return {
    nested,
    fieldActions: (itemPath) => (
      isForwarded(itemPath)
        ? { actions, path: [...usagePath, ...itemPath] }
        : { actions: nested, path: itemPath }
    ),
  };
}

export function buildPropertyActions(
  { document, schema, workspace, rootPath, sendCommand, onAddAsset }: PropertyContext,
  mode: ConditionInspectorMode,
  basePath: Path,
  { rawUsage, rawRoot }: ConditionInspectorRoots,
): PropertyActions {
  const definitionName = String(rootPath[2] ?? "");
  const usageName = conditionUsageName(rawUsage);
  const usageMode = mode === "usage-condition";
  const definitionMode = mode === "definition-condition" || mode === "definition-detector";
  const definitionInfo = mode === "definition-condition"
    ? conditionDefinitionByName(document, definitionName)
    : mode === "definition-detector"
      ? detectorDefinitionByName(document, definitionName)
      : undefined;
  const definitionReadOnly = isDefinitionReadOnly(definitionInfo);
  const exposure = mode === "definition-condition"
    ? definitionExposureInfo(document, "condition", definitionName)
    : mode === "definition-detector"
      ? definitionExposureInfo(document, "detector", definitionName)
      : usageMode
        ? definitionExposureInfo(document, "condition", usageName)
        : null;
  const overridden = new Set<string>();
  if (usageMode && exposure) {
    const withValues = sharedUseWith(rawUsage);
    for (const [pathKeyValue, parameter] of exposure.exposed) {
      if (Object.prototype.hasOwnProperty.call(withValues, parameter)) {
        overridden.add(pathKeyValue);
      }
    }
  }
  const absolute = (path: Path) => [...rootPath, ...path];
  const readOnly = (path: Path) => {
    if (definitionReadOnly) {
      return true;
    }
    const exposed = exposure?.exposed.has(pathKey(path)) ?? false;
    if (usageMode) {
      return !exposed;
    }
    if (definitionMode && isNestedExposurePath(exposure, path)) {
      return !exposed;
    }
    return false;
  };
  const isExposed = (path: Path) => exposure?.exposed.has(pathKey(path)) ?? false;
  const canExpose = (path: Path) => {
    if (definitionReadOnly || !definitionMode || !exposure) {
      return false;
    }
    if (isNestedExposurePath(exposure, path)) {
      return exposure.nestedExposed.has(pathKey(path));
    }
    return true;
  };
  const structureEditable = (path: Path) => (
    !definitionReadOnly && !usageMode && !isNestedExposurePath(exposure, path)
  );
  const actions: PropertyActions = {
    schema,
    detectorDefinitions: document.definitions.detectors,
    assets: workspace?.assets ?? [],
    addAsset: workspace ? onAddAsset : undefined,
    overrides: overridden,
    exposure,
    usageMode,
    definitionMode,
    document,
    rawValue: (path) => valueAtPath(rawRoot, path),
    set: (path, next) => {
      if (readOnly(path)) {
        return;
      }
      if (mode === "usage-condition") {
        sendCommand({
          type: "set_usage_setting",
          path: rootPath,
          setting_path: path,
          value: next,
        });
      } else if (mode === "definition-condition") {
        sendCommand({
          type: "set_definition_setting",
          kind: "condition",
          name: definitionName,
          setting_path: path,
          value: next,
        });
      } else if (mode === "definition-detector") {
        sendCommand({
          type: "set_definition_setting",
          kind: "detector",
          name: definitionName,
          setting_path: path,
          value: next,
        });
      } else {
        sendCommand({ type: "set_value", path: absolute(path), value: next });
      }
    },
    remove: mode === "usage-condition"
      ? undefined
      : (path) => {
          const last = path[path.length - 1];
          if (typeof last !== "string" || readOnly(path)) {
            return;
          }
          if (mode === "definition-condition" || mode === "definition-detector") {
            sendCommand({
              type: "remove_definition_setting",
              kind: mode === "definition-condition" ? "condition" : "detector",
              name: definitionName,
              setting_path: path,
            });
          } else {
            sendCommand({
              type: "remove_setting",
              path: absolute(path.slice(0, -1)),
              key: last,
            });
          }
        },
    reset: mode === "usage-condition"
      ? (path) => {
          if (readOnly(path)) {
            return;
          }
          sendCommand({
            type: "reset_usage_setting",
            path: rootPath,
            setting_path: path,
          });
        }
      : undefined,
    readOnly,
    isExposed,
    canExpose,
    toggleExposure: definitionMode && !definitionReadOnly
      ? (path, exposed) => {
          if (!exposed && !window.confirm(
            "公開を解除すると、使用箇所の個別設定は既定値に戻ります。解除しますか？",
          )) {
            return;
          }
          sendCommand({
            type: exposed ? "expose_parameter" : "unexpose_parameter",
            kind: mode === "definition-detector" ? "detector" : "condition",
            name: definitionName,
            setting_path: path,
          });
        }
      : undefined,
    structureEditable,
    changeConditionType: mode === "usage-condition" || definitionReadOnly
      ? undefined
      : (type) => {
          sendCommand({
            type: "set_condition_type",
            path: [...rootPath, ...basePath],
            value: type,
          });
        },
    changeDetectorType: mode === "usage-condition" || definitionReadOnly
      ? undefined
      : (path, type) => {
          sendCommand({
            type: "set_detector_type",
            path: absolute(path),
            value: type,
          });
        },
    useDetector: mode === "usage-condition" || definitionReadOnly
      ? undefined
      : (path, name) => {
          sendCommand({ type: "use_detector", path: absolute(path), name });
        },
    inlineDetector: mode === "usage-condition" || definitionReadOnly
      ? undefined
      : (path) => {
          sendCommand({ type: "inline_detector", path: absolute(path) });
        },
    setDetectorUsage: mode === "usage-condition" || definitionReadOnly
      ? undefined
      : (path, settingPath, next) => {
          sendCommand({
            type: "set_detector_usage_setting",
            path: absolute(path),
            setting_path: settingPath,
            value: next,
          });
        },
    resetDetectorUsage: mode === "usage-condition" || definitionReadOnly
      ? undefined
      : (path, settingPath) => {
          sendCommand({
            type: "reset_detector_usage_setting",
            path: absolute(path),
            setting_path: settingPath,
          });
        },
  };
  return actions;
}

export function buildNestedConditionUsageActions(
  { document, schema, workspace, rootPath, sendCommand, onAddAsset }: PropertyContext,
  rootMode: NestedConditionRootMode,
  usagePath: Path,
  usageValue: JsonValue,
): PropertyActions {
  const exposure = nestedConditionUsageExposure(
    document,
    rootMode,
    rootPath,
    usagePath,
    usageValue,
  );
  const usageName = exposure.usageName;
  const childDefinition = conditionDefinitionByName(document, usageName);
  const childExposure = exposure.childExposure;
  const parentName = exposure.parentName;
  const parentExposure = exposure.parentExposure;
  const parentPath = exposure.parentPath;
  const parentExposed = exposure.parentExposed;
  const childExposed = exposure.childExposed;
  const overrides = exposure.overrides;
  const parentDefinition = rootMode === "definition-condition"
    ? conditionDefinitionByName(document, String(rootPath[2] ?? ""))
    : undefined;
  const parentReadOnly = isDefinitionReadOnly(parentDefinition);

  return {
    schema,
    detectorDefinitions: document.definitions.detectors,
    assets: workspace?.assets ?? [],
    addAsset: workspace ? onAddAsset : undefined,
    overrides,
    exposure: childExposure,
    usageMode: true,
    definitionMode: false,
    document,
    rawValue: (path) => valueAtPath(childDefinition?.condition, path),
    set: (path, next) => {
      if (parentReadOnly) {
        return;
      }
      const command = exposure.writeCommand(path, next);
      if (command) {
        sendCommand(command);
      }
    },
    readOnly: (path) => (
      parentReadOnly || !(parentExposed(path) || childExposed(path))
    ),
    isExposed: parentReadOnly ? () => false : parentExposed,
    canExpose: (path) => {
      if (parentReadOnly || !parentExposure) {
        return false;
      }
      const fullPath = parentPath(path);
      if (isNestedExposurePath(parentExposure, fullPath)) {
        return parentExposure.nestedExposed.has(pathKey(fullPath));
      }
      return true;
    },
    toggleExposure: parentExposure && !parentReadOnly
      ? (path, exposed) => {
          if (!exposed && !window.confirm(
            "公開を解除すると、使用箇所の個別設定は既定値に戻ります。解除しますか？",
          )) {
            return;
          }
          sendCommand({
            type: exposed ? "expose_parameter" : "unexpose_parameter",
            kind: "condition",
            name: parentName,
            setting_path: parentPath(path),
          });
        }
      : undefined,
    structureEditable: () => false,
    reset: parentReadOnly
      ? undefined
      : (path) => {
          const command = exposure.resetCommand(path);
          if (command) {
            sendCommand(command);
          }
        },
  };
}
