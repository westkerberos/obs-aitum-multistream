# WEST Gaming Aitum Multistream for OBS Studio

A WEST Gaming-maintained fork of [Aitum Multistream](https://github.com/Aitum/obs-aitum-multistream). This repository owns the Main Canvas destination workflow and Twitch Enhanced Broadcasting (EBC), and provides the Vertical Canvas destination/TikTok configuration bridge.

**Current target — 27 November 2026:** OBS Studio 33.0.3 · Aitum Multistream 1.0.10 · Windows x64.

## Current paired testing candidate — 22 December 2026

These are **private engineering/test candidates, not merged releases**. Previous ZIPs from the earlier, now-replaced commits are obsolete and must not be installed.

| Component | Candidate scope | Branch / HEAD | Windows x64 CI | Artifact |
|---|---|---|---|---|
| WEST Vertical Canvas | Aitum 1.6.9 build target; established TikTok runtime restored from WEST main; separate Instagram EBC route | [PR #17](https://github.com/westkerberos/obs-vertical-canvas/pull/17), `integration/west-vertical-1.6.9`, `75db1216ac062425681128f3d2af01639ddd4c95` | [Run #51167072882](https://github.com/westkerberos/obs-vertical-canvas/actions/runs/51167072882) — in progress | Pending |
| WEST Aitum Multistream | Aitum 1.1.0; Instagram editor and restored native Vertical TikTok editor | [PR #7](https://github.com/westkerberos/obs-aitum-multistream/pull/7), `integration/west-multistream-1.1.0`, `5467434c19438b93385bec08805d75d7acd2214a` | [Run #51166478217](https://github.com/westkerberos/obs-aitum-multistream/actions/runs/51166478217) — passed | `aitum-multistream-1.1.0-windows-x64-b1d7ddae1` · artifact ID `17590709900` · outer ZIP SHA-256 `eea6b42f8dd3b04cb8855ce1e34e6479e0f71bcb83310b2f6f4d52770c7b734b` |

The candidate pair targets **OBS Studio 33.0.3 / Windows x64**. Do not use artifacts from earlier commits; use only artifacts generated from the heads shown above after the Vertical Windows job passes.

TikTok preservation is deliberate: `vertical-canvas.hpp`, `multi-canvas-source.c`, `src/tiktok-output-session.cpp/.h`, `src/tiktok-live-session.cpp`, `src/tiktok-native/live_client.cpp`, `src/tiktok-native/sei_metadata.cpp` and `docs/TIKTOK-LIVE.md` match WEST `main` byte-for-byte. `vertical-canvas.cpp` is based on WEST `main` with Instagram-only EBC lookup/routing and settings persistence added. No experimental TikTok reconnect guard, automatic Landscape retry, packet-signing refactor or new TikTok failure-state logic is included. In Multistream, vertical TikTok creation/editing is routed through `WizardInfoVerticalTikTok()`; the Main Canvas generic RTMP page is unchanged.

**Runtime status: not validated on the user's OBS installation.** Live Twitch/YouTube/Instagram/TikTok sessions, repeated start/stop, OBS close/reopen, and fault-isolation tests remain pending. Both PRs stay open as drafts; do not replace the working installation or call these production-ready because CI is green.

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
