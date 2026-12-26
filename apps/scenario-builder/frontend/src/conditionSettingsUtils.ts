import { isNestedExposurePath, type FieldSchema, type Path } from "./model.ts";
import type { PropertyActions } from "./conditionPropertyActions.ts";

export interface ExposureControl {
  exposed: boolean;
  disabled: boolean;
  onChange: (exposed: boolean) => void;
}

export function exposureControl(
  actions: PropertyActions,
  path: Path,
): ExposureControl | undefined {
  if (!actions.toggleExposure) {
    return undefined;
  }
  const exposed = actions.isExposed(path);
  return {
    exposed,
    disabled: !exposed && !actions.canExpose(path),
    onChange: (next: boolean) => actions.toggleExposure?.(path, next),
  };
}

export function schemaFieldRemoveControl(
  actions: PropertyActions,
  field: FieldSchema,
  path: Path,
): (() => void) | undefined {
  const remove = actions.remove;
  if (
    !remove
    || field.required
    || actions.readOnly(path)
    || isNestedExposurePath(actions.exposure, path)
    || actions.isExposed(path)
  ) {
    return undefined;
  }
  return () => remove(path);
}
