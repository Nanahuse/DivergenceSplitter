import {
  conditionType,
  isMapping,
  isParameterReference,
  isSharedUse,
  sharedUseName,
  type JsonValue,
  type Path,
} from "./model";
import { DetectorFieldsEditor } from "./DetectorFieldsEditor";
import { MissingOptionalFields } from "./SchemaFieldParts";
import { SchemaFieldEditor } from "./SchemaFieldEditor";
import { Tooltip } from "./Tooltip";
import type { PropertyActions } from "./conditionPropertyActions";

export function SettingsEditor({
  value,
  basePath,
  actions,
}: {
  value: JsonValue | undefined;
  basePath: Path;
  actions: PropertyActions;
}) {
  if (isParameterReference(value)) {
    return <p className="muted">共通定義のパラメーターです: {value.$param}</p>;
  }
  if (isSharedUse(value)) {
    return (
      <div className="usage-banner">
        <strong>共通Condition: {sharedUseName(value)}</strong>
        <span>この使用箇所の値は共通定義から取得しています。</span>
      </div>
    );
  }
  if (!isMapping(value)) {
    return <p className="muted">設定できる Condition mapping がありません。</p>;
  }
  const type = conditionType(value);
  const fields = actions.schema.conditionFields[type];
  if (!fields) {
    const detectorFields = actions.schema.detectorFields[type];
    if (detectorFields) {
      return (
        <DetectorFieldsEditor
          actions={actions}
          path={basePath}
          value={value}
          raw={actions.rawValue(basePath)}
        />
      );
    }
    return <p className="error-text">未対応の Condition 型です: {type}</p>;
  }
  const missingRequired = fields.filter(
    (field) => field.required && value[field.name] === undefined,
  );
  const typeControl = actions.changeConditionType && actions.structureEditable(basePath) ? (
    <select
      value={type}
      onChange={(event) => actions.changeConditionType?.(event.target.value)}
    >
      {Object.keys(actions.schema.conditionFields).map((name) => (
        <option key={name} value={name}>
          {name}
        </option>
      ))}
    </select>
  ) : (
    <span tabIndex={type === "then" ? 0 : undefined}>{type}</span>
  );
  return (
    <div className="settings-editor">
      <div className="setting-row">
        <span className="setting-label">type</span>
        <Tooltip
          align="end"
          content={type === "then" ? (
            <>
              <strong>then</strong>
              <span>
                複数の条件を順番に判定し、すべて成立したときに1つの操作を実行します。
              </span>
            </>
          ) : undefined}
        >
          {typeControl}
        </Tooltip>
      </div>
      {missingRequired.map((field) => (
        <div key={field.name} className="setting-row">
          <span className="setting-label">{field.name}</span>
          <span className="error-text">必須項目がありません</span>
          {!actions.readOnly([...basePath, field.name]) ? (
            <button
              className="icon"
              onClick={() =>
                actions.set([...basePath, field.name], structuredClone(field.default))
              }
            >
              +
            </button>
          ) : null}
        </div>
      ))}
      {fields.map((field) => {
        const item = value[field.name];
        if (item === undefined) {
          return null;
        }
        return (
          <SchemaFieldEditor
            key={field.name}
            actions={actions}
            field={field}
            path={[...basePath, field.name]}
            value={item}
            raw={actions.rawValue([...basePath, field.name])}
          />
        );
      })}
      <MissingOptionalFields
        actions={actions}
        path={basePath}
        value={value}
        fields={fields}
      />
      <div className="muted">
        {actions.usageMode
          ? "共通定義で公開された項目だけ変更できます。"
          : actions.definitionMode
            ? "各項目の「公開」を選ぶと、使用箇所から値を変更できます。"
            : null}
      </div>
    </div>
  );
}
