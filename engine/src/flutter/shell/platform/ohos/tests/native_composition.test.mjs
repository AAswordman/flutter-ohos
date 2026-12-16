import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { stripTypeScriptTypes } from 'node:module';
import test from 'node:test';
import vm from 'node:vm';

const ets = new URL('../flutter_embedding/flutter/src/main/ets/', import.meta.url);

/** Loads production ArkTS state machines with recording ArkUI boundary objects. */
function fixture() {
  const calls = [];
  class FlutterView {
    layers = [];
    dv = { children: [] };
    getNativeViewCompositions() { return this.layers; }
    getDVModel() { return this.dv; }
  }
  class Node {
    setRenderOption(...args) { this.options = args; }
    disposeFrameNode() { calls.push('node-dispose'); }
    rebuild() { calls.push('rebuild'); }
  }
  const context = vm.createContext({
    FlutterView,
    EmbeddingNodeController: Node,
    PlatformViewRegistryImpl: class {
      getFactory() { return this.factory; }
    },
    HashSet: Set,
    FlutterOverlaySurface: class {
      constructor(id) { this.id = id; }
      getId() { return this.id; }
    },
    NodeRenderType: { RENDER_TYPE_DISPLAY: 0, RENDER_TYPE_TEXTURE: 1 },
    PlatformViewInfo: class {
      constructor(platformView, surfaceId) { Object.assign(this, { platformView, surfaceId }); }
    },
    Direction: { Ltr: 0, Rtl: 1, Auto: 2 },
    Log: { i() {}, w() {}, e() {} },
    matrix4: { identity() { return []; }, init(values) { return Array.from(values); } },
  });
  /** Removes only ArkTS annotations; method bodies are executed unchanged. */
  function load(path, name, boundary) {
    let source = readFileSync(new URL(path, ets), 'utf8');
    if (boundary) source = source.split(boundary)[0];
    source = source.replace(/^import[\s\S]*?;\r?$/gm, '')
      .replace(/^@Observed\r?$/gm, '')
      .replace(/^export default /gm, '').replace(/^export /gm, '');
    vm.runInContext(stripTypeScriptTypes(source, { mode: 'transform' }) + `\nthis.${name} = ${name};`, context);
  }
  load('plugin/platform/NativeViewComposition.ets', 'NativeViewComposition', '/** Displays the real');
  load('plugin/platform/PlatformViewsController.ets', 'PlatformViewsController');
  const controller = new context.PlatformViewsController();
  const view = new FlutterView();
  controller.context = {};
  controller.flutterNapi = {};
  controller.flutterView = view;
  controller.registry.factory = {
    create(_context, id) {
      return {
        getView() { return {}; },
        onFlutterViewAttached() { calls.push(`attach:${id}`); },
        onFlutterViewDetached() { calls.push(`detach:${id}`); },
        onActive() { calls.push(`active:${id}`); },
        onInactive() { calls.push(`inactive:${id}`); },
        dispose() { calls.push(`dispose:${id}`); },
      };
    },
  };
  return {
    controller, view, calls,
    create(id) {
      controller.createForPlatformViewLayer({ viewId: id, viewType: 'web', direction: 0, params: null });
    },
    frame(ids, ready = true) {
      controller.commitCompositionFrame({
        width: 800, height: 600, ready,
        views: ids.map(id => ({ id, width: 400, height: 300,
          matrix: [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 24, 36, 0, 1],
          opacity: 0.75, clip: 'M0 0H800V600H0Z', regions: [] })),
      });
    },
  };
}

test('hybrid creation mounts a display node without registering any texture', () => {
  const f = fixture();
  f.create(7);
  assert.equal(f.view.layers.length, 1);
  assert.equal(f.view.layers[0].nodeController.options[2], 0);
  assert.equal(f.controller.viewIdWithTextureId.size, 0);
  assert.equal(f.controller.viewWrappers.size, 0);
  assert.deepEqual(f.calls, ['attach:7']);
});

test('frames preserve node identity while applying transforms, clips and z order', () => {
  const f = fixture();
  f.create(1); f.create(2);
  const first = f.view.layers[0];
  f.frame([2, 1]);
  assert.deepEqual(f.view.layers.map(layer => layer.id), [2, 1]);
  assert.equal(f.view.layers[1], first);
  assert.equal(first.transform[12], 24);
  assert.equal(first.opacity, 0.75);
  assert.equal(first.width, 400);
  assert.equal(first.clip, 'M0 0H800V600H0Z');
  assert.equal(first.visible, true);
});

test('omitted views stop receiving input and resume without remounting', () => {
  const f = fixture();
  f.create(1); f.frame([1]);
  const layer = f.view.layers[0];
  f.frame([]);
  assert.equal(layer.visible, false);
  f.frame([1]);
  assert.equal(f.view.layers[0], layer);
  assert.equal(layer.visible, true);
  assert.deepEqual(f.calls, ['attach:1', 'active:1', 'inactive:1', 'active:1']);
});

test('unready overlay transactions cannot expose a view above missing Flutter content', () => {
  const f = fixture();
  f.create(1); f.frame([1], false);
  assert.equal(f.view.layers[0].visible, false);
  f.frame([1], true);
  assert.equal(f.view.layers[0].visible, true);
});

test('disposing one native view releases only its node and ignores late frames', () => {
  const f = fixture();
  f.create(1); f.create(2); f.frame([1, 2]);
  f.controller.dispose(1);
  f.frame([1, 2]);
  assert.deepEqual(f.view.layers.map(layer => layer.id), [2]);
  assert.ok(f.calls.includes('detach:1'));
  assert.ok(f.calls.includes('dispose:1'));
  assert.equal(f.calls.filter(call => call === 'node-dispose').length, 1);
});

test('native view input does not enter the texture forwarding queue', () => {
  const f = fixture();
  f.create(1);
  f.controller.onTouch({ viewId: 1, action: 0 });
  f.controller.onTouch({ viewId: 1, action: 2 });
  f.controller.onTouch({ viewId: 1, action: 1 });
  assert.equal(f.controller.viewWrappers.size, 0);
  assert.deepEqual(f.calls, ['attach:1']);
});

test('native nodes survive FlutterView detach and attach without duplicating mounts', () => {
  const f = fixture();
  f.create(1); f.frame([1]);
  const layer = f.view.layers[0];
  f.controller.detachFromView(f.view);
  assert.equal(f.view.layers.length, 0);
  assert.equal(layer.visible, false);
  const next = new f.view.constructor();
  f.controller.attachToView(next);
  f.controller.attachToView(next);
  assert.deepEqual(next.layers, [layer]);
  f.frame([1]);
  assert.equal(layer.visible, true);
  assert.equal(f.calls.filter(call => call === 'attach:1').length, 2);
  assert.equal(f.calls.filter(call => call === 'detach:1').length, 1);
});

test('a late detach from an old FlutterView preserves its replacement', () => {
  const f = fixture();
  f.create(1);
  const next = new f.view.constructor();
  f.controller.attachToView(next);
  f.frame([1]);
  f.controller.detachFromView(f.view);
  assert.equal(f.controller.getFlutterView(), next);
  assert.equal(next.layers.length, 1);
  assert.equal(next.layers[0].visible, true);
});
