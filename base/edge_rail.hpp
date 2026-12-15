#pragma once
// The link warning's screen-edge rails, as every receiver draws them: a glow
// along the top and bottom edges, 15% of the screen's height deep, a bright
// rim that drops quickly inboard, over the middle 88% of the width with its
// ends ramping off (the corners stay clear). The VRX Pro draws it with GL
// (render/canvas_gles.cpp: rail_glow), the AR9311s bake it into two strips
// (ui_lvgl/view.cpp). No dependencies: the renderer includes it too.
namespace edge_rail {

constexpr float kDepth = 0.15f;      // of the screen's height
constexpr float kStrength = 0.75f;   // at its brightest

// Down the rail, from the edge inboard: the fraction of its depth, its alpha.
constexpr float kInset[] = {0.0f, 0.04f, 0.12f, 0.45f, 1.0f};
constexpr float kAlpha[] = {1.0f, 1.00f, 0.55f, 0.18f, 0.0f};
constexpr int kSteps = sizeof(kInset) / sizeof(kInset[0]);

// Along it, from the centre out, in half-widths: full to kFull, nothing past kEnd.
constexpr float kFull = 0.6336f, kEnd = 0.88f;

// Its alpha t of the depth inboard (0 at the edge, 1 its inner end).
inline float down(float t) {
    if (t <= 0) return kAlpha[0];
    for (int k = 0; k + 1 < kSteps; ++k)
        if (t <= kInset[k + 1])
            return kAlpha[k] + (kAlpha[k + 1] - kAlpha[k]) * (t - kInset[k]) / (kInset[k + 1] - kInset[k]);
    return 0;
}
// Its alpha at u across the screen (0 the left edge, 1 the right).
inline float along(float u) {
    const float d = u < 0.5f ? 1 - 2 * u : 2 * u - 1;   // 0 at the centre, 1 at an edge
    if (d <= kFull) return 1;
    if (d >= kEnd) return 0;
    return (kEnd - d) / (kEnd - kFull);
}

}  // namespace edge_rail
