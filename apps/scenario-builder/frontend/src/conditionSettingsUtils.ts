import type { Path } from "./model";
import type { PropertyActions } from "./conditionPropertyActions";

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
