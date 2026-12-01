# Procedural dismemberment port (stage 1)

Base: af965fe35d148654180edc193607eb56ae228a47 (Actions run 46615229170).
Geometry from incident201/brutal-morrowind, GPL-3.0, pinned commit 14645f2bdd2cd5f30d86fd83674cd28841d8bfe1.

This change ports the renderer geometry builders for head, limbs and torso, and adds the instance-only RigGeometry interfaces needed by them. It preserves the target fork's existing blood skinning, getBoneInfo and shared texcoord support. The builders are compiled but not yet invoked by combat or save/load. No game-derived Dark Messiah assets are included in this commit.

Remaining integration: exact lethal contact region, weapon whitelist (long swords and axes, chop/slash only), physics constraints and fragment transforms, transactional geometry activation, save/load, cap importer and menu probabilities. Do not treat this commit as a playable dismemberment release.

## Stage 2
Fatal melee contact selection, strict weapon whitelist, per-region probabilities and Russian/English menu controls, and optional FCUT save metadata. The region is persisted but renderer/physics activation is still pending. Full-body clothing may need bone-weight based classification; current classification uses the hit modular body part. No Dark Messiah assets bundled.
