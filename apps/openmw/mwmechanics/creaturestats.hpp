#ifndef GAME_MWMECHANICS_CREATURESTATS_H
#define GAME_MWMECHANICS_CREATURESTATS_H

#include <algorithm>
#include <deque>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <osg/Matrixf>
#include <osg/Vec3f>

#include "activespells.hpp"
#include "aisequence.hpp"
#include "aisetting.hpp"
#include "drawstate.hpp"
#include "magiceffects.hpp"
#include "spells.hpp"
#include "stat.hpp"
#include "stuckprojectiles.hpp"

#include <components/esm/attr.hpp>
#include <components/esm/refid.hpp>
#include <components/esm3/magiceffects.hpp>

namespace ESM
{
    struct CreatureStats;
}

namespace MWMechanics
{
    struct CorprusStats
    {
        static constexpr int sWorseningPeriod = 24;

        int mWorsenings[ESM::Attribute::Length];
        MWWorld::TimeStamp mNextWorsening;
    };

    // Runtime-only visual impact history. No gameplay damage or save-format changes.
    enum class VisualImpactSource { Other, Melee, Ranged };
    enum class VisualImpactKind { Unknown, Blunt, Cutting, Piercing, Projectile };

    VisualImpactKind classifyVisualImpact(const ESM::RefId& weapon, VisualImpactSource source);
    struct VisualImpact
    {
        ESM::RefId mWeapon;
        VisualImpactSource mSource;
        VisualImpactKind mKind;
        float mDamage;
        float mSwingSide;
        bool mFatal;
        std::optional<osg::Vec3f> mWorldPoint;
        std::string mBone;
        std::optional<osg::Vec3f> mBonePoint;
        int mAttackType = -1;
    };

    /// \brief Common creature stats
    ///
    ///
    class CreatureStats
    {
        std::map<ESM::RefId, AttributeValue> mAttributes;
        DynamicStat<float> mDynamic[3]; // health, magicka, fatigue
        DrawState mDrawState = DrawState::Nothing;
        Spells mSpells;
        ActiveSpells mActiveSpells;
        MagicEffects mMagicEffects;
        Stat<int> mAiSettings[4];
        AiSequence mAiSequence;
        bool mDead = false;
        bool mDeathAnimationFinished = false;
        bool mDied = false; // flag for OnDeath script function
        bool mMurdered = false;
        int mFriendlyHits = 0;
        bool mTalkedTo = false;
        bool mAlarmed = false;
        bool mAttacked = false;
        bool mKnockdown = false;
        bool mKnockdownOneFrame = false;
        bool mKnockdownOverOneFrame = false;
        bool mHitRecovery = false;
        bool mBlock = false;
        std::deque<VisualImpact> mVisualImpacts;
        std::uint64_t mVisualImpactRevision = 0;
        osg::Vec3f mDeathKick; // how the killing blow throws the body
        bool mMagicDeathKick = false; // transient; use a whole-body launch for fatal spells
        float mMeleeSwingSide = 0.f; // transient: -1 left, +1 right, 0 unknown
        // The Lua Hit event is queued: preserve one side PER queued melee
        // event, keyed by attacker, until damage is actually applied.
        std::deque<std::pair<ESM::RefNum, float>> mPendingMeleeSwingSides;
        std::vector<std::pair<std::string, osg::Matrixf>> mRagdollPose;
        std::vector<StuckProjectile> mStuckProjectiles;
        std::deque<PendingProjectileHit> mPendingProjectileHits;
        std::optional<PendingProjectileHit> mFatalProjectile;
        std::map<ESM::RefId, int> mEmbeddedAmmo;
        unsigned int mMovementFlags = 0;

        float mFallHeight = 0.f;

        ESM::RefId mLastHitObject; // The last object to hit this actor
        ESM::RefId mLastHitAttemptObject; // The last object to attempt to hit this actor

        // For merchants: the last time items were restocked and gold pool refilled.
        MWWorld::TimeStamp mLastRestock;

        // The pool of merchant gold (not in inventory)
        int mGoldPool = 0;

        // Stores an actor that attacked this actor. Only one is stored at a time, and it is not changed if a different
        // actor attacks. It is cleared when combat ends.
        ESM::RefNum mHitAttemptActor;

        // The difference between view direction and lower body direction.
        float mSideMovementAngle = 0;

        MWWorld::TimeStamp mTimeOfDeath;

    private:
        std::multimap<ESM::RefId, ESM::RefNum> mSummonedCreatures; // <Effect, Actor>

        float mAwarenessTimer = 0.f;
        int mAwarenessRoll = -1;

    protected:
        std::string mAttackType;
        int mLevel = 0;
        bool mAttackingOrSpell = false;

    private:
        // The index of the death animation that was played, or -1 if none played
        signed char mDeathAnimation = -1;

        bool mTeleported = false;

    public:
        CreatureStats();

        DrawState getDrawState() const;
        void setDrawState(DrawState state);

        void recalculateMagicka();

        float getFallHeight() const;
        void addToFallHeight(float height);

        /// Reset the fall height
        /// @return total fall height
        float land(bool isPlayer = false);

        const AttributeValue& getAttribute(ESM::RefId id) const;

        const DynamicStat<float>& getHealth() const;

        const DynamicStat<float>& getMagicka() const;

        const DynamicStat<float>& getFatigue() const;

        const DynamicStat<float>& getDynamic(int index) const;

        const Spells& getSpells() const;

        const ActiveSpells& getActiveSpells() const;

        const MagicEffects& getMagicEffects() const;

        bool getAttackingOrSpell() const { return mAttackingOrSpell; }
        std::string_view getAttackType() const { return mAttackType; }

        int getLevel() const;

        Spells& getSpells();

        ActiveSpells& getActiveSpells();

        MagicEffects& getMagicEffects();

        void setAttribute(ESM::RefId id, const AttributeValue& value);
        // Shortcut to set only the base
        void setAttribute(ESM::RefId id, float base);

        void setHealth(const DynamicStat<float>& value);

        void setMagicka(const DynamicStat<float>& value);

        void setFatigue(const DynamicStat<float>& value);

        void setDynamic(int index, const DynamicStat<float>& value);

        void setAttackingOrSpell(bool attackingOrSpell) { mAttackingOrSpell = attackingOrSpell; }

        void setAttackType(std::string_view attackType) { mAttackType = attackType; }

        void setLevel(int level);

        void setAiSetting(AiSetting index, Stat<int> value);
        void setAiSetting(AiSetting index, int base);
        Stat<int> getAiSetting(AiSetting index) const;

        const AiSequence& getAiSequence() const;

        AiSequence& getAiSequence();

        float getFatigueTerm() const;
        ///< Return effective fatigue

        bool isParalyzed() const;

        bool isDead() const;

        bool isDeathAnimationFinished() const;
        void setDeathAnimationFinished(bool finished);

        void notifyDied();

        bool hasDied() const;

        void clearHasDied();

        bool hasBeenMurdered() const;

        void clearHasBeenMurdered();

        void notifyMurder();

        void resurrect();

        bool hasCommonDisease() const;

        bool hasBlightDisease() const;

        int getFriendlyHits() const;
        ///< Number of friendly hits received.

        void friendlyHit();
        ///< Increase number of friendly hits by one.

        void resetFriendlyHits();

        bool hasTalkedToPlayer() const;
        ///< Has this creature talked with the player before?

        void talkedToPlayer();

        bool isAlarmed() const;
        void setAlarmed(bool alarmed);

        bool getAttacked() const;
        void setAttacked(bool attacked);

        float getEvasion() const;

        void setKnockedDown(bool value);
        /// Returns true for the entire duration of the actor being knocked down or knocked out,
        /// including transition animations (falling down & standing up)
        bool getKnockedDown() const;
        void setKnockedDownOneFrame(bool value);
        /// Returns true only for the first frame of the actor being knocked out; used for "onKnockedOut" command
        bool getKnockedDownOneFrame() const;
        void setKnockedDownOverOneFrame(bool value);
        /// Returns true for all but the first frame of being knocked out; used to know to not reset
        /// mKnockedDownOneFrame
        bool getKnockedDownOverOneFrame() const;
        void setHitRecovery(bool value);
        bool getHitRecovery() const;
        void setBlock(bool value);
        bool getBlock() const;

        // Keep a bounded, per-actor history; rendering will consume this in a later stage.
        void recordVisualImpact(const ESM::RefId& weapon, VisualImpactSource source,
            float damage, float swingSide, bool fatal)
        {
            if (!(damage >= 0.001f))
                return;
            constexpr size_t maxImpacts = 16;
            if (mVisualImpacts.size() >= maxImpacts)
                mVisualImpacts.pop_front();
            mVisualImpacts.push_back({weapon, source, classifyVisualImpact(weapon, source), std::min(damage, 10000.f),
                std::clamp(swingSide, -1.f, 1.f), fatal, std::nullopt, {}, std::nullopt, -1});
            ++mVisualImpactRevision;
        }
        const std::deque<VisualImpact>& getVisualImpacts() const { return mVisualImpacts; }
        std::uint64_t getVisualImpactRevision() const { return mVisualImpactRevision; }
        VisualImpact* getNewVisualImpact(std::uint64_t previous)
        {
            return previous != mVisualImpactRevision && !mVisualImpacts.empty() ? &mVisualImpacts.back() : nullptr;
        }
        void clearVisualImpacts()
        {
            mVisualImpacts.clear();
            ++mVisualImpactRevision;
        }

        /// How the killing blow throws the body (velocity change; not saved).
        void setDeathKick(const osg::Vec3f& kick, bool magic = false)
        {
            mDeathKick = kick;
            mMagicDeathKick = magic;
        }
        const osg::Vec3f& getDeathKick() const { return mDeathKick; }
        bool hasMagicDeathKick() const { return mMagicDeathKick; }

        /// Temporary direction of the current attacking animation, valid only
        /// while the synchronous melee-hit event is being dispatched.
        void setMeleeSwingSide(float side) { mMeleeSwingSide = std::clamp(side, -1.f, 1.f); }
        float getMeleeSwingSide() const { return mMeleeSwingSide; }

        void queueMeleeSwingSide(const ESM::RefNum& attackerId, float side)
        {
            // Bound history for hits prevented/consumed by Lua scripts.
            constexpr size_t maxPending = 16;
            if (mPendingMeleeSwingSides.size() >= maxPending)
                mPendingMeleeSwingSides.pop_front();
            mPendingMeleeSwingSides.emplace_back(attackerId, std::clamp(side, -1.f, 1.f));
        }

        float consumeMeleeSwingSide(const ESM::RefNum& attackerId)
        {
            const auto found = std::find_if(mPendingMeleeSwingSides.begin(), mPendingMeleeSwingSides.end(),
                [&](const auto& event) { return event.first == attackerId; });
            if (found == mPendingMeleeSwingSides.end())
                return 0.f;
            const float side = found->second;
            mPendingMeleeSwingSides.erase(found);
            return side;
        }

        /// Where a dead body's ragdoll bones lie (world matrices; so it lies the same after loading, or coming back
        /// to it). Parents first.
        void setRagdollPose(std::vector<std::pair<std::string, osg::Matrixf>>&& pose)
        {
            mRagdollPose = std::move(pose);
        }
        const std::vector<std::pair<std::string, osg::Matrixf>>& getRagdollPose() const { return mRagdollPose; }

        /// Projectiles shown stuck in the body, oldest first (see stuckprojectiles.hpp).
        std::vector<StuckProjectile>& getStuckProjectiles() { return mStuckProjectiles; }
        auto& getPendingProjectileHits() { return mPendingProjectileHits; }
        auto& getFatalProjectile() { return mFatalProjectile; }
        /// Projectiles stuck in it while alive, not yet in its inventory: ammo -> count.
        std::map<ESM::RefId, int>& getEmbeddedAmmo() { return mEmbeddedAmmo; }

        std::multimap<ESM::RefId, ESM::RefNum>& getSummonedCreatureMap(); // <Effect, summoned creature>

        enum Flag
        {
            Flag_ForceRun = 1,
            Flag_ForceSneak = 2,
            Flag_Run = 4,
            Flag_Sneak = 8,
            Flag_ForceJump = 16,
            Flag_ForceMoveJump = 32
        };
        enum Stance
        {
            Stance_Run,
            Stance_Sneak
        };

        bool getMovementFlag(Flag flag) const;
        void setMovementFlag(Flag flag, bool state);
        /// Like getMovementFlag, but also takes into account if the flag is Forced
        bool getStance(Stance flag) const;

        void setLastHitObject(const ESM::RefId& objectid);
        void clearLastHitObject();
        const ESM::RefId& getLastHitObject() const;
        void setLastHitAttemptObject(const ESM::RefId& objectid);
        void clearLastHitAttemptObject();
        const ESM::RefId& getLastHitAttemptObject() const;
        void setHitAttemptActor(ESM::RefNum actorId);
        ESM::RefNum getHitAttemptActor() const;

        void writeState(ESM::CreatureStats& state) const;

        void readState(const ESM::CreatureStats& state);

        void setLastRestockTime(MWWorld::TimeStamp tradeTime);
        MWWorld::TimeStamp getLastRestockTime() const;

        void setGoldPool(int pool);
        int getGoldPool() const;

        signed char getDeathAnimation() const; // -1 means not decided
        void setDeathAnimation(signed char index);

        MWWorld::TimeStamp getTimeOfDeath() const;

        float getSideMovementAngle() const { return mSideMovementAngle; }
        void setSideMovementAngle(float angle) { mSideMovementAngle = angle; }

        bool wasTeleported() const { return mTeleported; }
        void setTeleported(bool v) { mTeleported = v; }

        const std::map<ESM::RefId, AttributeValue>& getAttributes() const { return mAttributes; }

        void updateAwareness(float duration);
        int getAwarenessRoll();
    };
}

#endif
