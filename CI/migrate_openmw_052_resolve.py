#!/usr/bin/env python3
"""Resolve the known OpenMW 0.52.0 integration conflicts in this fork."""

from pathlib import Path
import re
import subprocess
import sys

EXPECTED_UPSTREAM = "6624b6b9355a58d3f6f79a629c9694d904dc1b3c"


def replace_conflicts(path: str, resolvers: list) -> str:
    file_path = Path(path)
    source = file_path.read_text(encoding="utf-8")
    pattern = re.compile(
        r"^<<<<<<< HEAD\n(.*?)^=======\n(.*?)^>>>>>>> [0-9a-f]+\n", re.M | re.S
    )
    found = list(pattern.finditer(source))
    if len(found) != len(resolvers):
        raise RuntimeError(
            f"{path}: expected {len(resolvers)} conflict block(s), found {len(found)}"
        )

    output = []
    position = 0
    for match, resolver in zip(found, resolvers):
        output.append(source[position : match.start()])
        replacement = resolver(match.group(1), match.group(2))
        output.append(replacement if replacement.endswith("\n") else replacement + "\n")
        position = match.end()
    output.append(source[position:])
    result = "".join(output)
    if any(marker in result for marker in ("<<<<<<< HEAD", "\n=======\n", "\n>>>>>>> ")):
        raise RuntimeError(f"{path}: unresolved conflict marker remains")
    return result


def keep_ours(ours: str, _theirs: str) -> str:
    return ours.rstrip()


def resolve_actor(ours: str, theirs: str) -> str:
    # The closing brace after the conflict marker belongs to the upstream _voiceHit binding.
    return ours.rstrip() + "\n        };\n\n" + theirs.rstrip()


def resolve_mtphysics_cpp_constructor(_ours: str, _theirs: str) -> str:
    # Retain the fork's btDiscreteDynamicsWorld access for rigid-body/ragdoll simulation.
    return """    PhysicsTaskScheduler::PhysicsTaskScheduler(float physicsDt, btDiscreteDynamicsWorld* dynamicsWorld)
        : mDefaultPhysicsDt(physicsDt)
        , mPhysicsDt(physicsDt)
        , mTimeAccum(0.f)
        , mCollisionWorld(dynamicsWorld)
        , mDynamicsWorld(dynamicsWorld)"""


def resolve_mtphysics_header_constructor(_ours: str, _theirs: str) -> str:
    return "        PhysicsTaskScheduler(float physicsDt, btDiscreteDynamicsWorld* dynamicsWorld);"


def resolve_mtphysics_header_fields(ours: str, _theirs: str) -> str:
    return ours.replace("        MWRender::DebugDrawer* mDebugDrawer;\n", "").rstrip()


def resolve_physicssystem_cpp_constructor(ours: str, _theirs: str) -> str:
    old = (
        "PhysicsSystem::PhysicsSystem(Resource::ResourceSystem* resourceSystem, "
        "osg::ref_ptr<osg::Group> parentNode)"
    )
    new = (
        "PhysicsSystem::PhysicsSystem(Resource::ResourceSystem* resourceSystem, "
        "std::unique_ptr<btIDebugDraw> debugDrawer)"
    )
    if old not in ours:
        raise RuntimeError("PhysicsSystem constructor signature not found")
    return ours.replace(old, new).rstrip()


def resolve_animation(ours: str, theirs: str) -> str:
    # Keep fork ragdoll/blood/projectile APIs and add the upstream node-transform helpers.
    return ours.rstrip() + "\n\n" + theirs.rstrip()


def resolve_projectile_light(_ours: str, _theirs: str) -> str:
    # Keep the fork's projectile-attached light tuning, using the 0.52 value-type Light API.
    return """            SceneUtil::Light projectileLight;
            // Keep the projectile light attached to its moving transform; the ESM effect color lights nearby surfaces.
            projectileLight.setAmbient(osg::Vec4(0.f, 0.f, 0.f, 1.f));
            projectileLight.setDiffuse(lightDiffuseColor);
            projectileLight.setSpecular(osg::Vec4(0.f, 0.f, 0.f, 1.f));
            projectileLight.setConstantAttenuation(1.f);
            projectileLight.setLinearAttenuation(0.006f);
            projectileLight.setQuadraticAttenuation(0.000045f);
            projectileLight.setPosition(osg::Vec4(0.f, 0.f, 0.f, 1.f));"""


def resolve_worldimp(ours: str, theirs: str) -> str:
    old = "void World::doPhysics(float duration, osg::Timer_t frameStart, unsigned int frameNumber, osg::Stats& stats)"
    if old not in ours:
        raise RuntimeError("World::doPhysics old signature not found")
    return ours.replace(old, theirs.strip()).rstrip()


def main() -> None:
    dry_run = "--dry-run" in sys.argv
    if not dry_run:
        merge_head = subprocess.check_output(
            ["git", "rev-parse", "MERGE_HEAD"], text=True
        ).strip()
        if merge_head != EXPECTED_UPSTREAM:
            raise RuntimeError(
                f"Unexpected MERGE_HEAD {merge_head}; expected OpenMW 0.52.0 {EXPECTED_UPSTREAM}"
            )

    resolved = {
        "apps/openmw/mwlua/types/actor.cpp": replace_conflicts(
            "apps/openmw/mwlua/types/actor.cpp", [resolve_actor]
        ),
        "apps/openmw/mwmechanics/character.cpp": replace_conflicts(
            "apps/openmw/mwmechanics/character.cpp", [keep_ours]
        ),
        "apps/openmw/mwphysics/mtphysics.cpp": replace_conflicts(
            "apps/openmw/mwphysics/mtphysics.cpp",
            [lambda ours, theirs: ours.rstrip() + "\n" + theirs.strip(), resolve_mtphysics_cpp_constructor],
        ),
        "apps/openmw/mwphysics/mtphysics.hpp": replace_conflicts(
            "apps/openmw/mwphysics/mtphysics.hpp",
            [
                lambda _ours, _theirs: "",
                resolve_mtphysics_header_constructor,
                resolve_mtphysics_header_fields,
            ],
        ),
        "apps/openmw/mwphysics/physicssystem.cpp": replace_conflicts(
            "apps/openmw/mwphysics/physicssystem.cpp", [resolve_physicssystem_cpp_constructor]
        ),
        "apps/openmw/mwphysics/physicssystem.hpp": replace_conflicts(
            "apps/openmw/mwphysics/physicssystem.hpp",
            [
                lambda _ours, _theirs: (
                    "#include <LinearMath/btQuaternion.h>\n"
                    "#include <LinearMath/btVector3.h>\n"
                    "#include <components/misc/framestats.hpp>"
                ),
                lambda ours, _theirs: ours.rstrip() + "\nclass btIDebugDraw;",
            ],
        ),
        "apps/openmw/mwrender/animation.hpp": replace_conflicts(
            "apps/openmw/mwrender/animation.hpp", [resolve_animation]
        ),
        "apps/openmw/mwworld/projectilemanager.cpp": replace_conflicts(
            "apps/openmw/mwworld/projectilemanager.cpp", [resolve_projectile_light]
        ),
        "apps/openmw/mwworld/worldimp.cpp": replace_conflicts(
            "apps/openmw/mwworld/worldimp.cpp", [resolve_worldimp]
        ),
    }

    # Keep the physics forward declarations after the includes for a clean header layout.
    header = resolved["apps/openmw/mwphysics/mtphysics.hpp"]
    declarations = (
        "class btDiscreteDynamicsWorld;\n"
        "class btRigidBody;\n"
        "class btTypedConstraint;\n"
        "class btActionInterface;\n"
        "class btPoint2PointConstraint;\n"
    )
    header = header.replace(
        '#include "ptrholder.hpp"\n',
        '#include "ptrholder.hpp"\n\n' + declarations,
        1,
    )
    resolved["apps/openmw/mwphysics/mtphysics.hpp"] = header

    for path, content in resolved.items():
        if any(marker in content for marker in ("<<<<<<< HEAD", "\n=======\n", "\n>>>>>>> ")):
            raise RuntimeError(f"{path}: unresolved conflict marker remains")
        Path(path).write_text(content, encoding="utf-8")

    if not dry_run:
        # CI workflows are maintained by this fork; do not replace them as part of the engine merge.
        subprocess.run(["git", "checkout", "HEAD", "--", ".github/workflows"], check=True)
        subprocess.run(["git", "add", "--", *resolved.keys()], check=True)
        unmerged = subprocess.check_output(
            ["git", "diff", "--name-only", "--diff-filter=U"], text=True
        ).strip()
        if unmerged:
            raise RuntimeError("Unresolved files remain:\n" + unmerged)
        subprocess.run(["git", "diff", "--cached", "--check", "--", *resolved.keys()], check=True)

    print(f"Resolved {len(resolved)} OpenMW 0.52.0 conflict files.")
    for path in resolved:
        print(path)


if __name__ == "__main__":
    main()
