import { useEffect, useId, useMemo, useRef, useState } from "react";
import {
  isMapping,
  pathKey,
  scalar,
  type FieldSchema,
  type JsonValue,
  type Path,
} from "./model";
import { SettingRow } from "./ConditionFields";
import type { PropertyActions } from "./conditionPropertyActions";
import {
  exposureControl,
  type ExposureControl,
} from "./conditionSettingsUtils";

function assetName(asset: string): string {
  return asset.replace(/^Asset\//, "");
}

export function RoiFieldsEditor({
  actions,
  path,
  value,
  field,
}: {
  actions: PropertyActions;
  path: Path;
  value: JsonValue | undefined;
  field: FieldSchema;
}) {
  if (!isMapping(value)) {
    return <p className="error-text">roi は mapping である必要があります。</p>;
  }
  return (
    <div className="nested-group">
      <div className="nested-title">
        roi
        {!field.required && actions.remove && !actions.readOnly(path) ? (
          <button className="icon" title="roi を削除" onClick={() => actions.remove?.(path)}>
            ×
          </button>
        ) : null}
      </div>
      {(["x", "y", "width", "height"] as const).map((key) => (
        <SettingRow
          key={key}
          label={key}
          value={value[key]}
          overridden={actions.overrides.has(pathKey([...path, key]))}
          readOnly={actions.readOnly([...path, key])}
          expose={exposureControl(actions, [...path, key])}
          onReset={
            actions.reset && actions.overrides.has(pathKey([...path, key]))
              ? () => actions.reset?.([...path, key])
              : undefined
          }
          onCommit={(next) => actions.set([...path, key], next)}
        />
      ))}
    </div>
  );
}

export function AssetSelect({
  actions,
  path,
  value,
  overridden,
  reset,
  readOnly = false,
  expose,
  label = "reference",
}: {
  actions: PropertyActions;
  path: Path;
  value: JsonValue | undefined;
  overridden: boolean;
  reset?: () => void;
  readOnly?: boolean;
  label?: string;
  expose?: ExposureControl;
}) {
  const [open, setOpen] = useState(false);
  const [query, setQuery] = useState("");
  const searchRef = useRef<HTMLInputElement>(null);
  const titleId = useId();
  const current = scalar(value) ?? "";
  const known = actions.assets.includes(current);
  const filtered = useMemo(() => {
    const term = query.trim().toLocaleLowerCase();
    if (!term) {
      return actions.assets;
    }
    return actions.assets.filter((asset) =>
      asset.toLocaleLowerCase().includes(term)
      || assetName(asset).toLocaleLowerCase().includes(term)
    );
  }, [actions.assets, query]);

  useEffect(() => {
    if (!open) {
      return;
    }
    setQuery("");
    const timer = window.setTimeout(() => searchRef.current?.focus(), 0);
    const onKeyDown = (event: KeyboardEvent) => {
      if (event.key === "Escape") {
        setOpen(false);
      }
    };
    window.addEventListener("keydown", onKeyDown);
    return () => {
      window.clearTimeout(timer);
      window.removeEventListener("keydown", onKeyDown);
    };
  }, [open]);

  return (
    <>
      <div className="asset-setting">
        <div className="asset-setting-header">
          <span className="setting-label">{label}</span>
          {overridden ? <span className="override-badge">この使用箇所</span> : null}
          {expose ? (
            <label className="expose-toggle" title="使用箇所から変更できるようにする">
              <input
                type="checkbox"
                checked={expose.exposed}
                disabled={expose.disabled}
                onChange={(event) => expose.onChange(event.target.checked)}
              />
              公開
            </label>
          ) : null}
        </div>
        <div className="asset-setting-controls">
          <span
            className={current ? "asset-current" : "asset-current empty"}
            title={current || undefined}
          >
            {current ? assetName(current) : "未選択"}
            {current !== "" && !known ? " (見つかりません)" : ""}
          </span>
          <button
            type="button"
            className="asset-change"
            disabled={readOnly}
            onClick={() => setOpen(true)}
          >
            変更
          </button>
          {reset ? (
            <button
              type="button"
              className="icon"
              title="共通定義の値に戻す"
              onClick={reset}
            >
              ↺
            </button>
          ) : (
            <span />
          )}
        </div>
      </div>

      {open ? (
        <div
          className="asset-dialog-backdrop"
          onMouseDown={() => setOpen(false)}
        >
          <div
            className="asset-dialog"
            role="dialog"
            aria-modal="true"
            aria-labelledby={titleId}
            onMouseDown={(event) => event.stopPropagation()}
          >
            <div className="asset-dialog-header">
              <h2 id={titleId}>参照画像を選択</h2>
              <button
                type="button"
                className="icon"
                title="閉じる"
                onClick={() => setOpen(false)}
              >
                ×
              </button>
            </div>
            <div className="asset-dialog-search">
              <input
                ref={searchRef}
                value={query}
                aria-label="ファイル名で検索"
                placeholder="ファイル名で検索"
                onChange={(event) => setQuery(event.target.value)}
              />
            </div>
            <div className="asset-dialog-list">
              {filtered.map((asset) => (
                <button
                  type="button"
                  key={asset}
                  className={
                    asset === current
                      ? "asset-dialog-option selected"
                      : "asset-dialog-option"
                  }
                  onClick={() => {
                    actions.set(path, asset);
                    setOpen(false);
                  }}
                >
                  <span title={asset}>{assetName(asset)}</span>
                  {asset === current ? (
                    <span className="mode-hint">選択中</span>
                  ) : null}
                </button>
              ))}
              {filtered.length === 0 ? (
                <p className="muted asset-dialog-empty">
                  {actions.assets.length === 0
                    ? "Asset に画像がありません。新規追加してください。"
                    : "一致する画像がありません。"}
                </p>
              ) : null}
            </div>
            <div className="asset-dialog-footer">
              <span className="muted">
                {filtered.length} / {actions.assets.length} 件
              </span>
              {!readOnly && actions.addAsset ? (
                <button
                  type="button"
                  onClick={() =>
                    actions.addAsset?.((asset) => {
                      actions.set(path, asset);
                      setOpen(false);
                    })
                  }
                >
                  ＋ 新規追加...
                </button>
              ) : null}
            </div>
          </div>
        </div>
      ) : null}
    </>
  );
}

export function ExposedRoiEditor({
  actions,
  path,
  value,
  label,
  overridden,
  reset,
}: {
  actions: PropertyActions;
  path: Path;
  value: JsonValue | undefined;
  label: string;
  overridden: boolean;
  reset?: () => void;
}) {
  const mapping = isMapping(value) ? value : {};
  const effective: Record<string, JsonValue> = {
    x: "0",
    y: "0",
    width: "1",
    height: "1",
    ...mapping,
  };
  const readOnly = actions.readOnly(path);
  return (
    <div className="exposed-roi-editor">
      <div className="exposed-parameter-header">
        <span>{label}</span>
        {overridden ? <span className="override-badge">この使用箇所</span> : null}
        {!readOnly && reset ? (
          <button
            type="button"
            className="icon"
            title="共通定義の値に戻す"
            onClick={reset}
          >
            ↺
          </button>
        ) : null}
      </div>
      {(["x", "y", "width", "height"] as const).map((key) => (
        <SettingRow
          key={key}
          label={key}
          value={effective[key]}
          readOnly={readOnly}
          onCommit={(next) =>
            actions.set(path, { ...effective, [key]: next })
          }
        />
      ))}
    </div>
  );
}
