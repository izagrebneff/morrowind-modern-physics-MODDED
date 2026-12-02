# Procedural dismemberment port (stage 1)

Base: af965fe35d148654180edc193607eb56ae228a47 (Actions run 46615229170).
Geometry from incident201/brutal-morrowind, GPL-3.0, pinned commit 14645f2bdd2cd5f30d86fd83674cd28841d8bfe1.

This change ports the renderer geometry builders for head, limbs and torso, and adds the instance-only RigGeometry interfaces needed by them. It preserves the target fork's existing blood skinning, getBoneInfo and shared texcoord support. The builders are compiled but not yet invoked by combat or save/load. No game-derived Dark Messiah assets are included in this commit.

Remaining integration: exact lethal contact region, weapon whitelist (long swords and axes, chop/slash only), physics constraints and fragment transforms, transactional geometry activation, save/load, cap importer and menu probabilities. Do not treat this commit as a playable dismemberment release.

## Stage 2
Fatal melee contact selection, strict weapon whitelist, per-region probabilities and Russian/English menu controls, and optional FCUT save metadata. The region is persisted but renderer/physics activation is still pending. Full-body clothing may need bone-weight based classification; current classification uses the hit modular body part. No Dark Messiah assets bundled.

## Stage 3 — physics interface
Ports the existing Brutal controller handoff into the fork scheduler, exposes a guarded single-region constraint detach for standard humanoids and prevents intentional separation from triggering the distance-based ragdoll failure detector. Not called until visual geometry can be committed together with physics. Fragment save/restore and the renderer transaction remain pending.

## Stage 4a — renderer attachment
Ports the upstream limb and waist renderer attachment methods and Dark Messiah cap material loading, with per-NPC ownership. No combat activation yet. Material files must be present in VFS; no fallback or game assets distributed. Blood transfer and equipment rebuild on detached actors are not yet integrated. Head attachment is pending.

## Stage 4b — head geometry and fresh-death activation
Upstream anatomical head clipping and retained rig overrides ported. Fresh NPC death attempts a geometry transaction before detaching the physics joint. Missing cap textures or geometry failure preserves ordinary ragdoll. Inventory remains functional; equipment visuals on detached corpses are temporarily retained. Detached-pose save restoration and migration of HD blood to new geometry are not complete; at-rest restoration does not activate cuts. Original Dark Messiah cap textures required.

## Stage 5 — intact source pose and unified settings
Record source bone matrices before separation in optional FCBN/FCBP save subrecords. Restore geometry and physics from that pose, then place detached collision bodies in their saved final positions and freeze. Stage 4b detached saves without source pose fall back to ordinary death animation. OpenMW options consolidate all Modern Physics settings, including existing 0–100 fatal-cut probabilities, into one scroll page. Runtime validation pending; blood remapping and equipment rebuild remain separate work.

## Stage 6: live bilingual controls
The OpenMW tab has 20 controls in four sections. Physical blood uses one master switch; legacy per-source keys remain readable but are ignored. Ragdoll disabling affects new deaths, not existing saved bodies. Auto-freeze affects new settling, not restored poses. Death and magic kick scales are independent of corpse hits. Weapon weight adjusts intermediate cut chances around a 15-unit reference, preserving exact 0/100 endpoints. Fragment separation adds 40 units/s at 100%, never on restore. TheyBleed bridge, equipment rebuilding and blood transfer remain separate work. The existing atlas still caps 2048 at 1024.

## Stage 6a: standalone cap material and diagnostics
Missing optional external cap textures no longer abort cuts. An opaque generated material is used instead, with original textures preferred if installed. Log records geometry failure stage and physics detach outcome for every attempted cut. Runtime validation pending.

## Stage 6b: save reader and first visual stability fixes
Consume MBLD payload without rereading the subrecord name. Keep skirts on native lower-body attachments rather than splitting them. Use a known generated cap texture and explicit diffuse semantic. Allow bounded floating-point reconstruction error at distant world coordinates; retain geometry validation. Bound runaway angular speeds in the physics action. These changes require in-game validation with modded meshes and existing saves.

## Stage 6c: cap shader isolation and skirt ownership
Cap drawables carry a marker that starts a clean shader requirement stack. Standalone and named skirt/kilt surfaces are retained as complete pelvis-local geometry during limb and waist cuts rather than clipped into detached fragments. This intentionally keeps their cut-time shape; cloth deformation is not simulated. Cross-waist rigged clothing in nonstandard slots enters the waist reconstruction instead of immediately rejecting it. Runtime validation with modded garments remains necessary.
