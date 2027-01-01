#pragma once
#include "EnvironmentScene.h"
#include <d3d11.h>
#include <atomic>
namespace Filmmaker::Environment {
// Diagnostic (mirv_relight facebatch): refresh a batch of cached lamp faces through one scratch
// pair per face, so the GPU is not serialized copy -> draw -> copy on a single scratch pair.
inline std::atomic<bool> ShadowFaceBatching{true};
// Diagnostic (mirv_relight slotstable): budgeted lights keep their cache slot and the sun tier is
// keyed by static geometry, so a reordered budget does not redraw every cached face.
inline std::atomic<bool> ShadowSlotStability{true};
// Diagnostic (mirv_relight drawruns): shadow geometry drawn one spatial cell per call, or with
// cells that are adjacent in the index buffer joined into one call. Same triangles either way.
inline std::atomic<bool> ShadowDrawRunMerging{true};
// Diagnostic (mirv_relight tilerefresh): a batch of cached lamp faces is refreshed in one shared
// depth target, one tile per face, or with a depth target and transfer texture per face.
inline std::atomic<bool> ShadowTileRefresh{true};
// Diagnostic (mirv_relight movingactors): a cached lamp face earns its every-frame refresh from a
// caster that moved since the last frame, or from any captured caster, parked props included.
inline std::atomic<bool> ShadowMovingActors{false};
// Diagnostic (mirv_relight litbounds): the light lists bound each static-tier lamp by the box its
// cached shadow depth lets it reach (Relight/RelightLitBoundsMath.h), or by its range sphere alone.
inline std::atomic<bool> ShadowLitBounds{false};
// The lit bounds of static-tier lamp `slot` (the order of PrepareMapLightShadows' staticPositions),
// for receivers compared with `shadowBias`. False until the tier is complete and its depth summary
// has been read back, and whenever the tier's set of lights changes.
bool StaticLampLitBounds(unsigned slot,float shadowBias,Vec3& low,Vec3& high);
void BeginShadowMaps(ID3D11Device *device);
void EndShadowMaps();
// Submit cached light-space depth maps using the environment's deferred context.
// No engine shadow atlases are borrowed or cleared. No camera visibility is used for casters.
void PrepareShadowMaps(ID3D11DeviceContext *context, const Frame &frame, bool viewmodel = false,
                       bool requireWorld = false);
void BindShadowMaps(ID3D11DeviceContext *context, bool compute = false);
// Draws every posed player and world weapon (the native skinned triangles the shadow casters
// captured) from the camera into a screen-sized depth map, so the world coatings can tell exactly
// which pixels are a person. False when nobody was captured this frame; then nothing is bound.
bool PreparePlayerMask(ID3D11DeviceContext *context, const Matrix &worldToClip, UINT width, UINT height, bool reversed);
void BindPlayerMask(ID3D11DeviceContext *context); // pixel shader slot t31
// Separate experimental atlas/budget. Six fixture faces and one directional tile.
// Returns borrowed resources only after all draws for this snapshot are submitted.
bool PrepareLightingProofShadows(ID3D11DeviceContext*,const Frame&,Matrix*,ID3D11ShaderResourceView**);
// Renders one cube of depth per budgeted map light into a shared atlas and hands
// back the view-projection for every face. `matrices` receives 6 entries per light.
// Returns how many lights were rendered, which may be fewer than asked for.
// positions/ranges are the budgeted lights, which get full-resolution faces with moving
// casters composited in. staticPositions/staticRanges are the cached tier: static-geometry
// faces drawn once and kept, which is what stops an unshadowed light reaching through a
// wall. staticReady reports how many of those lights have all six faces resident yet.
unsigned PrepareMapLightShadows(ID3D11DeviceContext*,const Frame&,const Vec3* positions,
                                const float* ranges,unsigned lights,const Vec3* staticPositions,
                                const float* staticRanges,unsigned staticLights,Vec3 sunDirection,
                                Matrix* matrices,unsigned* staticReady,ID3D11ShaderResourceView** atlas);
// The runtime sky-visibility depth maps (Texture2DArray, one slice per direction in
// SkyVisibilityDirectionSet) and their whole-map projections. False until every slice is drawn.
bool SkyVisibilityMaps(ID3D11ShaderResourceView** maps,Matrix* matrices);
// Redraws the close sun cascade for the first-person pass: static world, other players (not the
// viewer's own body) and the first-person pose. Once per frame, immediate render thread.
bool PrepareViewmodelSunShadow(ID3D11DeviceContext* immediate);
// Puts the world's close sun cascade back after the first-person draws (no-op otherwise). Immediate
// render thread, at the first non-first-person lit draw after PrepareViewmodelSunShadow.
void RestoreWorldSunTile(ID3D11DeviceContext* immediate);
// Diagnostic: write the sun cascade tiles (16 matrix floats + 2048^2 depths each) to a file next frame.
void RequestSunCascadeDump(const char* path);
// Visible cached light faces with a moving actor in them that refresh every frame, nearest first
// (`mirv_relight actorshadows <n>`). Each costs a redraw of that face's casters.
unsigned ActorShadowFacesPerFrame();
void SetActorShadowFacesPerFrame(unsigned faces);
// The separate 3D-skybox sun depth; borrowed until EndShadowMaps or the next map update.
ID3D11ShaderResourceView* SkyboxSunShadow(Matrix* matrix);
// The lamp tiles' depth summary (EnvironmentShadowPyramid.h) for the lamp filter at
// NativeLampPyramidSlot, when `atlas` is the map atlas it summarizes; otherwise null.
ID3D11ShaderResourceView* LampShadowPyramid(ID3D11ShaderResourceView* atlas);
// `mirv_relight lampsummary`: off leaves the summary unbound, so every lamp runs its full disk.
// The sun cascade tiles' depth summary for the sun penumbra pass, 4 to 2048 texel blocks (a whole
// cascade tile). Null while it does not describe the atlas: before its first update, with
// `mirv_relight sunsummary 0`, or while the first-person pass's close cascade is in the atlas.
inline constexpr unsigned SunShadowPyramidLevels=10;
ID3D11ShaderResourceView* SunShadowPyramid(ID3D11ShaderResourceView* atlas);
bool SunShadowSummary();
void SetSunShadowSummary(bool enabled);
bool LampShadowSummary();
void SetLampShadowSummary(bool enabled);
// Depth of the static world in each stained glass beam's projection, into the atlas's beam tiles
// (Relight::GlassBeamTile + i). Cached until the beams change. Returns how many are ready.
unsigned PrepareGlassBeamShadows(ID3D11DeviceContext* immediate,const Matrix* matrices,unsigned count);
// Monotonically increasing revision of the map atlas's whole-map sun cascade tile (Relight::SunTile).
// Returns 0 until the tile has been drawn on the current device.
uint64_t MapSunTileRevision();

} // namespace Filmmaker::Environment
