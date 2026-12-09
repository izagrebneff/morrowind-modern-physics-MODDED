#ifndef GAME_MWWORLD_PLAYER_H
#define GAME_MWWORLD_PLAYER_H

#include <map>

#include "../mwworld/livecellref.hpp"

#include "../mwmechanics/drawstate.hpp"

#include <components/esm/attr.hpp>
#include <components/esm/refid.hpp>
#include <components/esm3/loadnpc.hpp>
#include <components/esm3/loadskil.hpp>

namespace ESM
{
    class ESMWriter;
    class ESMReader;
}

namespace Loading
{
    class Listener;
}

namespace MWWorld
{
    class CellStore;
    class ConstPtr;

    /// \brief NPC object representing the player and additional player data
    class Player
    {
        LiveCellRef<ESM::NPC> mPlayer;
        MWWorld::CellStore* mCellStore;
        ESM::RefId mSign;

        osg::Vec3f mLastKnownExteriorPosition;

        ESM::Position mMarkedPosition;
        // If no position was marked, this is nullptr
        CellStore* mMarkedCell;

        bool mTeleported;

        int mCurrentCrimeId; // the id assigned witnesses
        int mPaidCrimeId; // the last id paid off (0 bounty)

        typedef std::map<ESM::RefId, ESM::RefId> PreviousItems; // previous equipped items, needed for bound spells
        PreviousItems mPreviousItems;

        // Saved stats prior to becoming a werewolf
        std::map<ESM::RefId, float> mSaveSkills;
        std::map<ESM::RefId, float> mSaveAttributes;

        bool mJumping;

        // Transient mouse gesture, never serialized.
        int mDirectionalAttack = 0;
        bool mDirectionalHeld = false;
        bool mDirectionalCancelRequested = false;
        bool mDirectionalCancelled = false;
        float mDirectionalX = 0.f, mDirectionalY = 0.f, mDirectionalTime = 0.f;

    public:
        Player(const ESM::NPC* player);

        void saveStats();
        void restoreStats();
        void setWerewolfStats();

        // For mark/recall magic effects
        void markPosition(CellStore* markedCell, const ESM::Position& markedPosition);
        void getMarkedPosition(CellStore*& markedCell, ESM::Position& markedPosition) const;

        /// Interiors can not always be mapped to a world position. However
        /// world position is still required for divine / almsivi magic effects
        /// and the player arrow on the global map.
        void setLastKnownExteriorPosition(const osg::Vec3f& position) { mLastKnownExteriorPosition = position; }
        osg::Vec3f getLastKnownExteriorPosition() const { return mLastKnownExteriorPosition; }

        void set(const ESM::NPC* player);

        void setCell(MWWorld::CellStore* cellStore);

        MWWorld::Ptr getPlayer();
        MWWorld::ConstPtr getConstPlayer() const;

        void setBirthSign(const ESM::RefId& sign);
        const ESM::RefId& getBirthSign() const;

        void setDrawState(MWMechanics::DrawState state);
        MWMechanics::DrawState getDrawState(); /// \todo constness

        /// Activate the object under the crosshair, if any
        void activate();

        void beginDirectionalAttack() { mDirectionalCancelled = false; mDirectionalCancelRequested = false; mDirectionalHeld = true; mDirectionalAttack = 0; mDirectionalX = mDirectionalY = mDirectionalTime = 0.f; }
        void endDirectionalAttack() { mDirectionalHeld = false; mDirectionalAttack = 0; mDirectionalCancelled = false; }
        bool directionalCancelled() const { return mDirectionalCancelled; }
        bool directionalCancelPending() const { return mDirectionalCancelRequested; }
        void requestDirectionalCancel()
        {
            mDirectionalCancelRequested = true;
            mDirectionalCancelled = true;
            mDirectionalHeld = false;
            mDirectionalAttack = 0;
        }
        bool consumeDirectionalCancel()
        {
            const bool requested = mDirectionalCancelRequested;
            mDirectionalCancelRequested = false;
            return requested;
        }
        bool directionalHeld() const { return mDirectionalHeld; }
        int directionalAttack() const { return mDirectionalAttack; }
        void directionalMotion(float x, float y, int threshold, bool invert, bool invertHorizontal)
        {
            if (!mDirectionalHeld || mDirectionalAttack) return;
            mDirectionalX += invertHorizontal ? -x : x; mDirectionalY += invert ? -y : y;
            const float ax = mDirectionalX < 0 ? -mDirectionalX : mDirectionalX;
            const float ay = mDirectionalY < 0 ? -mDirectionalY : mDirectionalY;
            if (ax >= threshold || ay >= threshold)
                mDirectionalAttack = ax > ay ? (mDirectionalX < 0 ? 1 : 2) : (mDirectionalY < 0 ? 3 : 4);
        }
        void tickDirectionalAttack(float dt, float timeout)
        {
            if (mDirectionalHeld && !mDirectionalAttack && (mDirectionalTime += dt) >= timeout)
                mDirectionalAttack = 4;
        }

        void yaw(float yaw);
        void pitch(float pitch);
        void roll(float roll);

        bool wasTeleported() const;
        void setTeleported(bool teleported);

        void setJumping(bool jumping);
        bool getJumping() const;

        /// Checks all nearby actors to see if anyone has an aipackage against you
        bool isInCombat();

        bool enemiesNearby();

        void clear();

        void write(ESM::ESMWriter& writer, Loading::Listener& progress) const;

        bool readRecord(ESM::ESMReader& reader, uint32_t type);

        int getNewCrimeId(); // get new id for witnesses
        void recordCrimeId(); // record the paid crime id when bounty is 0
        int getCrimeId() const; // get the last paid crime id

        void setPreviousItem(const ESM::RefId& boundItemId, const ESM::RefId& previousItemId);
        ESM::RefId getPreviousItem(const ESM::RefId& boundItemId);
        void erasePreviousItem(const ESM::RefId& boundItemId);

        void setSelectedSpell(const ESM::RefId& spellId);

        void update();
    };
}
#endif
