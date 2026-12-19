import { useCallback, useEffect, useRef, useState } from "react";
import {
  isWebViewHost,
  listenToHost,
  reserveHostRequestId,
  sendCommand,
  sendToHost,
} from "./bridge.ts";
import { isStatePublicationError } from "./hostError.ts";
import {
  emptyDemoState,
  isDefinitionReadOnly,
  type DefinitionKind,
  type EditorState,
  type Path,
  type PreviewImage,
} from "./model.ts";
import {
  adjustSelectionForSplitStateChange,
  reconcileSelectedConditionPath,
  selectionPath,
  splitMutationForCommand,
  type Selection,
  type SplitMutation,
} from "./selection.ts";

type PendingCommand =
  | { action: "command"; mutation: SplitMutation | null; requestId: number }
  | { action: "shared-definitions"; requestId: number }
  | { action: "undo" | "redo"; requestId: number };

type PendingRename = {
  kind: "condition-definition" | "detector-definition";
  to: string;
  requestId: number;
};

interface EditorSelection {
  selection: Selection;
  selectedPath: Path | null;
}

type PendingAsset = {
  requestId: number;
  apply: (asset: string) => void;
};

function selectedDefinitionExists(state: EditorState, selection: Selection): boolean {
  if (selection?.kind === "condition-definition") {
    return state.document.definitions.conditions.some(
      (definition) => definition.name === selection.name,
    );
  }
  if (selection?.kind === "detector-definition") {
    return state.document.definitions.detectors.some(
      (definition) => definition.name === selection.name,
    );
  }
  return true;
}

export function useEditorSession() {
  const preview = !isWebViewHost();
  const [state, setState] = useState<EditorState | null>(() =>
    preview ? emptyDemoState() : null,
  );
  const [error, setError] = useState<string | null>(null);
  const [inputImage, setInputImage] = useState<PreviewImage | null>(null);
  const [referenceImages, setReferenceImages] = useState<Record<string, string>>({});
  const [location, setLocation] = useState<EditorSelection>({
    selection: null,
    selectedPath: null,
  });
  const locationRef = useRef(location);
  const pendingAssets = useRef<PendingAsset[]>([]);
  const pendingRename = useRef<PendingRename | null>(null);
  const pendingCommands = useRef<PendingCommand[]>([]);
  const stateRef = useRef<EditorState | null>(state);

  const select = useCallback((selection: Selection, selectedPath = selectionPath(selection)) => {
    const next = { selection, selectedPath };
    locationRef.current = next;
    setLocation(next);
  }, []);

  const selectPath = useCallback((path: Path) => {
    select(locationRef.current.selection, path);
  }, [select]);

  useEffect(() => {
    const consumePendingCommand = (requestId?: number): PendingCommand | null => {
      const pending = pendingCommands.current;
      if (requestId === undefined) {
        return pending.shift() ?? null;
      }
      const index = pending.findIndex((entry) => entry.requestId === requestId);
      if (index === -1) {
        return null;
      }
      return pending.splice(index, 1)[0];
    };

    const consumePendingAsset = (requestId?: number): ((asset: string) => void) | null => {
      const pending = pendingAssets.current;
      if (requestId === undefined) {
        return pending.shift()?.apply ?? null;
      }
      const index = pending.findIndex((entry) => entry.requestId === requestId);
      if (index === -1) {
        return null;
      }
      return pending.splice(index, 1)[0].apply;
    };

    const detach = listenToHost({
      onState(nextState, requestId) {
        const pending = consumePendingCommand(requestId);
        const previousState = stateRef.current;
        if (previousState) {
          const current = locationRef.current;
          const next = !pending || pending.action === "shared-definitions"
            ? reconcileSelectedConditionPath(
                current.selection,
                current.selectedPath,
                nextState.document,
              )
            : adjustSelectionForSplitStateChange(
                current.selection,
                current.selectedPath,
                previousState.document.splits,
                nextState.document.splits,
                previousState.document.split_ids,
                nextState.document.split_ids,
                pending.action === "command" ? pending.mutation : undefined,
                nextState.document,
              );
          if (next.selection !== current.selection || next.selectedPath !== current.selectedPath) {
            select(next.selection, next.selectedPath);
          }
        }
        const rename = pendingRename.current;
        if (rename && (requestId === undefined || rename.requestId === requestId)) {
          const definitions = rename.kind === "condition-definition"
            ? nextState.document.definitions.conditions
            : nextState.document.definitions.detectors;
          if (definitions.some((definition) => definition.name === rename.to)) {
            pendingRename.current = null;
            select({ kind: rename.kind, name: rename.to });
          }
        }
        if (!selectedDefinitionExists(nextState, locationRef.current.selection)) {
          select(null);
        }
        stateRef.current = nextState;
        setState(nextState);
        setError(nextState.warning ?? null);
      },
      onError(hostError, requestId) {
        if (!isStatePublicationError(hostError)) {
          const pending = pendingAssets.current;
          if (requestId === undefined) {
            pending.splice(0);
          } else {
            const index = pending.findIndex((entry) => entry.requestId === requestId);
            if (index !== -1) {
              pending.splice(index, 1);
            }
          }
        }
        const rename = pendingRename.current;
        if (requestId === undefined || (rename && rename.requestId === requestId)) {
          pendingRename.current = null;
        }
        consumePendingCommand(requestId);
        setError(hostError.message);
      },
      onCancelled(requestId) {
        if (requestId === undefined) {
          const pending = pendingCommands.current;
          if (pending[0]?.action === "shared-definitions") {
            pending.shift();
          }
          return;
        }
        const assetIndex = pendingAssets.current.findIndex((entry) =>
          entry.requestId === requestId);
        if (assetIndex !== -1) {
          pendingAssets.current.splice(assetIndex, 1);
        }
        const pending = pendingCommands.current;
        const index = pending.findIndex((entry) =>
          entry.requestId === requestId && entry.action === "shared-definitions");
        if (index !== -1) {
          pending.splice(index, 1);
        }
      },
      onAssetAdded(asset, requestId) {
        const apply = consumePendingAsset(requestId);
        apply?.(asset);
      },
      onInputImage: setInputImage,
      onReferenceImage(reference, url) {
        setReferenceImages((images) => ({ ...images, [reference]: url }));
      },
    });
    sendToHost({ type: "ready" });
    return detach;
  }, [select]);

  const workspaceRoot = state?.workspace?.root ?? null;
  useEffect(() => {
    setInputImage(null);
    setReferenceImages({});
  }, [workspaceRoot]);

  const { selection, selectedPath } = location;
  const splits = state?.document.splits;
  useEffect(() => {
    if (!splits || !selection) {
      return;
    }
    if (selection.kind === "split" && selection.index >= splits.length) {
      select(null);
    } else if (selection.kind === "rule" && !splits[selection.split]?.rules[selection.rule]) {
      select(null);
    } else if (selection.kind === "sequence-rule"
        && !splits[selection.split]?.rules[selection.rule]?.sequence?.[selection.step]) {
      select(null);
    }
  }, [select, selection, splits]);

  const runCommand = useCallback((command: Record<string, unknown>) => {
    if (preview) {
      return undefined;
    }
    const action = command.type;
    const requestId = reserveHostRequestId();
    pendingCommands.current.push(action === "undo" || action === "redo"
      ? { action, requestId }
      : { action: "command", mutation: splitMutationForCommand(command), requestId });
    sendCommand(command, requestId);
    return requestId;
  }, [preview]);

  const pickSharedDefinitions = useCallback(() => {
    if (preview) {
      return;
    }
    const requestId = reserveHostRequestId();
    pendingCommands.current.push({ action: "shared-definitions", requestId });
    sendToHost({ type: "pickSharedDefinitions" }, requestId);
  }, [preview]);

  const clearSharedDefinitions = useCallback(() => {
    if (preview) {
      return;
    }
    const requestId = reserveHostRequestId();
    pendingCommands.current.push({ action: "shared-definitions", requestId });
    sendToHost({ type: "clearSharedDefinitions" }, requestId);
  }, [preview]);

  const requestRenameDefinition = useCallback((kind: DefinitionKind, from: string, to: string) => {
    if (preview || from === to) {
      return;
    }
    const definitions = kind === "condition"
      ? state?.document.definitions.conditions
      : state?.document.definitions.detectors;
    if (isDefinitionReadOnly(definitions?.find((item) => item.name === from))) {
      return;
    }
    const requestId = runCommand({
      type: kind === "condition" ? "rename_condition_definition" : "rename_detector_definition",
      from,
      to,
    });
    if (requestId !== undefined) {
      pendingRename.current = {
        kind: kind === "condition" ? "condition-definition" : "detector-definition",
        to,
        requestId,
      };
    }
  }, [preview, runCommand, state]);

  const addAsset = useCallback((apply: (asset: string) => void) => {
    if (!preview) {
      const requestId = reserveHostRequestId();
      pendingAssets.current.push({ requestId, apply });
      sendToHost({ type: "addAsset" }, requestId);
    }
  }, [preview]);

  const pickInputImage = useCallback(() => {
    if (!preview) {
      sendToHost({ type: "pickInputImage" });
    }
  }, [preview]);

  const requestReferenceImage = useCallback((reference: string) => {
    if (!preview && reference) {
      sendToHost({ type: "loadReferenceImage", reference });
    }
  }, [preview]);

  useEffect(() => {
    const onKeyDown = (event: KeyboardEvent) => {
      if (!(event.ctrlKey || event.metaKey)) {
        return;
      }
      const key = event.key.toLowerCase();
      if (key === "z" && !event.shiftKey) {
        event.preventDefault();
        runCommand({ type: "undo" });
      } else if (key === "y" || (key === "z" && event.shiftKey)) {
        event.preventDefault();
        runCommand({ type: "redo" });
      } else if (key === "s") {
        event.preventDefault();
        sendToHost({ type: event.shiftKey ? "saveAs" : "save" });
      } else if (key === "o") {
        event.preventDefault();
        sendToHost({ type: "open" });
      } else if (key === "n") {
        event.preventDefault();
        sendToHost({ type: "new" });
      }
    };
    window.addEventListener("keydown", onKeyDown);
    return () => window.removeEventListener("keydown", onKeyDown);
  }, [runCommand]);

  return {
    state,
    preview,
    error,
    clearError: () => setError(null),
    selection,
    selectedPath,
    select,
    selectPath,
    runCommand,
    requestRenameDefinition,
    addAsset,
    inputImage,
    referenceImages,
    pickInputImage,
    requestReferenceImage,
    pickSharedDefinitions,
    clearSharedDefinitions,
  };
}
