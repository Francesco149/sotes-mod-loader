// core/oss_imconfig.h — Dear ImGui's compile-time options (IMGUI_USER_CONFIG; every ImGui TU and ui.cpp see it).
//
//   - an ImGui assertion is logged once per place and play goes on: ImGui's default (assert → abort box) closed the game
//     over a UI slip (a player's fresh install, 2026-12: "Already initialized a platform backend!").
//   - the current context is per THREAD: the companion window (UI thread) and the in-game overlay (engine thread) are two
//     contexts; with ImGui's one global pointer CreateContext() on one thread returned with the other's context current.
#pragma once

#ifdef __cplusplus
extern "C"
#endif
void oss_im_assert(const char *expr, const char *file, int line);
#define IM_ASSERT(_EXPR) do { if (!(_EXPR)) oss_im_assert(#_EXPR, __FILE__, __LINE__); } while (0)

struct ImGuiContext;
extern thread_local ImGuiContext *OssImGuiTLS;
#define GImGui OssImGuiTLS
