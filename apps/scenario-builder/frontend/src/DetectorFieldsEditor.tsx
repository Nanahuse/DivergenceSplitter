import { useState } from "react";
import {
  conditionType,
  isMapping,
  isSharedUse,
  scalar,
  sharedUseName,
  type JsonValue,
  type Path,
} from "./model";
import { DetectorPreview } from "./DetectorPreview";
import {
  LeafSchemaFieldEditor,
  MissingOptionalFields,
} from "./SchemaFieldParts";
import {
  buildDetectorUsageActions,
  parentDetectorActionsRequired,
  type PropertyActions,
} from "./conditionPropertyActions";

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
    if (parentDetectorActionsRequired(actions)) {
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
    const routing = buildDetectorUsageActions(actions, path, raw, value, name);
    const nested = routing.nested;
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
          const target = routing.fieldActions([field.name]);
          return (
            <LeafSchemaFieldEditor
              key={field.name}
              actions={target.actions}
              field={field}
              path={target.path}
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
