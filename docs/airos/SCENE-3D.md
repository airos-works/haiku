# 3D scenes in native windows

Use a `BScene3D::SceneView` for a model, a spatial plot or an interactive
panorama. It is a regular Interface Kit view with a renderer in libbe.
Add it to a layout and keep menus, status text and actions native. The
scene belongs to the application and the desktop compositor receives the
finished view as window content. Window movement, shadows, color effects,
Overview, captures and workspace transitions continue to work.

For an interactive example run `compositor_scene_view_test --demo`. Drag to
orbit the arm, scroll to zoom, or select a part. The view handles arrow keys
and +/− when focused. The example animates three joints and their children
without updating any meshes.

## Build a scene

Use C++17 with the standard C++ library and libbe. The public headers are
`Scene3D.h`, `SceneView.h`, `SceneAssets.h` and `SceneMotion.h`. Include
only what you need. This is a native air/OS API.

```cpp
#include <SceneView.h>

BScene3D::SceneView*
MakeScene()
{
    using namespace BScene3D;
    if (!SceneView::Available())
        return nullptr;
    auto* view = new SceneView("Model");
    Scene& s = view->Graph();
    Node& sun = s[s.Add()];
    sun.light.kind = Light::Directional;
    sun.light.shadowSpan = 10;
    sun.pose.rotation = Quaternion::Look({.4f, -1, -.5f});
    Node& part = s[s.Add()];
    part.name = "Ring";
    part.mesh = Mesh::Torus(1, .24f);
    part.material.color = {.1f, .7f, .85f};
    Pose tilted = part.pose;
    tilted.rotation = Quaternion::Axis({1,0,0}, 1.2f);
    part.animation.keys = {{0, part.pose}, {2, tilted}};
    part.animation.loop = part.animation.alternate = true;
    view->SetOrbit({}, 4, .4f, -.6f);
    view->Play(true, 33333);
    return view;
}
```

On an older SDK guard the include and dependent code with
`#if __has_include(<SceneView.h>)`. Check `SceneView::Available()` before
offering a command. It looks up the versioned renderer factory at run time.
For an offscreen renderer on a matching OS, own the result of
`create_scene_renderer_v1(Renderer::Automatic)` with a unique_ptr. Supply a
valid opaque B_RGB32 target with a byte pitch divisible by four. Use one
renderer per thread and serialize all access to its scene.

## Coordinates and ownership

* A Scene starts with `Root`. Add children with `s.Add(parent)`. IDs are
  stable until `Remove` removes a subtree. Removed IDs stay empty. Use
  `Get` to check a saved ID, and `Find` to look up a name. `Reparent`
  preserves local coordinates and rejects cycles. Use `Convert` for a point
  moving between coordinate spaces. A standalone scene needs a valid
  `s.camera` ID. SceneView creates a camera for you.
* Coordinates are right handed with +Y up. Angles are radians. Local scale
  and quaternion rotation apply around the pivot before translation.
  Children inherit the transform, visibility and opacity. The scene mask
  selects participating nodes by bitwise intersection. Use `hidden` for
  subtrees. Use `pickable` to let a pointer pass through a decorative mesh.
* The camera looks down local −Z. Choose a vertical field of view or set
  a positive `orthographicHeight`. Keep the near plane positive and the far
  plane as close as practical for depth precision. Set `lookAt` to a target
  ID for a camera, light or other node. A billboard points local +Z at the
  camera. Constraints use a snapshot of unconstrained targets for each
  frame. A camera at orbit radius zero can inspect a sphere from inside.
* `SceneView::Project` returns view coordinates for a point on a node.
  `Pick` and the virtual `Selected` callback report the nearest visible
  pickable triangle, scene point, normal, UV and camera-space depth. Test
  against `None` for a miss. Picking samples texture alpha too.

## Meshes, materials and light

The mesh factories make planes, boxes, spheres, cylinders, cones (top
radius zero), tori and parametric grids. Custom meshes use counterclockwise
indexed triangles with positions, normals and UVs. Share a mesh or texture
between nodes and increment its revision after editing the data in place.
Textures have top-left UV origin and tightly packed straight 0xAARRGGBB
pixels. Set `alpha` to honor texture transparency. Use an unlit material
for exact image colors. The renderer writes opaque output, with depth
testing and back-to-front translucent draws sorted by node origin.
Intersecting translucent meshes may require splitting into smaller nodes.

Use scene ambient light and up to eight directional, point or spot lights.
A spot's cone is its half angle. Point and spot intensity attenuate to zero
at the specified range. The first directional light with a positive
`shadowSpan` casts a 512 × 512 shadow map over a cube of that size centered
on the unscaled light node. Opaque meshes cast shadows unless disabled.
Use `fogEnd > fogStart` to fade distant surfaces into the background.

## Time, assets and motion

* Update the scene on the window thread and call `Refresh()` after edits.
  Static content reuses its bitmap on exposure. `Play(true)` starts a timer
  when attached. Override `Advance(seconds)` to integrate state, calling
  the base implementation to advance the animation clock. `Play(false)`
  freezes the clock. Seek by changing `s.time` and refreshing. Use
  strictly increasing pose key times in seconds, a start time, speed,
  linear, step or eased interpolation, looping and optional alternate
  playback. Rotation uses shortest-arc spherical interpolation.
* `ReadOBJ(stream)` accepts Wavefront vertices, texture coordinates,
  normals and convex faces with positive or negative indices. It flips V
  during import and computes missing face normals. Materials and external
  files are the application's responsibility. Read assets off the window
  thread before handing them to the scene.
* Bind a `Deformer` with a mesh node and vertex/joint weights at rest.
  Each `Update` applies weighted morph shapes with matching vertex order
  then linear blend skinning using the current joint poses. Each instance
  has its own output mesh. Keep the source mesh immutable.
* `Dynamics::Advance` uses 120 Hz steps with at most a quarter second of
  catch-up per call. Bodies are sibling spheres, optionally with a floor.
  Set inverse mass, velocity, spin, restitution and collision masks, and
  consume contacts after each advance. Avoid keyframing a dynamic body's
  pose at the same time. This is a discrete sphere solver. Fast objects can
  tunnel and arbitrary meshes have no collision hull.
* An `Emitter` recycles billboard nodes up to its capacity. Set a material,
  emission rate, lifetime, velocity, spread and acceleration, then advance
  it with the same time step. Set rate to zero to drain and call `Clear`
  before discarding it. Keep each emitter and deformer with its own scene.

## Rendering and verification

Automatic mode loads EGL and OpenGL ES 3 at run time, skips known software
drivers and falls back to the CPU on initialization or rendering failure.
The GPU performs vertex transformation, clipping, rasterization, depth,
texture sampling, lighting, shadows and blending. Mesh buffers and textures
remain resident across frames. Animation evaluation, deformation and picking
run on the CPU. The GPU path reads the finished frame into a device-resolution
bitmap before the window compositor presents it. Budget for that transfer.
This path does not require a hardware desktop compositor. The desktop may
independently use Vulkan, GLES or CPU compositing.

Build `jam libbe.so compositor_scene_test compositor_scene_view_test`.
Run both tests on an unobscured desktop, repeating the view test at 150%.
Run `compositor_scene_test --gles` to require the GLES path and compare it
with CPU output. This explicit mode permits a software EGL driver for
validation. Check the printed renderer name before reporting hardware use.
The portable test also builds on a host with a C++17 compiler.

```sh
c++ -std=c++17 -O2 -Iheaders/os/interface src/kits/interface/SceneGL.cpp \
    src/kits/interface/SceneRenderer.cpp src/tests/servers/app/compositor/SceneTest.cpp \
    -ldl -o scene-test
EGL_PLATFORM=surfaceless ./scene-test --gles
```
