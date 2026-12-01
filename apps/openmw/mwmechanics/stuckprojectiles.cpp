#include "stuckprojectiles.hpp"

#include <algorithm>
#include <exception>
#include <map>
#include <limits>
#include <optional>
#include <vector>

#include <components/debug/debuglog.hpp>
#include <components/esm3/loadcrea.hpp>
#include <components/esm3/loadnpc.hpp>
#include <components/settings/values.hpp>
#include <components/misc/strings/lower.hpp>

#include "../mwbase/environment.hpp"
#include "../mwbase/world.hpp"

#include "../mwrender/animation.hpp"

#include "../mwworld/class.hpp"
#include "../mwworld/containerstore.hpp"
#include "../mwworld/esmstore.hpp"
#include "../mwworld/manualref.hpp"
#include "../mwworld/ptr.hpp"

#include "actorutil.hpp"
#include "combat.hpp"
#include "creaturestats.hpp"

namespace MWMechanics
{
    namespace
    {
        // Shown at most; any more embedded or carried are still there to loot.
        constexpr size_t maxShown = 8;

        bool hasStats(const MWWorld::Ptr& actor)
        {
            return actor.getType() == ESM::NPC::sRecordId || actor.getType() == ESM::Creature::sRecordId;
        }

        // Fatal humanoid limb contacts use a torso placement, without changing damage or ammo recovery.
        bool isLimbBone(std::string_view bone)
        {
            const auto name = Misc::StringUtils::lowerCase(bone);
            for (const std::string_view part : { "clavicle", "upper arm", "upperarm", "forearm",
                     "hand", "finger", "thigh", "calf", "foot", "toe", "heel" })
                if (name.find(part) != std::string::npos)
                    return true;
            return false;
        }

        // Embedded ones stay out of the inventory until notifyDied, which also makes the body lootable.
        bool inInventory(const CreatureStats& stats)
        {
            return stats.isDead() && stats.isDeathAnimationFinished();
        }

        void showAll(const MWWorld::Ptr& actor, MWRender::Animation& animation)
        {
            animation.removeStuckProjectiles();
            for (const StuckProjectile& projectile : actor.getClass().getCreatureStats(actor).getStuckProjectiles())
            {
                try
                {
                    MWWorld::ManualRef ref(*MWBase::Environment::get().getESMStore(), projectile.mAmmo);
                    animation.showStuckProjectile(
                        ref.getPtr().getClass().getCorrectedModel(ref.getPtr()), projectile.mBone, projectile.mOnBone);
                }
                catch (const std::exception& e)
                {
                    // Its record is gone (a mod removed); nothing to show.
                    Log(Debug::Verbose) << "Stuck projectile " << projectile.mAmmo << " not shown: " << e.what();
                }
            }
        }

        // Each ammo shown at most as many times as there is of it: embedded, or in the inventory.
        void match(const MWWorld::Ptr& actor, MWRender::Animation* animation)
        {
            CreatureStats& stats = actor.getClass().getCreatureStats(actor);
            std::vector<StuckProjectile>& shown = stats.getStuckProjectiles();
            if (shown.empty())
                return;
            const bool carried = inInventory(stats);
            std::map<ESM::RefId, int> left;
            for (const StuckProjectile& projectile : shown)
            {
                if (left.contains(projectile.mAmmo))
                    continue;
                if (carried)
                    left[projectile.mAmmo] = actor.getClass().getContainerStore(actor).count(projectile.mAmmo);
                else
                {
                    const auto embedded = stats.getEmbeddedAmmo().find(projectile.mAmmo);
                    left[projectile.mAmmo] = embedded == stats.getEmbeddedAmmo().end() ? 0 : embedded->second;
                }
            }
            // The newest of each stay.
            std::vector<StuckProjectile> keep;
            for (auto it = shown.rbegin(); it != shown.rend(); ++it)
                if (left[it->mAmmo]-- > 0)
                    keep.push_back(*it);
            if (keep.size() == shown.size())
                return;
            std::reverse(keep.begin(), keep.end());
            shown = std::move(keep);
            if (animation != nullptr)
                showAll(actor, *animation);
        }
    }

    bool recoverableStuckProjectiles()
    {
        return Settings::modernPhysics().mRecoverableStuckProjectiles;
    }

    bool projectileHitAndStick(const MWWorld::Ptr& attacker, const MWWorld::Ptr& victim, const MWWorld::Ptr& weapon,
        const MWWorld::Ptr& projectile, const osg::Vec3f& hitPosition, const osg::Vec3f& direction,
        float attackStrength, float attackWindUp)
    {
        const bool recoverable = recoverableStuckProjectiles();
        const bool actor = !victim.isEmpty() && hasStats(victim) && victim != getPlayer();
        const bool canStore = projectile.getClass().getEnchantment(projectile).empty();
        if (actor && victim.getClass().getCreatureStats(victim).isDead() && canStore)
        {
            // Keep the existing, working corpse contact path.
            if (recoverable)
            {
                embedProjectile(victim, projectile.getCellRef().getRefId());
                showEmbeddedProjectile(victim, projectile, hitPosition, direction);
            }
            else if (auto* animation = MWBase::Environment::get().getWorld()->getAnimation(victim))
                animation->attachStuckProjectile(projectile.getClass().getCorrectedModel(projectile), hitPosition, direction);
            return true;
        }

        bool stored = false;
        const bool hitBody = projectileHit(
            attacker, victim, weapon, projectile, hitPosition, attackStrength, attackWindUp, &stored);
        if (!actor || !hitBody || !canStore)
            return hitBody;
        auto& stats = victim.getClass().getCreatureStats(victim);
        if (stats.isDead())
            return hitBody; // e.g. an enchantment killed before the queued physical hit.
        PendingProjectileHit receipt;
        receipt.mAmmo = projectile.getCellRef().getRefId();
        receipt.mHitPosition = hitPosition;
        receipt.mDirection = direction;
        receipt.mStored = stored;
        receipt.mRecoverable = recoverable;
        receipt.mCanStore = canStore;
        // Remember the struck region in a bone frame, NOT a visible arrow transform from the live mesh.
        if (auto* animation = MWBase::Environment::get().getWorld()->getAnimation(victim))
        {
            float best = std::numeric_limits<float>::max();
            const auto consider = [&](const std::string& name, const osg::Matrixf& world, const osg::Vec3f& center) {
                if (name.find("weapon") != std::string::npos || name.find("shield") != std::string::npos
                    || name.find("arrow") != std::string::npos || name.find("camera") != std::string::npos)
                    return;
                const osg::Vec3f point = center * world;
                const float along = std::clamp((point - hitPosition) * direction, -10.f, 90.f);
                const float score = (point - (hitPosition + direction * along)).length2() + .04f * along * along;
                if (score >= best)
                    return;
                best = score;
                receipt.mBone = name;
                receipt.mLocalPoint = center;
                receipt.mLocalDirection = osg::Matrixf::transform3x3(direction, osg::Matrixf::inverse(world));
            };
            for (const auto& bone : animation->getSkinnedBones())
                consider(bone.mName, bone.mWorld, bone.mCenter);
            if (receipt.mBone.empty())
                for (const auto& piece : animation->getRigidPieces())
                    consider(piece.mName, piece.mWorld, piece.mBounds.center());
        }
        auto& pending = stats.getPendingProjectileHits();
        pending.push_back(std::move(receipt));
        if (pending.size() > 64)
            pending.pop_front();
        return hitBody;
    }

    void finishProjectileHit(const MWWorld::Ptr& victim, const ESM::RefId& ammo,
        const osg::Vec3f& hitPosition, bool killed)
    {
        if (!hasStats(victim))
            return;
        auto& stats = victim.getClass().getCreatureStats(victim);
        auto& pending = stats.getPendingProjectileHits();
        const auto found = std::find_if(pending.begin(), pending.end(), [&](const PendingProjectileHit& hit) {
            return hit.mAmmo == ammo && (hit.mHitPosition - hitPosition).length2() < 0.01f;
        });
        if (found == pending.end())
            return;
        PendingProjectileHit receipt = std::move(*found);
        pending.erase(found);
        if (!killed)
            return;
        pending.clear();
        // Guarantee that the fatal plain arrow is lootable, even if the ordinary recovery roll failed.
        if (receipt.mRecoverable && receipt.mCanStore && !receipt.mStored)
            embedProjectile(victim, receipt.mAmmo);
        stats.getFatalProjectile() = std::move(receipt);
    }

    void embedProjectile(const MWWorld::Ptr& victim, const ESM::RefId& ammo)
    {
        CreatureStats& stats = victim.getClass().getCreatureStats(victim);
        if (inInventory(stats))
            victim.getClass().getContainerStore(victim).add(ammo, 1);
        else
            ++stats.getEmbeddedAmmo()[ammo];
    }

    void showEmbeddedProjectile(const MWWorld::Ptr& victim, const MWWorld::Ptr& projectile,
        const osg::Vec3f& hitPosition, const osg::Vec3f& direction)
    {
        MWRender::Animation* animation = MWBase::Environment::get().getWorld()->getAnimation(victim);
        if (animation == nullptr || !hasStats(victim))
            return;
        const std::optional<MWRender::Animation::StuckProjectilePlacement> placement
            = animation->findStuckProjectilePlacement(
                projectile.getClass().getCorrectedModel(projectile), hitPosition, direction);
        if (!placement)
            return;
        std::vector<StuckProjectile>& shown = victim.getClass().getCreatureStats(victim).getStuckProjectiles();
        shown.push_back({ projectile.getCellRef().getRefId(), placement->mBone, placement->mOnBone });
        if (shown.size() > maxShown)
            shown.erase(shown.begin(), shown.end() - maxShown);
        showAll(victim, *animation);
    }

    void releaseEmbeddedProjectiles(const MWWorld::Ptr& actor)
    {
        if (!hasStats(actor))
            return;
        std::map<ESM::RefId, int> embedded;
        std::swap(embedded, actor.getClass().getCreatureStats(actor).getEmbeddedAmmo());
        for (const auto& [ammo, count] : embedded)
        {
            try
            {
                actor.getClass().getContainerStore(actor).add(ammo, count);
            }
            catch (const std::exception& e)
            {
                Log(Debug::Warning) << "Embedded projectile " << ammo << " lost: " << e.what();
            }
        }
    }

    void restoreStuckProjectiles(const MWWorld::Ptr& actor, MWRender::Animation& animation)
    {
        if (!hasStats(actor))
            return;
        CreatureStats& stats = actor.getClass().getCreatureStats(actor);
        // Died before being saved or unloaded, before its death was noticed: what is in it is its own now.
        if (inInventory(stats) && !stats.getEmbeddedAmmo().empty())
            releaseEmbeddedProjectiles(actor);
        if (stats.getStuckProjectiles().empty())
            return;
        showAll(actor, animation);
        match(actor, &animation);
    }

    void updateStuckProjectiles(const MWWorld::Ptr& actor)
    {
        if (!hasStats(actor))
            return;
        auto& stats = actor.getClass().getCreatureStats(actor);
        auto* animation = MWBase::Environment::get().getWorld()->getAnimation(actor);
        if (auto& fatal = stats.getFatalProjectile(); fatal && stats.isDead()
            && stats.isDeathAnimationFinished() && animation != nullptr)
        {
            // ctrl.update has already applied the corpse/ragdoll pose this frame.
            const auto receipt = std::move(*fatal);
            fatal.reset();
            try
            {
                MWWorld::ManualRef ref(*MWBase::Environment::get().getESMStore(), receipt.mAmmo);
                const auto model = ref.getPtr().getClass().getCorrectedModel(ref.getPtr());
                osg::Vec3f point = receipt.mHitPosition;
                osg::Vec3f flight = receipt.mDirection;
                if (const auto world = animation->getBoneWorldMatrix(receipt.mBone))
                {
                    point = receipt.mLocalPoint * *world;
                    flight = osg::Matrixf::transform3x3(receipt.mLocalDirection, *world);
                }
                flight.normalize();
                // For fatal limb hits on humanoids, show the recovered projectile in the torso.
                // All nonfatal and already-dead contact paths retain their original placement.
                std::string torsoBone;
                if (actor.getType() == ESM::NPC::sRecordId && isLimbBone(receipt.mBone))
                {
                    const auto bones = animation->getSkinnedBones();
                    for (const std::string_view landmark : { "bip01 spine1", "bip01 spine", "bip01 pelvis" })
                    {
                        const auto found = std::find_if(bones.begin(), bones.end(), [&](const auto& bone) {
                            return Misc::StringUtils::lowerCase(bone.mName) == landmark;
                        });
                        if (found == bones.end())
                            continue;
                        torsoBone = found->mName;
                        point = found->mCenter * found->mWorld;
                        break;
                    }
                }
                auto placement = animation->findStuckProjectilePlacement(model, point, flight, torsoBone);
                // A ragdoll can lie with its chest parallel to the incoming shot. Try local axes
                // only for redirected fatal hits; never attach an arrow without a traced surface.
                if (!placement && !torsoBone.empty())
                    if (const auto world = animation->getBoneWorldMatrix(torsoBone))
                        for (const auto& axis : { osg::X_AXIS, osg::Y_AXIS, osg::Z_AXIS })
                        {
                            placement = animation->findStuckProjectilePlacement(
                                model, point, osg::Matrixf::transform3x3(axis, *world), torsoBone);
                            if (placement)
                                break;
                        }
                if (placement)
                {
                    if (receipt.mRecoverable)
                    {
                        auto& shown = stats.getStuckProjectiles();
                        shown.push_back({ receipt.mAmmo, placement->mBone, placement->mOnBone });
                        if (shown.size() > maxShown)
                            shown.erase(shown.begin(), shown.end() - maxShown);
                        showAll(actor, *animation);
                    }
                    else
                        animation->attachStuckProjectile(model, *placement);
                }
                else
                    Log(Debug::Verbose) << "Fatal projectile: no visible corpse surface";
            }
            catch (const std::exception& e)
            {
                Log(Debug::Warning) << "Fatal projectile not shown: " << e.what();
            }
        }
        if (!stats.isDead())
            stats.getFatalProjectile().reset();
        if (!stats.getStuckProjectiles().empty())
            match(actor, animation);
    }
}
