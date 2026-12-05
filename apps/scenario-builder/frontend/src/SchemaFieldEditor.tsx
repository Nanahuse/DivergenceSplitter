import type { FieldSchema, JsonValue, Path } from "./model";
import { DetectorFieldsEditor } from "./DetectorFieldsEditor";
import { LeafSchemaFieldEditor } from "./SchemaFieldParts";
import type { PropertyActions } from "./conditionPropertyActions";

export function SchemaFieldEditor({
  actions,
  field,
  path,
  value,
  raw,
}: {
  actions: PropertyActions;
  field: FieldSchema;
  path: Path;
  value: JsonValue | undefined;
  raw: JsonValue | undefined;
}) {
  if (field.kind === "detector") {
    return (
      <DetectorFieldsEditor
        actions={actions}
        path={path}
        value={value}
        raw={raw}
        optional={!field.required}
      />
    );
  }
  return (
    <LeafSchemaFieldEditor
      actions={actions}
      field={field}
      path={path}
      value={value}
    />
  );
}
