// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

package io.flutter.plugin.platform;

import static io.flutter.Build.API_LEVELS;

import android.app.Activity;
import android.content.Context;
import android.graphics.PixelFormat;
import android.os.Build;
import android.os.Handler;
import android.os.Looper;
import android.util.SparseArray;
import android.view.AttachedSurfaceControl;
import android.view.Choreographer;
import android.view.Display;
import android.view.MotionEvent;
import android.view.MotionEvent.PointerCoords;
import android.view.MotionEvent.PointerProperties;
import android.view.Surface;
import android.view.SurfaceControl;
import android.view.View;
import android.view.ViewConfiguration;
import android.view.ViewGroup;
import android.view.Window;
import android.view.WindowManager;
import android.widget.FrameLayout;
import androidx.annotation.NonNull;
import androidx.annotation.Nullable;
import androidx.annotation.RequiresApi;
import androidx.annotation.UiThread;
import androidx.annotation.VisibleForTesting;
import io.flutter.Log;
import io.flutter.embedding.android.AndroidTouchProcessor;
import io.flutter.embedding.android.FlutterView;
import io.flutter.embedding.android.MotionEventTracker;
import io.flutter.embedding.engine.FlutterJNI;
import io.flutter.embedding.engine.FlutterOverlaySurface;
import io.flutter.embedding.engine.dart.DartExecutor;
import io.flutter.embedding.engine.mutatorsstack.*;
import io.flutter.embedding.engine.renderer.FlutterRenderer;
import io.flutter.embedding.engine.systemchannels.PlatformViewCreationRequest;
import io.flutter.embedding.engine.systemchannels.PlatformViewTouch;
import io.flutter.embedding.engine.systemchannels.PlatformViewsChannel;
import io.flutter.embedding.engine.systemchannels.PlatformViewsChannel2;
import io.flutter.plugin.editing.TextInputPlugin;
import io.flutter.util.ViewUtils;
import io.flutter.view.AccessibilityBridge;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.List;
import java.util.Optional;
import java.util.concurrent.ConcurrentLinkedQueue;
import java.util.concurrent.atomic.AtomicReference;

/**
 * Manages platform views.
 *
 * <p>Each {@link io.flutter.embedding.engine.FlutterEngine} has a single platform views controller.
 * A platform views controller can be attached to at most one Flutter view.
 * [PlatformViewsController2] is intentionally a different class from [PlatformViewsController] in
 * order to separate out the complexity of the first 3 platform view implementations (Virtual
 * Display, Texture Layer, and Hybrid Composition). From the 4th platform view implementation,
 * Hybrid Composition++.
 */
public class PlatformViewsController2 implements PlatformViewsAccessibilityDelegate {
  private static final String TAG = "PlatformViewsController2";

  private PlatformViewRegistryImpl registry;
  private AndroidTouchProcessor androidTouchProcessor;
  private Context context;
  private FlutterView flutterView;
  private FlutterJNI flutterJNI = null;

  @Nullable private TextInputPlugin textInputPlugin;

  private PlatformViewsChannel2 platformViewsChannel;
  @Nullable private PlatformViewsChannel focusChannel;
  private final AccessibilityEventsDelegate accessibilityEventsDelegate;

  private final SparseArray<PlatformView> platformViews;
  private final SparseArray<FlutterMutatorView> platformViewParent;
  private final MotionEventTracker motionEventTracker;

  // Raster seals one transaction batch per frame in swapTransactions(). On the
  // platform thread, keep the view mutations with that batch until ViewRoot
  // has drawn the preceding frame (flutter/flutter#194591).
  private interface FrameOperation extends Runnable {
    /** Only distinct live direct frames may overlap a pending commit. */
    default boolean canPipeline() {
      return false;
    }

    default void detach() {}
  }

  private final ArrayDeque<FrameOperation> deferredOperations = new ArrayDeque<>();
  private final Handler mainHandler = new Handler(Looper.getMainLooper());
  // The platform thread owns both routes. A Java transaction alone does not
  // imply that the main window has an active SurfaceControl swapchain.
  private float layerFrameRate;
  private boolean hasLayer;
  private int requestedMode;
  private int highMode;
  private float highRate;
  private float normalRate;
  private float previousX;
  private float previousY;
  private long previousTime;
  private final Runnable endBoost = this::clearFrameRate;

  /** Avoid per-frame JNI calls and release the layer even when rendering stops. */
  private void setLayerRate(float rate) {
    if (rate != layerFrameRate && flutterJNI != null) {
      flutterJNI.setLayerFrameRate(rate);
      layerFrameRate = rate;
    }
  }

  /** Transfer an in-progress gesture when the first native buffer reaches the platform. */
  @RequiresApi(API_LEVELS.API_34)
  private void onLayerFrame() {
    if (!hasLayer && flutterView != null && flutterJNI != null
        && flutterJNI.isAttached() && isHcppEnabled()) {
      hasLayer = true;
      if (highMode != 0) {
        setWindowMode(0);
        setLayerRate(highRate);
      }
    }
  }

  /** Resolve rates once per gesture, using only modes with matching physical dimensions. */
  @RequiresApi(API_LEVELS.API_23)
  private void prepareRates(Display display) {
    Display.Mode current = display.getMode();
    Display.Mode fastest = current;
    for (Display.Mode mode : display.getSupportedModes()) {
      if (mode.getPhysicalWidth() == current.getPhysicalWidth()
          && mode.getPhysicalHeight() == current.getPhysicalHeight()
          && mode.getRefreshRate() > fastest.getRefreshRate()) {
        fastest = mode;
      }
    }
    highMode = fastest.getModeId();
    highRate = fastest.getRefreshRate();
    normalRate = highRate;
    if (Build.VERSION.SDK_INT >= API_LEVELS.API_36 && display.hasArrSupport()) {
      highRate = Math.min(highRate, display.getSuggestedFrameRate(Display.FRAME_RATE_CATEGORY_HIGH));
      normalRate = Math.min(highRate, display.getSuggestedFrameRate(Display.FRAME_RATE_CATEGORY_NORMAL));
    }
  }

  /** Boost direct interaction and allow the normal ARR category for slow drags. */
  @UiThread
  public void onFrameRateInput(MotionEvent event) {
    if (Build.VERSION.SDK_INT < API_LEVELS.API_23 || flutterView == null
        || !flutterView.hasWindowFocus() || flutterView.getDisplay() == null) {
      return;
    }
    int action = event.getActionMasked();
    if (action == MotionEvent.ACTION_CANCEL) {
      clearFrameRate();
      return;
    }
    if (action == MotionEvent.ACTION_DOWN || highMode == 0) {
      prepareRates(flutterView.getDisplay());
      previousTime = 0;
    }
    long elapsed = event.getEventTime() - previousTime;
    boolean slow = false;
    if (normalRate < highRate && action == MotionEvent.ACTION_MOVE && previousTime != 0
        && elapsed > 0 && event.getPointerCount() == 1) {
      double distance = Math.hypot(event.getX() - previousX, event.getY() - previousY);
      int minFling = ViewConfiguration.get(flutterView.getContext()).getScaledMinimumFlingVelocity();
      slow = distance * 1000 < (double) minFling * elapsed;
    }
    previousTime = event.getEventTime();
    previousX = event.getX();
    previousY = event.getY();
    if (hasLayer) {
      setWindowMode(0);
      setLayerRate(slow ? normalRate : highRate);
    } else {
      setWindowMode(highMode);
    }
    mainHandler.removeCallbacks(endBoost);
    mainHandler.postDelayed(endBoost, ViewConfiguration.getDoubleTapTimeout());
  }

  /** Only change a window preference that this controller owns. */
  @RequiresApi(API_LEVELS.API_23)
  private void setWindowMode(int id) {
    if ((id == 0 && requestedMode == 0) || flutterView == null) {
      return;
    }
    Activity activity = ViewUtils.getActivity(flutterView.getContext());
    if (activity == null) {
      return;
    }
    Window window = activity.getWindow();
    WindowManager.LayoutParams params = window.getAttributes();
    if (params.preferredDisplayModeId == id) {
      if (id == 0) {
        requestedMode = 0;
      }
      return;
    }
    if (params.preferredDisplayModeId == requestedMode || params.preferredDisplayModeId == 0) {
      params.preferredDisplayModeId = id;
      window.setAttributes(params);
      requestedMode = id;
    } else {
      requestedMode = 0;
    }
  }

  /** Withdraw our vote when interaction ends or the owning view loses focus. */
  @UiThread
  public void clearFrameRate() {
    mainHandler.removeCallbacks(endBoost);
    setLayerRate(0);
    highMode = 0;
    if (Build.VERSION.SDK_INT >= API_LEVELS.API_23) {
      setWindowMode(0);
    }
  }

  // Commit callbacks and the queue run on the platform thread. A deadline is
  // admission information only, never evidence that an earlier frame committed.
  private int pendingCommits;
  private long lastPresentationNanos;
  private int surfaceGeneration;
  private boolean stagedForDraw;
  private boolean traversalStarted;
  private final Runnable afterTraversal = this::finishTraversal;
  private final Choreographer.FrameCallback traversalCallback =
      time -> {
        traversalStarted = true;
        mainHandler.postAtFrontOfQueue(afterTraversal);
      };

  @RequiresApi(API_LEVELS.API_34)
  private void deferTransaction(@Nullable SurfaceControl.Transaction tx, Runnable commit) {
    deferredOperations.addLast(
        new FrameOperation() {
          @Override
          public void run() {
            commit.run();
          }

          @Override
          public void detach() {
            // Complete native buffer ownership even when the view is gone.
            if (tx != null) {
              tx.apply();
              tx.close();
            }
          }
        });
  }

  private boolean shouldDefer() {
    // A native looper task can run after doFrame but before the posted message.
    if (traversalStarted) {
      finishTraversal();
    }
    return stagedForDraw || pendingCommits != 0;
  }

  private void finishTraversal() {
    mainHandler.removeCallbacks(afterTraversal);
    stagedForDraw = false;
    traversalStarted = false;
    drainOperations();
  }

  /** Preserve the order of view mutations and their corresponding buffers. */
  private void drainOperations() {
    while (!stagedForDraw && !deferredOperations.isEmpty()) {
      if (pendingCommits != 0 && !deferredOperations.getFirst().canPipeline()) {
        return;
      }
      deferredOperations.removeFirst().run();
    }
  }

  private void cancelTraversal() {
    ++surfaceGeneration;
    pendingCommits = 0;
    lastPresentationNanos = 0;
    if (stagedForDraw || !deferredOperations.isEmpty()) {
      Choreographer.getInstance().removeFrameCallback(traversalCallback);
      mainHandler.removeCallbacks(afterTraversal);
      stagedForDraw = false;
      traversalStarted = false;
      while (!deferredOperations.isEmpty()) {
        deferredOperations.removeFirst().detach();
      }
    }
  }

  private final ArrayList<SurfaceControl.Transaction> pendingTransactions = new ArrayList<>();
  // Keep a slot for every frame. An empty frame must not consume a later frame's
  // buffer, but only onEndFrame may need a transaction for overlay-only changes.
  private final ConcurrentLinkedQueue<Optional<SurfaceControl.Transaction>> frames =
      new ConcurrentLinkedQueue<>();
  // Only directly applied transactions return from the platform to the raster thread.
  private final AtomicReference<SurfaceControl.Transaction> spareTransaction =
      new AtomicReference<>();
  @Nullable private volatile FlutterOverlaySurface overlaySurface;
  @Nullable private SurfaceControl overlaySurfaceControl;
  private boolean overlayVisible;
  private boolean overlayAttached;
  private final int[] overlayLocation = new int[2];

  public PlatformViewsController2() {
    accessibilityEventsDelegate = new AccessibilityEventsDelegate();
    platformViews = new SparseArray<>();
    platformViewParent = new SparseArray<>();
    motionEventTracker = MotionEventTracker.getInstance();
  }

  public void setRegistry(@NonNull PlatformViewRegistry registry) {
    this.registry = (PlatformViewRegistryImpl) registry;
  }

  /** Whether the SurfaceControl swapchain mode is enabled. */
  public void setFlutterJNI(FlutterJNI flutterJNI) {
    this.flutterJNI = flutterJNI;
  }

  @Override
  public boolean usesVirtualDisplay(int id) {
    return false;
  }

  public PlatformView createFlutterPlatformView(@NonNull PlatformViewCreationRequest request) {
    final PlatformViewFactory viewFactory = registry.getFactory(request.viewType);
    if (viewFactory == null) {
      throw new IllegalStateException(
          "Trying to create a platform view of unregistered type: " + request.viewType);
    }

    Object createParams = null;
    if (request.params != null) {
      createParams = viewFactory.getCreateArgsCodec().decodeMessage(request.params);
    }
    final PlatformView platformView = viewFactory.create(context, request.viewId, createParams);

    // Configure the view to match the requested layout direction.
    final View embeddedView = platformView.getView();
    if (embeddedView == null) {
      throw new IllegalStateException(
          "PlatformView#getView() returned null, but an Android view reference was expected.");
    }
    embeddedView.setLayoutDirection(request.direction);
    platformViews.put(request.viewId, platformView);
    if (Build.VERSION.SDK_INT >= API_LEVELS.API_34) {
      prepareOverlaySurface();
    }
    maybeInvokeOnFlutterViewAttached(platformView);
    return platformView;
  }

  /**
   * Translates an original touch event to have the same locations as the ones that Flutter
   * calculates (because original + flutter's - original = flutter's).
   *
   * @param originalEvent The saved original input event.
   * @param pointerCoords The coordinates that Flutter thinks the touch is happening at.
   */
  private static void translateMotionEvent(
      MotionEvent originalEvent, PointerCoords[] pointerCoords) {
    if (pointerCoords.length < 1) {
      return;
    }

    float xOffset = pointerCoords[0].x - originalEvent.getX();
    float yOffset = pointerCoords[0].y - originalEvent.getY();

    originalEvent.offsetLocation(xOffset, yOffset);
  }

  @VisibleForTesting
  public MotionEvent toMotionEvent(float density, PlatformViewTouch touch) {
    MotionEventTracker.MotionEventId motionEventId =
        MotionEventTracker.MotionEventId.from(touch.motionEventId);
    MotionEvent trackedEvent = motionEventTracker.pop(motionEventId);

    // Pointer coordinates in the tracked events are global to FlutterView
    // The framework converts them to be local to a widget, given that
    // motion events operate on local coords, we need to replace these in the tracked
    // event with their local counterparts.
    // Compute this early so it can be used as input to translateNonVirtualDisplayMotionEvent.
    PointerCoords[] pointerCoords =
        parsePointerCoordsList(touch.rawPointerCoords, density)
            .toArray(new PointerCoords[touch.pointerCount]);

    if (trackedEvent != null) {
      // We have the original event, deliver it after offsetting as it will pass the verifiable
      // input check.
      translateMotionEvent(trackedEvent, pointerCoords);
      return trackedEvent;
    }
    // We don't have a reference to the original MotionEvent.
    // In this case we manually recreate a MotionEvent to be delivered. This MotionEvent
    // will fail the verifiable input check.
    PointerProperties[] pointerProperties =
        parsePointerPropertiesList(touch.rawPointerPropertiesList)
            .toArray(new PointerProperties[touch.pointerCount]);

    return MotionEvent.obtain(
        touch.downTime.longValue(),
        touch.eventTime.longValue(),
        touch.action,
        touch.pointerCount,
        pointerProperties,
        pointerCoords,
        touch.metaState,
        touch.buttonState,
        touch.xPrecision,
        touch.yPrecision,
        touch.deviceId,
        touch.edgeFlags,
        touch.source,
        touch.flags);
  }

  /**
   * Attaches this platform views controller to its input and output channels.
   *
   * @param context The base context that will be passed to embedded views created by this
   *     controller. This should be the context of the Activity hosting the Flutter application.
   * @param dartExecutor The dart execution context, which is used to set up a system channel.
   */
  public void attach(@Nullable Context context, @NonNull DartExecutor dartExecutor) {
    if (this.context != null) {
      throw new AssertionError(
          "A PlatformViewsController can only be attached to a single output target.\n"
              + "attach was called while the PlatformViewsController was already attached.");
    }
    this.context = context;
    // TODO(gmackall): We should remove this channel once hcpp has been enabled on existing
    //  platform view widgets.
    platformViewsChannel = new PlatformViewsChannel2(dartExecutor);
    platformViewsChannel.setPlatformViewsHandler(channelHandler);
  }

  void setFocusChannel(@NonNull PlatformViewsChannel channel) {
    focusChannel = channel;
  }

  /**
   * Detaches this platform views controller.
   *
   * <p>This is typically called when a Flutter applications moves to run in the background, or is
   * destroyed. After calling this the platform views controller will no longer listen to it's
   * previous messenger, and will not maintain references to the texture registry, context, and
   * messenger passed to the previous attach call.
   */
  @UiThread
  public void detach() {
    if (platformViewsChannel != null) {
      platformViewsChannel.setPlatformViewsHandler(null);
    }
    destroyOverlaySurface();
    platformViewsChannel = null;
    focusChannel = null;
    context = null;
  }

  /**
   * Attaches the controller to a {@link FlutterView}.
   *
   * <p>When {@link io.flutter.embedding.android.FlutterFragment} is used, this method is called
   * after the device rotates since the FlutterView is recreated after a rotation.
   */
  public void attachToView(@NonNull FlutterView newFlutterView) {
    flutterView = newFlutterView;
    if (platformViews.size() > 0 && Build.VERSION.SDK_INT >= API_LEVELS.API_34) {
      prepareOverlaySurface();
    }
    // Add wrapper for platform views that are composed at the view hierarchy level.
    for (int index = 0; index < platformViewParent.size(); index++) {
      final FlutterMutatorView view = platformViewParent.valueAt(index);
      flutterView.addView(view);
    }
    // Notify platform views that they are now attached to a FlutterView.
    for (int index = 0; index < platformViews.size(); index++) {
      final PlatformView view = platformViews.valueAt(index);
      view.onFlutterViewAttached(flutterView);
    }
  }

  /**
   * Detaches the controller from {@link FlutterView}.
   *
   * <p>When {@link io.flutter.embedding.android.FlutterFragment} is used, this method is called
   * when the device rotates since the FlutterView is detached from the fragment. The next time the
   * fragment needs to be displayed, a new Flutter view is created, so attachToView is called again.
   */
  public void detachFromView() {
    clearFrameRate();
    hasLayer = false;
    cancelTraversal();
    // Remove wrapper for platform views that are composed at the view hierarchy level.
    for (int index = 0; index < platformViewParent.size(); index++) {
      final FlutterMutatorView view = platformViewParent.valueAt(index);
      flutterView.removeView(view);
    }

    destroyOverlaySurface();
    flutterView = null;

    // Notify that the platform view have been detached from FlutterView.
    for (int index = 0; index < platformViews.size(); index++) {
      final PlatformView view = platformViews.valueAt(index);
      view.onFlutterViewDetached();
    }
  }

  private void maybeInvokeOnFlutterViewAttached(PlatformView view) {
    if (flutterView == null) {
      Log.i(TAG, "null flutterView");
      // There is currently no FlutterView that we are attached to.
      return;
    }
    view.onFlutterViewAttached(flutterView);
  }

  @Override
  public void attachAccessibilityBridge(@NonNull AccessibilityBridge accessibilityBridge) {
    accessibilityEventsDelegate.setAccessibilityBridge(accessibilityBridge);
  }

  @Override
  public void detachAccessibilityBridge() {
    accessibilityEventsDelegate.setAccessibilityBridge(null);
  }

  /**
   * Attaches this controller to a text input plugin.
   *
   * <p>While a text input plugin is available, the platform views controller interacts with it to
   * facilitate delegation of text input connections to platform views.
   *
   * <p>A platform views controller should be attached to a text input plugin whenever it is
   * possible for the Flutter framework to receive text input.
   */
  public void attachTextInputPlugin(@NonNull TextInputPlugin textInputPlugin) {
    this.textInputPlugin = textInputPlugin;
  }

  /** Detaches this controller from the currently attached text input plugin. */
  public void detachTextInputPlugin() {
    textInputPlugin = null;
  }

  public PlatformViewRegistry getRegistry() {
    return registry;
  }

  /**
   * Invoked when the {@link io.flutter.embedding.engine.FlutterEngine} that owns this {@link
   * PlatformViewsController} detaches from JNI.
   */
  public void onDetachedFromJNI() {
    clearFrameRate();
    hasLayer = false;
    cancelTraversal();
    if (Build.VERSION.SDK_INT >= API_LEVELS.API_34) {
      final SurfaceControl.Transaction spare = spareTransaction.getAndSet(null);
      if (spare != null) {
        spare.close();
      }
    }
    diposeAllViews();
  }

  public void onPreEngineRestart() {
    cancelTraversal();
    diposeAllViews();
  }

  @Override
  @Nullable
  public View getPlatformViewById(int viewId) {
    final PlatformView platformView = platformViews.get(viewId);
    if (platformView == null) {
      return null;
    }
    return platformView.getView();
  }

  private void lockInputConnection(@NonNull VirtualDisplayController controller) {
    if (textInputPlugin == null) {
      return;
    }
    textInputPlugin.lockPlatformViewInputConnection();
    controller.onInputConnectionLocked();
  }

  private void unlockInputConnection(@NonNull VirtualDisplayController controller) {
    if (textInputPlugin == null) {
      return;
    }
    textInputPlugin.unlockPlatformViewInputConnection();
    controller.onInputConnectionUnlocked();
  }

  private static boolean validateDirection(int direction) {
    return direction == View.LAYOUT_DIRECTION_LTR || direction == View.LAYOUT_DIRECTION_RTL;
  }

  @SuppressWarnings("unchecked")
  private static List<PointerProperties> parsePointerPropertiesList(Object rawPropertiesList) {
    List<Object> rawProperties = (List<Object>) rawPropertiesList;
    List<PointerProperties> pointerProperties = new ArrayList<>();
    for (Object o : rawProperties) {
      pointerProperties.add(parsePointerProperties(o));
    }
    return pointerProperties;
  }

  @SuppressWarnings("unchecked")
  private static PointerProperties parsePointerProperties(Object rawProperties) {
    List<Object> propertiesList = (List<Object>) rawProperties;
    PointerProperties properties = new MotionEvent.PointerProperties();
    properties.id = (int) propertiesList.get(0);
    properties.toolType = (int) propertiesList.get(1);
    return properties;
  }

  @SuppressWarnings("unchecked")
  private static List<PointerCoords> parsePointerCoordsList(Object rawCoordsList, float density) {
    List<Object> rawCoords = (List<Object>) rawCoordsList;
    List<PointerCoords> pointerCoords = new ArrayList<>();
    for (Object o : rawCoords) {
      pointerCoords.add(parsePointerCoords(o, density));
    }
    return pointerCoords;
  }

  @SuppressWarnings("unchecked")
  private static PointerCoords parsePointerCoords(Object rawCoords, float density) {
    List<Object> coordsList = (List<Object>) rawCoords;
    PointerCoords coords = new MotionEvent.PointerCoords();
    coords.orientation = (float) (double) coordsList.get(0);
    coords.pressure = (float) (double) coordsList.get(1);
    coords.size = (float) (double) coordsList.get(2);
    coords.toolMajor = (float) ((double) coordsList.get(3) * density);
    coords.toolMinor = (float) ((double) coordsList.get(4) * density);
    coords.touchMajor = (float) ((double) coordsList.get(5) * density);
    coords.touchMinor = (float) ((double) coordsList.get(6) * density);
    coords.x = (float) ((double) coordsList.get(7) * density);
    coords.y = (float) ((double) coordsList.get(8) * density);
    return coords;
  }

  private float getDisplayDensity() {
    return context.getResources().getDisplayMetrics().density;
  }

  private int toPhysicalPixels(double logicalPixels) {
    return (int) Math.round(logicalPixels * getDisplayDensity());
  }

  private int toLogicalPixels(double physicalPixels, float displayDensity) {
    return (int) Math.round(physicalPixels / displayDensity);
  }

  private int toLogicalPixels(double physicalPixels) {
    return toLogicalPixels(physicalPixels, getDisplayDensity());
  }

  private void diposeAllViews() {
    while (platformViews.size() > 0) {
      final int viewId = platformViews.keyAt(0);
      // Dispose deletes the entry from platformViews and clears associated resources.
      channelHandler.dispose(viewId);
    }
  }

  /**
   * Disposes a single
   *
   * @param viewId the PlatformView ID.
   */
  @VisibleForTesting
  public void disposePlatformView(int viewId) {
    channelHandler.dispose(viewId);
  }

  /**
   * Initializes a platform view and adds it to the view hierarchy.
   *
   * @param viewId The view ID. This member is not intended for public use, and is only visible for
   *     testing.
   */
  @VisibleForTesting
  boolean initializePlatformViewIfNeeded(int viewId) {
    final PlatformView platformView = platformViews.get(viewId);
    if (platformView == null) {
      return false;
    }
    if (platformViewParent.get(viewId) != null) {
      return true;
    }
    final View embeddedView = platformView.getView();
    if (embeddedView == null) {
      throw new IllegalStateException(
          "PlatformView#getView() returned null, but an Android view reference was expected.");
    }
    if (embeddedView.getParent() != null) {
      throw new IllegalStateException(
          "The Android view returned from PlatformView#getView() was already added to a parent"
              + " view.");
    }
    final FlutterMutatorView parentView =
        new FlutterMutatorView(
            context, context.getResources().getDisplayMetrics().density, androidTouchProcessor);

    parentView.setOnDescendantFocusChangeListener(
        (view, hasFocus) -> {
          if (hasFocus && focusChannel != null) {
            focusChannel.invokeViewFocused(viewId);
          } else if (hasFocus && platformViewsChannel != null) {
            platformViewsChannel.invokeViewFocused(viewId);
          } else if (textInputPlugin != null) {
            textInputPlugin.clearPlatformViewClient(viewId);
          }
        });

    platformViewParent.put(viewId, parentView);

    // Accessibility in the embedded view is initially disabled because if a Flutter app disabled
    // accessibility in the first frame, the embedding won't receive an update to disable
    // accessibility since the embedding never received an update to enable it.
    // The AccessibilityBridge keeps track of the accessibility nodes, and handles the deltas when
    // the framework sends a new a11y tree to the embedding.
    // To prevent races, the framework populate the SemanticsNode after the platform view has been
    // created.
    embeddedView.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO_HIDE_DESCENDANTS);

    parentView.addView(embeddedView);
    flutterView.addView(parentView);
    return true;
  }

  public void attachToFlutterRenderer(@NonNull FlutterRenderer flutterRenderer) {
    androidTouchProcessor = new AndroidTouchProcessor(flutterRenderer, /*trackMotionEvents=*/ true);
  }

  /**
   * Called when a platform view id displayed in the current frame.
   *
   * @param viewId The ID of the platform view.
   * @param x The left position relative to {@code FlutterView}.
   * @param y The top position relative to {@code FlutterView}.
   * @param width The width of the platform view.
   * @param height The height of the platform view.
   * @param viewWidth The original width of the platform view before applying the mutator stack.
   * @param viewHeight The original height of the platform view before applying the mutator stack.
   * @param mutatorsStack The mutator stack. This member is not intended for public use, and is only
   *     visible for testing.
   */
  public void onDisplayPlatformView(
      int viewId,
      int x,
      int y,
      int width,
      int height,
      int viewWidth,
      int viewHeight,
      @NonNull FlutterMutatorsStack mutatorsStack) {
    if (shouldDefer()) {
      deferredOperations.addLast(
          () ->
              onDisplayPlatformView(
                  viewId, x, y, width, height, viewWidth, viewHeight, mutatorsStack));
      return;
    }
    if (flutterView == null || !initializePlatformViewIfNeeded(viewId)) {
      return;
    }

    final FlutterMutatorView parentView = platformViewParent.get(viewId);
    parentView.readyToDisplay(mutatorsStack, x, y, width, height);
    parentView.setVisibility(View.VISIBLE);
    if (flutterView.getChildAt(flutterView.getChildCount() - 1) != parentView) {
      parentView.bringToFront();
    }

    final View view = platformViews.get(viewId).getView();
    if (view != null) {
      final ViewGroup.LayoutParams layoutParams = view.getLayoutParams();
      if (layoutParams == null
          || layoutParams.width != viewWidth
          || layoutParams.height != viewHeight) {
        view.setLayoutParams(new FrameLayout.LayoutParams(viewWidth, viewHeight));
      }
    }
  }

  public void hidePlatformView(int viewId) {
    if (shouldDefer()) {
      deferredOperations.addLast(() -> hidePlatformView(viewId));
      return;
    }
    final FlutterMutatorView parentView = platformViewParent.get(viewId);
    if (parentView != null) {
      parentView.setVisibility(View.GONE);
    }
  }

  @RequiresApi(API_LEVELS.API_34)
  public void onEndFrame() {
    final Optional<SurfaceControl.Transaction> frame = frames.poll();
    if (shouldDefer()) {
      deferTransaction(frame == null ? null : frame.orElse(null), () -> commitFrame(frame));
      return;
    }
    commitFrame(frame);
  }

  @RequiresApi(API_LEVELS.API_34)
  private void commitFrame(@Nullable Optional<SurfaceControl.Transaction> frame) {
    if (frame == null || (!frame.isPresent() && overlaySurfaceControl == null)) {
      return;
    }
    if (frame.isPresent()) {
      onLayerFrame();
    }
    final SurfaceControl.Transaction transaction = frame.orElseGet(SurfaceControl.Transaction::new);
    final AttachedSurfaceControl root =
        flutterView == null ? null : flutterView.getRootSurfaceControl();
    if (root != null) {
      if (overlaySurfaceControl != null) {
        if (overlayVisible && !overlayAttached) {
          final SurfaceControl.Transaction reparent =
              root.buildReparentTransaction(overlaySurfaceControl);
          if (reparent != null) {
            transaction.merge(reparent).setLayer(overlaySurfaceControl, 1000);
            reparent.close();
            overlayAttached = true;
          }
        }
        if (overlayVisible) {
          flutterView.getLocationInWindow(overlayLocation);
          transaction.setPosition(overlaySurfaceControl, overlayLocation[0], overlayLocation[1]);
        }
        transaction.setVisibility(overlaySurfaceControl, overlayVisible);
      }
      if (root.applyTransactionOnDraw(transaction)) {
        flutterView.invalidate();
        if (flutterView.isAttachedToWindow()) {
          stagedForDraw = true;
          Choreographer.getInstance().postFrameCallback(traversalCallback);
        }
        return;
      }
    }
    transaction.apply();
    transaction.close();
  }

  // NOT called from UI thread.
  @RequiresApi(API_LEVELS.API_34)
  public void swapTransactions() {
    if (pendingTransactions.isEmpty()) {
      frames.add(Optional.empty());
      return;
    }
    final SurfaceControl.Transaction frame = pendingTransactions.get(0);
    for (int index = 1; index < pendingTransactions.size(); index++) {
      final SurfaceControl.Transaction other = pendingTransactions.get(index);
      frame.merge(other);
      other.close();
    }
    pendingTransactions.clear();
    frames.add(Optional.of(frame));
  }

  // NOT called from UI thread.
  @RequiresApi(API_LEVELS.API_34)
  public SurfaceControl.Transaction createTransaction() {
    SurfaceControl.Transaction tx = spareTransaction.getAndSet(null);
    if (tx == null) {
      tx = new SurfaceControl.Transaction();
    }
    pendingTransactions.add(tx);
    return tx;
  }

  /** Attach the target captured by the native callback to its sealed frame. */
  @RequiresApi(API_LEVELS.API_34)
  public void applyTransactions(long vsyncId, long deadlineNanos, long presentationNanos) {
    final Optional<SurfaceControl.Transaction> frame = frames.poll();
    if (frame == null || !frame.isPresent()) {
      return;
    }
    onLayerFrame();
    submitDirect(frame.get(), vsyncId, deadlineNanos, presentationNanos);
  }

  /** Maintain FIFO order across direct submissions and ViewRoot operations. */
  @VisibleForTesting
  @RequiresApi(API_LEVELS.API_34)
  void submitDirect(SurfaceControl.Transaction transaction, long vsyncId,
      long deadlineNanos, long presentationNanos) {
    if (shouldDefer() && (stagedForDraw || !deferredOperations.isEmpty()
        || !canPipelineDirect(vsyncId, deadlineNanos, presentationNanos))) {
      deferredOperations.addLast(new FrameOperation() {
        @Override
        public boolean canPipeline() {
          return canPipelineDirect(vsyncId, deadlineNanos, presentationNanos);
        }

        @Override
        public void run() {
          applyDirectly(transaction, vsyncId, deadlineNanos, presentationNanos);
        }

        @Override
        public void detach() {
          transaction.apply();
          transaction.close();
        }
      });
      return;
    }
    applyDirectly(transaction, vsyncId, deadlineNanos, presentationNanos);
  }

  /** Keep at most the current and next display target in flight. */
  private boolean canPipelineDirect(long vsyncId, long deadlineNanos, long presentationNanos) {
    return pendingCommits == 1 && lastPresentationNanos > 0
        && presentationNanos > lastPresentationNanos && vsyncId >= 0
        && deadlineNanos > System.nanoTime();
  }

  /** Release capacity only after SurfaceFlinger has committed this surface's transaction. */
  @RequiresApi(API_LEVELS.API_34)
  private void applyDirectly(SurfaceControl.Transaction transaction, long vsyncId,
      long deadlineNanos, long presentationNanos) {
    if (flutterView != null && flutterView.isAttachedToWindow()) {
      final boolean timed = flutterJNI != null && vsyncId >= 0
          && deadlineNanos > System.nanoTime() && presentationNanos > lastPresentationNanos;
      if (timed) {
        flutterJNI.setFrameTimeline(transaction, vsyncId);
      }
      lastPresentationNanos = timed ? presentationNanos : 0;
      final int generation = surfaceGeneration;
      pendingCommits++;
      transaction.addTransactionCommittedListener(mainHandler::post, () -> {
        if (generation == surfaceGeneration) {
          pendingCommits--;
          drainOperations();
        }
      });
    }
    // apply() clears the transaction. The submitted buffer still belongs to
    // SurfaceFlinger until its release fence signals. Never recycle a transaction
    // handed to applyTransactionOnDraw, which transfers ownership to ViewRoot.
    transaction.apply();
    if (!spareTransaction.compareAndSet(null, transaction)) {
      transaction.close();
    }
  }

  /**
   * A retained FlutterView can acquire a new window surface after being backgrounded.
   * The overlay survives, but its parent belongs to the previous surface. Reparent it
   * in the first visible frame's transaction, once the new root is available.
   */
  @UiThread
  public void onSurfaceCreated() {
    onSurfaceDestroyed();
  }

  /** Discard the previous output route before replacing the native window. */
  @UiThread
  public void onSurfaceDestroyed() {
    cancelTraversal();
    clearFrameRate();
    hasLayer = false;
    overlayAttached = false;
  }

  @RequiresApi(API_LEVELS.API_34)
  private void prepareOverlaySurface() {
    if (overlaySurface != null || flutterView == null) {
      return;
    }
    overlaySurfaceControl =
        new SurfaceControl.Builder()
            .setName("Flutter Overlay Surface")
            .setBufferSize(
                Math.max(1, flutterView.getWidth()), Math.max(1, flutterView.getHeight()))
            .setFormat(PixelFormat.RGBA_8888)
            .setOpaque(false)
            .setHidden(true)
            .build();
    overlaySurface = new FlutterOverlaySurface(0, new Surface(overlaySurfaceControl));
  }

  @Nullable
  public FlutterOverlaySurface createOverlaySurface() {
    return overlaySurface;
  }

  public void destroyOverlaySurface() {
    if (overlaySurfaceControl != null && Build.VERSION.SDK_INT >= API_LEVELS.API_34) {
      final FlutterOverlaySurface surface = overlaySurface;
      overlaySurface = null;
      if (surface != null) {
        surface.getSurface().release();
      }
      try (SurfaceControl.Transaction transaction = new SurfaceControl.Transaction()) {
        transaction.reparent(overlaySurfaceControl, null).apply();
      }
      overlaySurfaceControl.release();
      overlaySurfaceControl = null;
      overlayAttached = false;
      overlayVisible = false;
    }
  }

  @RequiresApi(API_LEVELS.API_34)
  public void showOverlaySurface() {
    if (shouldDefer()) {
      deferredOperations.addLast(() -> showOverlaySurface());
      return;
    }
    overlayVisible = true;
  }

  @RequiresApi(API_LEVELS.API_34)
  public void hideOverlaySurface() {
    if (shouldDefer()) {
      deferredOperations.addLast(() -> hideOverlaySurface());
      return;
    }
    overlayVisible = false;
  }

  public boolean isHcppEnabled() {
    if (flutterJNI == null) {
      return false;
    }
    return flutterJNI.IsSurfaceControlEnabled();
  }

  //// Message Handler ///////

  final PlatformViewsChannel2.PlatformViewsHandler channelHandler =
      new PlatformViewsChannel2.PlatformViewsHandler() {

        @Override
        public void createPlatformView(@NonNull PlatformViewCreationRequest request) {
          createFlutterPlatformView(request);
        }

        @Override
        public void dispose(int viewId) {
          final PlatformView platformView = platformViews.get(viewId);
          if (platformView == null) {
            Log.e(TAG, "Disposing unknown platform view with id: " + viewId);
            return;
          }
          if (platformView.getView() != null) {
            final View embeddedView = platformView.getView();
            final ViewGroup pvParent = (ViewGroup) embeddedView.getParent();
            if (pvParent != null) {
              // Eagerly remove the embedded view from the PlatformViewWrapper.
              // Without this call, we see some crashes because removing the view
              // is used as a signal to stop processing.
              pvParent.removeView(embeddedView);
            }
          }
          platformViews.remove(viewId);
          try {
            platformView.dispose();
          } catch (RuntimeException exception) {
            Log.e(TAG, "Disposing platform view threw an exception", exception);
          }

          // The platform view is displayed using a PlatformViewLayer.
          final FlutterMutatorView parentView = platformViewParent.get(viewId);
          if (parentView != null) {
            parentView.removeAllViews();
            parentView.unsetOnDescendantFocusChangeListener();

            final ViewGroup mutatorViewParent = (ViewGroup) parentView.getParent();
            if (mutatorViewParent != null) {
              mutatorViewParent.removeView(parentView);
            }
            platformViewParent.remove(viewId);
          }
        }

        @Override
        public void onTouch(@NonNull PlatformViewTouch touch) {
          final int viewId = touch.viewId;
          final float density = context.getResources().getDisplayMetrics().density;

          final PlatformView platformView = platformViews.get(viewId);
          if (platformView == null) {
            Log.e(TAG, "Sending touch to an unknown view with id: " + viewId);
            return;
          }
          final View view = platformView.getView();
          if (view == null) {
            Log.e(TAG, "Sending touch to a null view with id: " + viewId);
            return;
          }
          final MotionEvent event = toMotionEvent(density, touch);
          view.dispatchTouchEvent(event);
        }

        @Override
        public void setDirection(int viewId, int direction) {
          final PlatformView platformView = platformViews.get(viewId);
          if (platformView == null) {
            Log.e(TAG, "Setting direction to an unknown view with id: " + viewId);
            return;
          }
          View embeddedView = platformView.getView();
          if (embeddedView == null) {
            Log.e(TAG, "Setting direction to a null view with id: " + viewId);
            return;
          }
          embeddedView.setLayoutDirection(direction);
        }

        @Override
        public void clearFocus(int viewId) {
          final PlatformView platformView = platformViews.get(viewId);
          if (platformView == null) {
            Log.e(TAG, "Clearing focus on an unknown view with id: " + viewId);
            return;
          }
          View embeddedView = platformView.getView();
          if (embeddedView == null) {
            Log.e(TAG, "Clearing focus on a null view with id: " + viewId);
            return;
          }
          embeddedView.clearFocus();
        }

        @Override
        public boolean isSurfaceControlEnabled() {
          return isHcppEnabled();
        }
      };
}
