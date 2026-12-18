import { useState } from "react";
import {
  conditionType,
  definitionExposureInfo,
  isMapping,
  isSharedUse,
  pathKey,
  scalar,
  sharedUseName,
  sharedUseWith,
  valueAtPath,
  type JsonValue,
  type Path,
} from "./model";
import { DetectorPreview } from "./DetectorPreview";
import {
  LeafSchemaFieldEditor,
  MissingOptionalFields,
} from "./SchemaFieldParts";
import type { PropertyActions } from "./conditionPropertyActions";

export function DetectorFieldsEditor({
  actions,
  path,
  value,
  raw,
  optional = false,
}: {
  actions: PropertyActions;
  path: Path;
  value: JsonValue | undefined;
  raw: JsonValue | undefined;
  optional?: boolean;
}) {
  const [selectedDefinition, setSelectedDefinition] = useState(
    actions.detectorDefinitions[0]?.name ?? "",
  );
  if (isSharedUse(raw)) {
    const name = sharedUseName(raw);
    const definition = actions.detectorDefinitions.find((item) => item.name === name);
    if (!definition) {
      return <p className="error-text">共通Detectorが見つかりません: {name}</p>;
    }
    if (!isMapping(value)) {
      return <p className="error-text">Detector の解決結果がありません。</p>;
    }
    const fields = actions.schema.detectorFields[conditionType(value)] ?? [];
    const nestedExposure = definitionExposureInfo(actions.document, "detector", name);
    const useParentActions = actions.usageMode || actions.definitionMode;
    if (useParentActions) {
      return (
        <div className="nested-group">
          <div className="nested-title">
            共通Detector: {name}
            {actions.inlineDetector && actions.structureEditable(path) ? (
              <button
                className="icon"
                title="インライン化"
                onClick={() => actions.inlineDetector?.(path)}
              >
                ↧
              </button>
            ) : null}
          </div>
          <DetectorPreview
            detector={value}
            inputImage={actions.inputImage}
            referenceImages={actions.referenceImages}
            onPickInputImage={actions.onPickInputImage}
            onRequestReferenceImage={actions.onRequestReferenceImage}
          />
          {fields.map((field) => {
            const item = value[field.name];
            if (item === undefined) {
              return null;
            }
            return (
              <LeafSchemaFieldEditor
                key={field.name}
                actions={actions}
                field={field}
                path={[...path, field.name]}
                value={item}
              />
            );
          })}
          <MissingOptionalFields
            actions={actions}
            path={path}
            value={value}
            fields={fields}
          />
        </div>
      );
    }
    const overrides = new Set<string>();
    for (const [exposedPath, parameter] of nestedExposure.exposed) {
      if (sharedUseWith(raw)[parameter] !== undefined) {
        overrides.add(exposedPath);
      }
    }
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
      set: (itemPath, next) => actions.setDetectorUsage?.(path, itemPath, next),
      reset: actions.resetDetectorUsage
        ? (itemPath) => actions.resetDetectorUsage?.(path, itemPath)
        : undefined,
      readOnly: (itemPath) => !nestedExposure.exposed.has(pathKey(itemPath)),
      isExposed: (itemPath) => nestedExposure.exposed.has(pathKey(itemPath)),
      canExpose: () => false,
      structureEditable: () => false,
      inlineDetector: actions.inlineDetector
        ? () => actions.inlineDetector?.(path)
        : undefined,
    };
    if (!actions.setDetectorUsage) {
      return (
        <div className="usage-banner">
          <strong>共通Detector: {name}</strong>
          <span>共通Detectorの公開済みパラメーターをここで変更できます。</span>
        </div>
      );
    }
    return (
      <div className="nested-group">
        <div className="nested-title">
          共通Detector: {name}
          {actions.inlineDetector ? (
            <button
              className="icon"
              title="インライン化"
              onClick={() => actions.inlineDetector?.(path)}
            >
              ↧
            </button>
          ) : null}
        </div>
        <DetectorPreview
          detector={value}
          inputImage={nested.inputImage}
          referenceImages={nested.referenceImages}
          onPickInputImage={nested.onPickInputImage}
          onRequestReferenceImage={nested.onRequestReferenceImage}
        />
        {fields.map((field) => {
          const item = value[field.name];
          if (item === undefined) {
            return null;
          }
          return (
            <LeafSchemaFieldEditor
              key={field.name}
              actions={nested}
              field={field}
              path={[field.name]}
              value={item}
            />
          );
        })}
        <MissingOptionalFields actions={nested} path={[]} value={value} fields={fields} />
      </div>
    );
  }
  if (!isMapping(value)) {
    return <p className="error-text">detector は mapping である必要があります。</p>;
  }
  const type = scalar(value.type) ?? "";
  const fields = actions.schema.detectorFields[type] ?? [];
  return (
    <div className="nested-group">
      <div className="nested-title">
        detector
        {optional && actions.remove && !actions.readOnly(path) ? (
          <button
            className="icon"
            title="detector を削除"
            onClick={() => actions.remove?.(path)}
          >
            ×
          </button>
        ) : null}
      </div>
      <DetectorPreview
        detector={value}
        inputImage={actions.inputImage}
        referenceImages={actions.referenceImages}
        onPickInputImage={actions.onPickInputImage}
        onRequestReferenceImage={actions.onRequestReferenceImage}
      />
      <div className="setting-row">
        <span className="setting-label">type</span>
        {actions.changeDetectorType && actions.structureEditable(path) ? (
          <select
            value={type}
            onChange={(event) => actions.changeDetectorType?.(path, event.target.value)}
          >
            {Object.keys(actions.schema.detectorFields).map((name) => (
              <option key={name} value={name}>
                {name}
              </option>
            ))}
          </select>
        ) : (
          <span>{type}</span>
        )}
      </div>
      {fields.map((field) => {
        const item = value[field.name];
        if (item === undefined) {
          return null;
        }
        return (
          <LeafSchemaFieldEditor
            key={field.name}
            actions={actions}
            field={field}
            path={[...path, field.name]}
            value={item}
          />
        );
      })}
      <MissingOptionalFields actions={actions} path={path} value={value} fields={fields} />
      {actions.useDetector
        && actions.structureEditable(path)
        && actions.detectorDefinitions.length > 0 ? (
        <div className="inline-form">
          <select
            value={selectedDefinition}
            onChange={(event) => setSelectedDefinition(event.target.value)}
          >
            {actions.detectorDefinitions.map((definition) => (
              <option key={definition.name} value={definition.name}>
                {definition.name}
              </option>
            ))}
          </select>
          <button
            disabled={!selectedDefinition}
            onClick={() => actions.useDetector?.(path, selectedDefinition)}
          >
            共通Detectorを使用
          </button>
        </div>
      ) : null}
    </div>
  );
}
