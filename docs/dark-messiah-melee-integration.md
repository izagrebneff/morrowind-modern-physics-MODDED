# Dark Messiah melee integration plan

## Baseline and branch

- Base: `migration/openmw-0.52.0`
- Base commit: `8245b421b5f9f1d27db652336e8b7fa9d3678be1`
- Work branch: `feature/dark-messiah-melee`
- Physics backend remains Bullet. Do not port Jolt as a dependency.
- Keep `fix-projectile-water-rebound` unchanged.
- Follow `docs/brutal-physics-port-plan.md`: interface-first changes, no wholesale file replacement, no no-op stubs, preserve existing contracts and optimizations.

## Existing fork integration points

### Melee attack flow

- `apps/openmw/mwmechanics/character.cpp`
  - `prepareHit()` currently captures attack strength and uses `evaluateHit()`.
  - `performMeleeHit()` dispatches the result through the existing class hit path.
  - `refreshHitRecoilAnims()` owns the stock hit/block/knockdown animation selection.
  - The current hand-position sample is only used to estimate slash direction; it is not a weapon-volume sweep.
- `apps/openmw/mwmechanics/combat.cpp`
  - `blockMeleeAttack()` is the existing chance/skill-based shield block. Preserve it as a fallback for attacks not handled by the new geometric path.
- `apps/openmw/mwworld/worldimp.cpp`
  - `knockObjectsWithMeleeAttack()` approximates the swing arc using reach, facing and body extents.
  - `meleeHitWorld()` uses a ray for world impact sound.
  - Replace the approximation only after the new sweep has stable contact results; retain the current item-impact behaviour during the transition.

### Bullet and ragdoll

- `apps/openmw/mwphysics/physicssystem.cpp/.hpp`
  - Bullet world, `castRay()`, `castSphere()`, dynamic-object strikes and ragdoll registry.
  - `strikeRagdollAlongSwing()` currently tests a line corridor against ragdoll parts; it is not a rendered weapon sweep.
- `apps/openmw/mwphysics/ragdoll.cpp/.hpp`
  - Existing ragdoll has separately simulated body parts and Bullet constraints.
  - `getMeleeImpactPoint()` can identify the nearest ragdoll part along a segment.
  - Add explicit pin/anchor operations here rather than exposing raw Bullet bodies to `MWWorld`.

### Rendering and animation

- `apps/openmw/mwrender/animation.cpp/.hpp`
- `apps/openmw/mwrender/actoranimation.cpp/.hpp`
- `apps/openmw/mwrender/weaponanimation.cpp/.hpp`
- `apps/openmw/mwrender/npcanimation.cpp/.hpp`

These are the places to obtain the currently displayed weapon node and its world transform, and to apply temporary bone-pose reactions. The source list is maintained in `apps/openmw/CMakeLists.txt` via `add_openmw_dir`.

## Brutal Morrowind reference implementation

Use these files as algorithm references, not as drop-in replacements:

- `apps/openmw/mwrender/weaponsweep.hpp/.cpp`: weapon mesh extraction, pose history, adaptive substeps, swept segments, contact ordering, wall/actor/ragdoll/prop contacts.
- `apps/openmw/mwrender/npcguardik.hpp`, `npcguardpose.cpp`, `npcguardtwopose.cpp`: actual guard mesh extraction and arm IK/recoil.
- `apps/openmw/mwrender/weaponactoranimation.hpp/.cpp`: guard mesh snapshots and weapon pose access.
- `apps/openmw/mwmechanics/characterbrutalcombat.cpp`: attack-state integration and consuming sweep contacts at animation hit keys.
- `apps/openmw/mwrender/hitpose.cpp`: transient procedural bone reactions driven by contact point, direction, body part and force.
- `apps/openmw/mwmechanics/characterfinishers.cpp`: paired execution/backstab/ground-finisher state machines.
- `apps/openmw/mwworld/brutalwallpins.cpp`: pin selection, weapon/body attachment lifecycle, moving-surface tracking and save/restore data.

Jolt-specific work must be replaced:
- The reference sweep uses Jolt's convex-hull builder for a recoil hull.
- The reference ray/contact queries are built around Brutal Morrowind's Jolt-backed ray-casting implementation.
- The target fork must route queries through its Bullet-backed `PhysicsSystem`/scheduler. Do not add Jolt headers, libraries or runtime objects.

## Implementation stages

### Stage 1 — weapon geometry and continuous sweep

Add a small, independent sweep subsystem under `MWRender`:
- Extract weapon vertices/edges from the instantiated scene node.
- Cache geometry per equipped weapon/model and invalidate it when the node changes.
- Sample world transforms every animation update; keep previous/current poses per weapon mount.
- Substep translation and rotation adaptively to avoid tunnelling.
- Produce ordered contacts with target, point, normal, weapon zone, swing fraction and hit part.
- Use existing Bullet ray/sphere queries for the first implementation, then add a Bullet convex sweep/query helper only where tests show it is necessary.
- Keep collision detection separate from damage application. Feed accepted contacts into the existing `Class::hit` path so enchantments, weapon condition, Lua callbacks and damage rules remain intact.
- Add debug drawing and deterministic unit tests for geometry/contact ordering before enabling it by default.

Initial acceptance:
- player weapon versus wall, living actor, ragdoll and dynamic prop;
- NPC weapon versus player and other NPC;
- no repeated damage to the same target during one swing;
- wall/guard contact stops or prunes later contacts consistently;
- fallback to the existing attack path if a valid weapon node/pose is unavailable.

### Stage 2 — physical parrying

- Represent raised shield and weapon guard as collision geometry in the same sweep query.
- Resolve the earliest contact between blade, guard and body.
- Use contact point, normal, relative direction and weapon mass/speed to calculate recoil/deflection.
- Start with authored guard/block-hit/parry-break animations; then add IK for NPC weapon guards.
- Keep skill/fatigue/weapon condition as gameplay modifiers, but do not let a random block roll override a confirmed geometric miss or a confirmed physical contact.
- Preserve the vanilla chance-based block for legacy attacks until coverage is complete.

### Stage 3 — procedural hit reactions

- Port the transient pose concept from `hitpose.cpp`: rotate relevant bones briefly and restore the source pose every update.
- Drive it with the sweep contact's part, point, normal, direction and estimated impulse.
- Add bounded light/heavy response windows to prevent repeated hits from stacking into unstable poses.
- Use animation reactions for living actors; use the existing Bullet ragdoll only for deaths/knockdowns or explicitly supported heavy transitions.
- Do not make every ordinary hit spawn a ragdoll.

### Stage 4 — finishers and wall pins

- Port finishers as a separate state machine; do not mix them into the ordinary sweep/damage code.
- Start with ground finisher and backstab using paired animation clips and animation text keys.
- Add sword impale only after the paired animation and cancellation paths are stable.
- Extend `Ragdoll` with a safe Bullet anchor/constraint API for the selected body part.
- Add wall probing and penetration checks, then attach the weapon and body to the same static or moving surface.
- Define save/load behaviour explicitly: pinned bodies and their weapon/surface references must either be serialized and restored or deliberately released on load. Do not leave stale constraints.

## Archive 79 assets

Archive inventory:
- 1,128 `.kf` files
- 1,026 `.yaml` animation blending files
- 238 `.wav` files
- 107 `.png` files
- 1 `.nif` file (`firstperson-data/meshes/brutal_fp/xbase_anim.1st.nif`)

Relevant groups include:
- first-person weapon families: `brutal_fp`, `brutal_fp_dagger`, `brutal_fp_shield`, `brutal_fp_staff`, paired weapons, blunt weapons, spear and bow;
- NPC paired animation families under `npc-data/Animations/brutal_paired/`;
- reactions: `brutal_hit`, `brutal_push_*`, `brutal_parrybroken`, `brutal_blockhit*`;
- finishers: `brutal_ground_finisher`, `brutal_backstab_*`, `brutal_impale_sword`, `brutal_die_impaled`, `brutal_backstabbed`.

The files are candidates, not yet certified drop-in assets. Before copying a family into the fork, verify its animation group names, text keys, skeleton channels, first-person/world model alignment and transitions on the actual target skeletons. The archive's `creature_rigs.txt` is useful rig metadata, not proof that every creature animation is compatible.

## Verification gates

Each stage must:
1. compile on Windows and Ubuntu;
2. pass focused unit tests and existing OpenMW tests;
3. retain the previous stage's behaviour when its feature is disabled;
4. be tested in-game with player and NPC attacks, different weapon families, creatures, walls/doors, save/load and dense ragdoll scenes as relevant.

A successful CI build is not considered gameplay validation.
