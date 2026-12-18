import { useState } from "react";
import {
  isNestedExposurePath,
  isSequence,
  pathKey,
  type FieldSchema,
  type JsonValue,
  type Path,
} from "./model";
import { SettingRow } from "./ConditionFields";
import {
  AssetSelect,
  RoiFieldsEditor,
} from "./ConditionInputs";
import { exposureControl } from "./conditionSettingsUtils";
import type { PropertyActions } from "./conditionPropertyActions";

export function MissingOptionalFields({
  actions,
  path,
  value,
  fields,
}: {
  actions: PropertyActions;
  path: Path;
  value: Record<string, JsonValue>;
  fields: FieldSchema[];
}) {
  const [selected, setSelected] = useState("");
  const present = new Set(Object.keys(value));
  const missing = fields.filter((field) => !field.required && !present.has(field.name));
  if (missing.length === 0) {
    return null;
  }
  if (actions.usageMode) {
    const exposedMissing = missing.filter((field) =>
      !actions.readOnly([...path, field.name]),
    );
    if (exposedMissing.length === 0) {
      return null;
    }
    return (
      <div className="nested-group">
        <div className="nested-title">公開パラメーター</div>
        {exposedMissing.map((field) => {
          const fieldPath = [...path, field.name];
          const overridden = actions.overrides.has(pathKey(fieldPath));
          const reset = actions.reset && overridden && !actions.readOnly(fieldPath)
            ? () => actions.reset?.(fieldPath)
            : undefined;
          return (
            <SettingRow
              key={field.name}
              label={field.name}
              value={undefined}
              overridden={overridden}
              expose={exposureControl(actions, fieldPath)}
              onCommit={(next) => actions.set(fieldPath, next)}
              onReset={reset}
            />
          );
        })}
      </div>
    );
  }
  if (isNestedExposurePath(actions.exposure, path)) {
    const exposableMissing = missing.filter((field) =>
      actions.canExpose([...path, field.name]),
    );
    if (exposableMissing.length === 0) {
      return null;
    }
    return (
      <div className="nested-group">
        <div className="nested-title">公開できるパラメーター</div>
        {exposableMissing.map((field) => (
          <SettingRow
            key={field.name}
            label={field.name}
            value={undefined}
            readOnly={actions.readOnly([...path, field.name])}
            expose={exposureControl(actions, [...path, field.name])}
            onCommit={(next) => actions.set([...path, field.name], next)}
          />
        ))}
      </div>
    );
  }
  const editableMissing = missing.filter((field) =>
    !actions.readOnly([...path, field.name]),
  );
  if (editableMissing.length === 0) {
    return null;
  }
  const current = editableMissing.some((field) => field.name === selected)
    ? selected
    : editableMissing[0].name;
  return (
    <div className="inline-form">
      <select value={current} onChange={(event) => setSelected(event.target.value)}>
        {editableMissing.map((field) => (
          <option key={field.name} value={field.name}>
            {field.name}
          </option>
        ))}
      </select>
      <button
        onClick={() => {
          const field = editableMissing.find((item) => item.name === current);
          if (field) {
            actions.set([...path, field.name], structuredClone(field.default));
          }
        }}
      >
        任意項目を追加
      </button>
    </div>
  );
}

export function LeafSchemaFieldEditor({
  actions,
  field,
  path,
  value,
}: {
  actions: PropertyActions;
  field: FieldSchema;
  path: Path;
  value: JsonValue | undefined;
}) {
  const overridden = actions.overrides.has(pathKey(path));
  const readOnly = actions.readOnly(path);
  const nested = isNestedExposurePath(actions.exposure, path);
  const exposed = actions.isExposed(path);
  const remove = field.required || readOnly || nested || exposed
    ? undefined
    : () => actions.remove?.(path);
  const reset = actions.reset && overridden && !readOnly
    ? () => actions.reset?.(path)
    : undefined;
  const expose = exposureControl(actions, path);
  if (field.kind === "roi") {
    return <RoiFieldsEditor actions={actions} path={path} value={value} field={field} />;
  }
  if (field.kind === "condition") {
    return (
      <div className="setting-row">
        <span className="setting-label">{field.name}</span>
        <span className="muted">中央ペインで編集</span>
      </div>
    );
  }
  if (field.kind === "condition_list") {
    return (
      <div className="setting-row">
        <span className="setting-label">{field.name}</span>
        <span className="muted">
          {isSequence(value) ? value.length : 0} 件（中央ペインで編集）
        </span>
      </div>
    );
  }
  if (field.name === "reference" && field.kind === "text") {
    return (
      <AssetSelect
        actions={actions}
        path={path}
        value={value}
        overridden={overridden}
        reset={reset}
        readOnly={readOnly}
        expose={expose}
      />
    );
  }
  if (field.kind === "number_list") {
    return (
      <SettingRow
        label={field.name}
        value={value}
        overridden={overridden}
        readOnly={readOnly}
        expose={expose}
        onCommit={(next) => {
          if (isSequence(next)) {
            actions.set(path, next);
          }
        }}
        onReset={reset}
        onRemove={remove}
      />
    );
  }
  return (
    <SettingRow
      label={field.name}
      value={value}
      overridden={overridden}
      readOnly={readOnly}
      expose={expose}
      onCommit={(next) => actions.set(path, next)}
      onReset={reset}
      onRemove={remove}
    />
  );
}
