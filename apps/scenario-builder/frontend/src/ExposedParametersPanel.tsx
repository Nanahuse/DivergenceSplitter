import {
  pathFromKey,
  pathKey,
  valueAtPath,
  type DefinitionExposureInfo,
  type JsonValue,
  type Path,
} from "./model";
import { SettingRow } from "./ConditionFields";
import {
  AssetSelect,
  ExposedRoiEditor,
} from "./ConditionInputs";
import type { PropertyActions } from "./conditionPropertyActions";

export function ExposedParametersPanel({
  conditionName,
  exposure,
  resolvedRoot,
  actions,
}: {
  conditionName: string;
  exposure: DefinitionExposureInfo | null;
  resolvedRoot: JsonValue | undefined;
  actions: PropertyActions;
}) {
  if (!exposure || exposure.exposed.size === 0) {
    return null;
  }
  const entries: {
    parameter: string;
    path: Path;
    label: string;
    value: JsonValue | undefined;
    overridden: boolean;
  }[] = [];
  const seen = new Set<string>();
  for (const [key, parameter] of exposure.exposed) {
    if (seen.has(parameter)) {
      continue;
    }
    seen.add(parameter);
    const path = pathFromKey(key);
    const owner = exposure.owners.get(key)?.name ?? conditionName;
    const leaf = String(path[path.length - 1] ?? "");
    entries.push({
      parameter,
      path,
      label: `${owner} / ${leaf}`,
      value: valueAtPath(resolvedRoot, path),
      overridden: actions.overrides.has(pathKey(path)),
    });
  }
  if (entries.length === 0) {
    return null;
  }
  return (
    <section className="exposed-parameters">
      <div className="exposed-parameters-header">
        <h3>公開パラメーター</h3>
        <span>共通Condition: {conditionName}</span>
      </div>
      <div className="exposed-parameters-list">
        {entries.map((entry) => {
          const readOnly = actions.readOnly(entry.path);
          const reset = entry.overridden && actions.reset
            ? () => actions.reset?.(entry.path)
            : undefined;
          const leaf = String(entry.path[entry.path.length - 1] ?? "");
          if (leaf === "reference" && typeof entry.value === "string") {
            return (
              <AssetSelect
                key={`${entry.parameter}-${entry.path.join("/")}`}
                actions={actions}
                path={entry.path}
                value={entry.value}
                overridden={entry.overridden}
                reset={reset}
                readOnly={readOnly}
                label={entry.label}
              />
            );
          }
          if (leaf === "roi") {
            return (
              <ExposedRoiEditor
                key={`${entry.parameter}-${entry.path.join("/")}`}
                actions={actions}
                path={entry.path}
                value={entry.value}
                label={entry.label}
                overridden={entry.overridden}
                reset={reset}
              />
            );
          }
          return (
            <SettingRow
              key={`${entry.parameter}-${entry.path.join("/")}`}
              label={entry.label}
              value={entry.value}
              overridden={entry.overridden}
              readOnly={readOnly}
              onCommit={(next) => actions.set(entry.path, next)}
              onReset={reset}
            />
          );
        })}
      </div>
    </section>
  );
}
