# WEST Gaming Aitum Multistream — EBC and stack integration

**Status date:** 28 November 2026  
**Current source:** main · Aitum Multistream 1.0.10 · OBS 33.0.3  
**Windows x64 CI:** [#46036486335](https://github.com/westkerberos/obs-aitum-multistream/actions/runs/46036486335) — success

Maintain this repository together with the matching [WEST Vertical Canvas 1.6.8 update branch](https://github.com/westkerberos/obs-vertical-canvas/tree/main). The end-to-end architecture and test sequence live in the [WEST Gaming Streaming Stack source of truth](https://github.com/westkerberos/obs-vertical-canvas/blob/main/docs/WEST-GAMING-STREAMING-STACK.md).

## Responsibilities

This repository owns:
- Main Canvas destination configuration and output lifecycle.
- The Vertical Canvas destination list and start/stop bridge.
- Twitch Enhanced Broadcasting request/negotiation, encoder group creation and Twitch output lifecycle.
- The TikTok target wizard/configuration bridge to Vertical Canvas.

Vertical Canvas owns:
- Portrait canvas rendering, scenes and vertical output sessions.
- EBC portrait video-encoder lookup/reuse for opted-in vertical outputs.
- TikTok credentials/cookies, account/session, QR, signing, dynamic ingest, LIVE safety and Dual LIVE.

Do not move TikTok session/auth/signing/transport into Multistream or create a second TikTok implementation here.

## Twitch EBC data flow

When an EBC-enabled Twitch destination starts, Multistream:
1. Validates Twitch destination settings.
2. Requests Twitch client/track configuration.
3. Includes Main Canvas and, when available, the Vertical Canvas portrait canvas.
4. Creates the negotiated video/audio encoder track group.
5. Creates a dedicated output named with the prefix aitum_multi_ebc_output_<destinationName>.
6. Retains encoder/group/canvas references for the output lifetime and tears them down on stop.

The ordinary OBS Main Canvas stream is not converted into the EBC output; EBC is a separate Multistream-managed Twitch output.

**Current WEST Gaming profile routing:** the Main Canvas horizontal stream is YouTube Horizontal. TikTok Dual LIVE Landscape reuses that active Main Canvas output's video/audio encoders; the observed 2560×1440 HEVC/H.265 25 Mbps encoder is therefore the YouTube/Main Canvas encoder, not Twitch. TikTok Portrait separately uses the exact 1080×1920 portrait encoder in Twitch EBC's dedicated encoder group. Never conflate the YouTube Main Canvas encoder with the independently negotiated Twitch EBC encoders.

## Vertical destinations and portrait encoder reuse

Vertical Canvas searches active OBS outputs named with the Aitum EBC prefix and selects the highest-resolution portrait encoder that satisfies the configured portrait canvas. For the current TikTok Portrait profile, the required track is exactly **1080×1920**; a 360×640 same-aspect track is not a valid substitute.

The reserved Vertical Canvas encoder selection is __aitum_twitch_ebc_vertical__. It is a strict dependency: when selected, the output must reuse the exact negotiated EBC portrait encoder object and must not create a lower-resolution or independent replacement.

If the exact EBC portrait track is unavailable, block only that EBC-dependent destination. Start All skips that destination and continues with unrelated enabled outputs. Independent encoders remain available only for destinations explicitly configured to use them; they are not an automatic EBC fallback.

## TikTok target bridge

The vertical output wizard selects TikTok and stores provider-specific settings. Multistream invokes the Vertical Canvas proc-handler aitum_vertical_configure_tiktok_output to open the configuration dialog. Vertical Canvas persists provider settings and owns the actual native TikTok session/runtime, dynamic RTMP endpoints, safety and Dual LIVE. Multistream must not own TikTok cookies, signing keys, remote endpoints or separate media/session logic.

## Upstream Aitum 1.0.10 changes integrated

- Aitum commit [64ef323](https://github.com/Aitum/obs-aitum-multistream/commit/64ef3233a8b078268adf68ec8427d0bfba68678d): after OBS FINISHED_LOADING, load settings then refresh vertical destinations through LoadVerticalOutputs(false).
- Aitum commit [41329c5](https://github.com/Aitum/obs-aitum-multistream/commit/41329c56d8f1254b7b55a2821a44b08abeeab3bb): bump Aitum version/manifest to 1.0.10 and use OBS 33 ProgramData Windows installer paths.

The WEST fork's buildspec pins OBS 33.0.3 and 2026-10-23 dependencies. Do not replace those pins with the upstream repo's older baseline.

## Runtime start order and dependencies

- Start Twitch EBC and wait for its portrait/landscape tracks to initialize.
- Start opted-in Vertical Canvas outputs so they can reuse the EBC portrait video encoder.
- Start a horizontal Main Canvas stream before TikTok Dual LIVE; the TikTok Landscape feed reuses the active Main Canvas video/audio encoders.
- Start TikTok Dual LIVE only after both prerequisites are satisfied.

Twitch being active alone is not enough for TikTok Landscape. Main Canvas being active alone is not enough for vertical targets configured to reuse EBC.

## Mandatory output isolation and teardown

A stop/error callback for one Aitum destination updates and cleans up that destination only. It must not request a global OBS stop/exit or stop unrelated YouTube, Twitch EBC, Instagram or Vertical Canvas outputs. Twitch EBC resources are leased until the parent output and every grouped encoder consumer are inactive. During OBS exit, disconnect callbacks, request asynchronous stops, wait for active outputs/encoders, and retain resource references until process exit whenever inactivity cannot be proven. Do not release an EBC canvas/group/encoder while a Vertical Canvas output still consumes it.

Acceptance target: a platform policy closure, RTMP failure or output-stop callback must not crash OBS or cascade into unrelated destinations. Absolute immunity from unrelated OBS-core, Windows, GPU-driver or third-party-plugin failures cannot be guaranteed.

## Verification and maintenance

Compile/package success for the merged WEST integration is established by post-merge Windows CI [#46036486335](https://github.com/westkerberos/obs-aitum-multistream/actions/runs/46036486335). The 27 Nov 13:01 log shows EBC track creation and TikTok Dual LIVE working with the previous Vertical Canvas 1.6.7 pair. Exact 1.6.8 paired runtime validation, multi-destination soak, disconnect/reconnect and the complete test matrix remain in [Build and verification](BUILD-AND-TESTING.md).

See [the full update procedure](https://github.com/westkerberos/obs-vertical-canvas/blob/main/docs/UPDATE-PROCEDURE.md). Keep output names, reserved encoder marker, proc-handler API names, settings keys and encoder lifetimes synchronized across both repositories.

## License and release status

The companion Vertical Canvas TikTok integration still has unresolved source-license/provenance questions. Do not publish a combined binary or claim license clearance until these issues are remediated or independently cleared. This is not legal advice.
