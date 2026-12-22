# WEST Gaming Aitum Multistream for OBS Studio

A WEST Gaming-maintained fork of [Aitum Multistream](https://github.com/Aitum/obs-aitum-multistream). This repository owns the Main Canvas destination workflow and Twitch Enhanced Broadcasting (EBC), and provides the Vertical Canvas destination/TikTok configuration bridge.

**Current target — 27 November 2026:** OBS Studio 33.0.3 · Aitum Multistream 1.0.10 · Windows x64.

## Current paired testing candidate — 22 December 2026

The latest official Aitum releases are now integrated in the WEST testing branches. These are **private engineering/test candidates, not merged releases**:

| Component | Candidate | Branch / HEAD | Windows x64 CI artifact | Artifact SHA-256 |
|---|---|---|---|---|
| WEST Vertical Canvas | Aitum 1.6.9 + WEST TikTok/EBC work | [PR #17](https://github.com/westkerberos/obs-vertical-canvas/pull/17), `integration/west-vertical-1.6.9`, `4f6365fe3c427745105759cf854baaa669b4f6f3` | [CI #50359037209](https://github.com/westkerberos/obs-vertical-canvas/actions/runs/50359037209), `vertical-canvas-1.6.9-windows-x64-ef42bd8c3` (artifact ID `17255775146`) | `332e2605b5368a0b8bcf7047ce081701b4c96486ed385b6de813db96d60b4bd` |
| WEST Aitum Multistream | Aitum 1.1.0 + WEST EBC/Instagram work | [PR #7](https://github.com/westkerberos/obs-aitum-multistream/pull/7), `integration/west-multistream-1.1.0`, `8570146aa5e69242c64aa18169fcfe9ba9d6586d` | [CI #51123003931](https://github.com/westkerberos/obs-aitum-multistream/actions/runs/51123003931), `aitum-multistream-1.1.0-windows-x64-25c0f1ba0` (artifact ID `17574338869`) | `1799525fa48706da44b9aad0406557c9fad40126c610f1cf97b5038e542b634e` |

Both builds target **OBS Studio 33.0.3 / Windows x64** and passed Windows build, package and artifact upload. Vertical also passed its TikTok Relay Control Protocol test. Formatting jobs were skipped by the workflow configuration; Linux/macOS jobs are intentionally out of scope.

The pair retains the official 1.6.9 encoder-reuse shutdown fix and Multistream 1.1.0 profile rename/duplicate, X URL, Vimeo and keyless WHIP/SRT/RIST changes, alongside WEST's EBC lifecycle/lease handling, global NVENC preset selector, exact-resolution EBC portrait selection, TikTok reconnect isolation/manual Landscape retry, Instagram encoder-mode switch, and the existing Main Canvas encoder reuse path.

**Runtime status: not validated on the user's OBS installation yet.** No live Twitch/YouTube/Instagram/TikTok tests, repeated start/stop cycles, OBS close/reopen tests, or full paired regression have been completed for this pair. Keep both PRs open as drafts; do not replace the current working installation or call these production-ready solely because CI is green.

OBS 33.0.3 remains the latest stable host. DroidCam OBS 2.5.1 remains the latest official version checked; its OBS 33 installer exists, but no update is needed unless the installed module is older. The custom DirectShow MJPEG patch is already based on OBS 33.0.3 and does not need rebasing while that remains the current OBS release.

## Component ownership

This repository owns:
- Main Canvas destinations and their normal Aitum output lifecycle.
- Twitch Enhanced Broadcasting negotiation, track/encoder creation and the Twitch EBC output lifecycle.
- The Vertical Canvas destination list, configuration handoff and start/stop controls.
- A thin TikTok destination wizard bridge.

The matching [WEST Gaming Vertical Canvas fork](https://github.com/westkerberos/obs-vertical-canvas) owns:
- Vertical scenes/canvas and vertical destinations (YouTube, Instagram, TikTok).
- Reuse of Twitch EBC's portrait video encoder by opted-in vertical targets.
- TikTok account/session, cookies/QR, signing, dynamic ingest, LIVE metadata/safety and Dual LIVE runtime.

Do not implement a second TikTok session/signing path in Multistream. Do not treat either plugin as a standalone update; build/install/test the pair together.

## Current merged integration

- This repository: Aitum Multistream **1.0.10**, merged into `main` via [PR #2](https://github.com/westkerberos/obs-aitum-multistream/pull/2), merge commit `6d4c0922f60ddd0012778c69dc7584a0cef55d15`. The latest documentation head is recorded in the source-of-truth.
- Post-merge Windows x64 CI on `main`: [#46036486335](https://github.com/westkerberos/obs-aitum-multistream/actions/runs/46036486335) succeeded; artifact `aitum-multistream-1.0.10-windows-x64-6d4c0922f`.
- Required companion: [WEST Vertical Canvas 1.6.8 integration branch](https://github.com/westkerberos/obs-vertical-canvas/tree/main), Windows x64 CI [#46034312506](https://github.com/westkerberos/obs-vertical-canvas/actions/runs/46034312506).

The end-to-end architecture, version matrix, test evidence and operator start order are maintained in the [WEST Gaming Streaming Stack source of truth](https://github.com/westkerberos/obs-vertical-canvas/blob/main/docs/WEST-GAMING-STREAMING-STACK.md). The reusable update checklist is [here](https://github.com/westkerberos/obs-vertical-canvas/blob/main/docs/UPDATE-PROCEDURE.md).

## Operator start order

1. Start Twitch EBC and wait for the EBC tracks to initialize.
2. Start YouTube Vertical.
3. Start YouTube Horizontal/Main Canvas.
4. Start Instagram Vertical.
5. Start TikTok Dual LIVE.

Twitch EBC supplies the portrait video encoder reused by opted-in Vertical Canvas targets. TikTok Landscape separately needs an active OBS Main Canvas streaming output. Twitch being active alone does not satisfy that prerequisite; Vertical Canvas displays a missing-prerequisite warning.

## Upstream Aitum 1.0.10 changes integrated

The WEST fork contains both relevant official Aitum 1.0.10 changes:
- Reload Vertical Canvas destinations after OBS finishes loading.
- Use the OBS 33 ProgramData plugin installer layout.

The fork retains WEST's EBC implementation and TikTok bridge. Do not replace this fork with the official Aitum 1.0.10 DLL.

## Documentation

- [EBC and complete stack integration](docs/TWITCH-EBC-AND-STACK-INTEGRATION.md)
- [TikTok target bridge](docs/TIKTOK-TARGET.md)
- [Fork differences](docs/FORK-DIFFERENCES.md)
- [Build and paired test status](docs/BUILD-AND-TESTING.md)
- [WEST full-stack source of truth](https://github.com/westkerberos/obs-vertical-canvas/blob/main/docs/WEST-GAMING-STREAMING-STACK.md)
- [Next-chat handoff and exact current stack manifest](https://github.com/westkerberos/obs-vertical-canvas/blob/main/docs/NEW-CHAT-START-HERE.md)

## Distribution status

This is a development/integration fork, not a stable public WEST Gaming release. The TikTok-native implementation in the companion Vertical Canvas repository still has unresolved source-license/provenance questions. Do not publish a combined binary or claim license clearance until those issues are remediated or independently cleared. This is not legal advice.
