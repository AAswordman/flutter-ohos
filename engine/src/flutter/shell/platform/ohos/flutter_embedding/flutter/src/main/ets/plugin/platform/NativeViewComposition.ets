/*
 * Copyright 2013 The Flutter Authors. All rights reserved.
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

import matrix4 from '@ohos.matrix4';
import FlutterNapi from '../../embedding/engine/FlutterNapi';
import { EmbeddingNodeController } from '../../embedding/ohos/EmbeddingNodeController';

/** Native geometry uses vp; the ArkUI matrix4 values use physical pixels. */
export interface NativeViewFrame {
  id: number;
  width: number;
  height: number;
  matrix: number[];
  opacity: number;
  clip: string;
  regions: Rectangle[];
}

/** A complete frame transaction; absent views must stop displaying and receiving input. */
export interface NativeCompositionFrame {
  width: number;
  height: number;
  ready: boolean;
  views: NativeViewFrame[];
}

/** Retains ArkUI node identity across raster frames and reordering. */
@Observed
export class NativeViewComposition {
  readonly id: number;
  readonly nodeController: EmbeddingNodeController;
  readonly napi: FlutterNapi;
  viewportWidth: number = 0;
  viewportHeight: number = 0;
  width: number = 0;
  height: number = 0;
  transform: matrix4.Matrix4Transit = matrix4.identity();
  opacity: number = 1;
  clip: string = '';
  regions: Rectangle[] = [];
  visible: boolean = false;

  /** Associates a native display node and its Flutter overlay with one engine. */
  constructor(id: number, node: EmbeddingNodeController, napi: FlutterNapi) {
    this.id = id;
    this.nodeController = node;
    this.napi = napi;
  }

  /** Applies a complete raster transaction without rebuilding the Web component. */
  update(frame: NativeCompositionFrame, view: NativeViewFrame): void {
    this.viewportWidth = frame.width;
    this.viewportHeight = frame.height;
    this.width = view.width;
    this.height = view.height;
    this.transform = matrix4.init([
      view.matrix[0], view.matrix[1], view.matrix[2], view.matrix[3],
      view.matrix[4], view.matrix[5], view.matrix[6], view.matrix[7],
      view.matrix[8], view.matrix[9], view.matrix[10], view.matrix[11],
      view.matrix[12], view.matrix[13], view.matrix[14], view.matrix[15]
    ]);
    this.opacity = view.opacity;
    this.clip = view.clip;
    this.regions = view.regions;
    this.visible = frame.ready && view.opacity > 0 && view.clip.length > 0;
  }
}

/** Observes composition membership independently from individual layer attributes. */
@Observed
export class NativeViewCompositions extends Array<NativeViewComposition> {}

/** Displays the real ArkUI component followed by Flutter content painted above it. */
@Component
export struct NativeViewLayer {
  @ObjectLink model: NativeViewComposition;

  /** Mounts the component in display mode so ArkUI delivers native input directly. */
  build() {
    Stack({ alignContent: Alignment.TopStart }) {
      Stack({ alignContent: Alignment.TopStart }) {
        NodeContainer(this.model.nodeController)
          .width(this.model.width)
          .height(this.model.height)
          .scale({ x: 1, y: 1, centerX: 0, centerY: 0 })
          .transform(this.model.transform)
          .opacity(this.model.opacity)
      }
      .width(this.model.viewportWidth)
      .height(this.model.viewportHeight)
      .clip(new Path({
        width: this.model.viewportWidth,
        height: this.model.viewportHeight,
        commands: this.model.clip
      }))
      .visibility(this.model.visible ? Visibility.Visible : Visibility.Hidden)
      .hitTestBehavior(HitTestMode.None)

      XComponent({
        id: 'flutter-overlay:' + this.model.napi.nativeShellHolderId + ':' + this.model.id,
        type: XComponentType.SURFACE,
        libraryname: 'flutter'
      })
        .width(this.model.viewportWidth)
        .height(this.model.viewportHeight)
        .backgroundColor(Color.Transparent)
        .opacity(this.model.visible ? 1 : 0)
        .responseRegion(this.model.visible && this.model.regions.length > 0 ? this.model.regions :
          [{ x: 0, y: 0, width: 0, height: 0 }])
        .onLoad(() => {
          this.model.napi.xComponentAttachFlutterEngine(
            'flutter-overlay:' + this.model.napi.nativeShellHolderId + ':' + this.model.id);
        })
        .onDestroy(() => {
          this.model.napi.xComponentDetachFlutterEngine(
            'flutter-overlay:' + this.model.napi.nativeShellHolderId + ':' + this.model.id);
        })
    }
    .width(this.model.viewportWidth)
    .height(this.model.viewportHeight)
    .hitTestBehavior(HitTestMode.None)
  }
}
