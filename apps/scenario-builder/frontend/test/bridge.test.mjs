import assert from "node:assert/strict";
import test from "node:test";
import { listenToHost } from "../src/bridge.ts";
import { isStatePublicationError } from "../src/hostError.ts";

function webviewMessages(t) {
  const webview = new EventTarget();
  const previousWindow = globalThis.window;
  globalThis.window = { chrome: { webview } };
  t.after(() => {
    if (previousWindow === undefined) {
      delete globalThis.window;
    } else {
      globalThis.window = previousWindow;
    }
  });
  return (data) => webview.dispatchEvent(new MessageEvent("message", { data }));
}

function editorMessages(received) {
  return {
    onState: (state) => received.push(["state", state]),
    onError: (error) => received.push(["error", error]),
    onAssetAdded: (asset) => received.push(["asset", asset]),
    onCancelled: () => received.push(["cancelled"]),
    onInputImage: (image) => received.push(["input", image]),
    onReferenceImage: (reference, url) => received.push(["reference", reference, url]),
  };
}

test("only the mounted editor receives WebView messages after a remount", (t) => {
  const send = webviewMessages(t);
  const firstMessages = [];
  const currentMessages = [];
  const firstDetach = listenToHost(editorMessages(firstMessages));
  const initialState = { type: "state", version: 1 };
  send(initialState);
  firstDetach();

  const detach = listenToHost(editorMessages(currentMessages));
  const state = { type: "state", version: 2 };
  const asset = "Asset/start.png";
  send(state);
  send({ type: "assetAdded", asset });
  detach();
  send({ type: "state", version: 3 });

  assert.deepEqual(firstMessages, [["state", initialState]]);
  assert.deepEqual(currentMessages, [["state", state], ["asset", asset]]);
});

test("preview messages reach the matching callback when their data is usable", (t) => {
  const send = webviewMessages(t);
  const received = [];
  const detach = listenToHost(editorMessages(received));
  t.after(detach);

  send({ type: "inputImage", name: "missing.png" });
  send({ type: "referenceImage", url: "https://app.local/reference.png" });
  const image = { name: "input.png", path: "Asset/input.png", url: "https://app.local/input.png" };
  send({ type: "inputImage", ...image });
  send({ type: "referenceImage", reference: "Asset/start.png", url: "https://app.local/start.png" });

  assert.deepEqual(received, [
    ["input", image],
    ["reference", "Asset/start.png", "https://app.local/start.png"],
  ]);
});

test("cancelled responses reach the matching callback", (t) => {
  const send = webviewMessages(t);
  const received = [];
  const detach = listenToHost(editorMessages(received));
  t.after(detach);

  send({ type: "cancelled" });

  assert.deepEqual(received, [["cancelled"]]);
});

test("asset acknowledgments forward their request id", (t) => {
  const send = webviewMessages(t);
  const received = [];
  const detach = listenToHost({
    onState() {},
    onError() {},
    onAssetAdded(asset, requestId) {
      received.push(["asset", asset, requestId]);
    },
    onCancelled() {},
    onInputImage() {},
    onReferenceImage() {},
  });
  t.after(detach);

  send({ type: "assetAdded", asset: "Asset/source.png", requestId: 31 });

  assert.deepEqual(received, [["asset", "Asset/source.png", 31]]);
});

test("state publication errors preserve the following asset acknowledgment", (t) => {
  const send = webviewMessages(t);
  const applied = [];
  let pendingAsset = null;
  const detach = listenToHost({
    onState() {},
    onError(error) {
      if (!isStatePublicationError(error)) {
        pendingAsset = null;
      }
    },
    onAssetAdded(asset) {
      const apply = pendingAsset;
      pendingAsset = null;
      apply?.(asset);
    },
    onCancelled() {},
    onInputImage() {},
    onReferenceImage() {},
  });
  t.after(detach);

  pendingAsset = (asset) => applied.push(asset);
  send({ type: "error", message: "could not list workspace scenarios", scope: "state" });
  send({ type: "assetAdded", asset: "Asset/source.png" });

  assert.deepEqual(applied, ["Asset/source.png"]);
});

test("import errors cancel the pending asset action", (t) => {
  const send = webviewMessages(t);
  let applied = false;
  let pendingAsset = () => {
    applied = true;
  };
  const detach = listenToHost({
    onState() {},
    onError(error) {
      if (!isStatePublicationError(error)) {
        pendingAsset = null;
      }
    },
    onAssetAdded(asset) {
      const apply = pendingAsset;
      pendingAsset = null;
      apply?.(asset);
    },
    onCancelled() {},
    onInputImage() {},
    onReferenceImage() {},
  });
  t.after(detach);

  send({ type: "error", message: "could not import image" });
  send({ type: "assetAdded", asset: "Asset/source.png" });

  assert.equal(applied, false);
});
