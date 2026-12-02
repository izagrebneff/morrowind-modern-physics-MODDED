#include "npcanimation.hpp"
#include "decapitation.hpp"
#include "decapitationplane.hpp"
#include "limbsevering.hpp"
#include "bisection.hpp"
#include <chrono>
#include <mutex>
#include <tuple>
#include <osg/Texture2D>
#include <osg/Image>
#include <components/resource/imagemanager.hpp>
#include <components/sceneutil/texturetype.hpp>

#include <osg/Depth>
#include <osg/MatrixTransform>

#include <osgUtil/CullVisitor>
#include <osgUtil/RenderBin>

#include <components/debug/debuglog.hpp>

#include <components/misc/rng.hpp>

#include <components/misc/resourcehelpers.hpp>

#include <components/esm3/loadbody.hpp>
#include <components/esm3/loadmgef.hpp>
#include <components/esm3/loadrace.hpp>
#include <components/resource/resourcesystem.hpp>
#include <components/resource/scenemanager.hpp>
#include <components/sceneutil/depth.hpp>
#include <components/sceneutil/keyframe.hpp>
#include <components/sceneutil/lightcommon.hpp>
#include <components/sceneutil/textkeymap.hpp>
#include <components/sceneutil/userdata.hpp>
#include <components/sceneutil/visitor.hpp>
#include <components/settings/values.hpp>

#include <components/vfs/manager.hpp>

#include "../mwworld/class.hpp"
#include "../mwworld/esmstore.hpp"
#include "../mwworld/inventorystore.hpp"

#include "../mwmechanics/actorutil.hpp"
#include "../mwmechanics/npcstats.hpp"
#include "../mwmechanics/weapontype.hpp"

#include "../mwbase/environment.hpp"
#include "../mwbase/mechanicsmanager.hpp"
#include "../mwbase/soundmanager.hpp"
#include "../mwbase/world.hpp"

#include "actorutil.hpp"
#include "postprocessor.hpp"
#include "renderbin.hpp"
#include "renderingmanager.hpp"
#include "rotatecontroller.hpp"
#include "vismask.hpp"

namespace
{

    VFS::Path::Normalized getVampireHead(ESM::RefId race, bool female)
    {
        static std::map<std::pair<ESM::RefId, bool>, const ESM::BodyPart*> sVampireMapping;

        const std::pair<ESM::RefId, bool> key(race, female);
        const ESM::BodyPart* vampireHead = nullptr;

        if (const auto it = sVampireMapping.find(key); it == sVampireMapping.end())
        {
            const MWWorld::ESMStore& store = *MWBase::Environment::get().getESMStore();

            for (const ESM::BodyPart& bodyPart : store.get<ESM::BodyPart>())
            {
                if (!bodyPart.mData.mVampire)
                    continue;
                if (bodyPart.mData.mType != ESM::BodyPart::MT_Skin)
                    continue;
                if (bodyPart.mData.mPart != ESM::BodyPart::MP_Head)
                    continue;
                if (female != (bodyPart.mData.mFlags & ESM::BodyPart::BPF_Female))
                    continue;
                if (!(bodyPart.mRace == race))
                    continue;

                vampireHead = &bodyPart;
            }

            sVampireMapping.emplace_hint(it, key, vampireHead);
        }
        else
        {
            vampireHead = it->second;
        }

        if (vampireHead == nullptr)
            return {};

        return Misc::ResourceHelpers::correctMeshPath(vampireHead->mModel.getNormalized());
    }

}

namespace MWRender
{
    class HeadAnimationTime : public SceneUtil::ControllerSource
    {
    private:
        MWWorld::Ptr mReference;
        float mTalkStart;
        float mTalkStop;
        float mBlinkStart;
        float mBlinkStop;

        float mBlinkTimer;

        bool mEnabled;

        float mValue;

    private:
        void resetBlinkTimer();

    public:
        HeadAnimationTime(const MWWorld::Ptr& reference);

        void updatePtr(const MWWorld::Ptr& updated);

        void update(float dt);

        void setEnabled(bool enabled);

        void setTalkStart(float value);
        void setTalkStop(float value);
        void setBlinkStart(float value);
        void setBlinkStop(float value);

        float getValue(osg::NodeVisitor* nv) override;
    };

    // --------------------------------------------------------------------------------------------------------------

    HeadAnimationTime::HeadAnimationTime(const MWWorld::Ptr& reference)
        : mReference(reference)
        , mTalkStart(0)
        , mTalkStop(0)
        , mBlinkStart(0)
        , mBlinkStop(0)
        , mEnabled(true)
        , mValue(0)
    {
        resetBlinkTimer();
    }

    void HeadAnimationTime::updatePtr(const MWWorld::Ptr& updated)
    {
        mReference = updated;
    }

    void HeadAnimationTime::setEnabled(bool enabled)
    {
        mEnabled = enabled;
    }

    void HeadAnimationTime::resetBlinkTimer()
    {
        auto& prng = MWBase::Environment::get().getWorld()->getPrng();
        mBlinkTimer = -(2.0f + Misc::Rng::rollDice(6, prng));
    }

    void HeadAnimationTime::update(float dt)
    {
        if (!mEnabled)
            return;

        if (dt == 0.f)
            return;

        if (!MWBase::Environment::get().getSoundManager()->sayActive(mReference))
        {
            mBlinkTimer += dt;

            float duration = mBlinkStop - mBlinkStart;

            if (mBlinkTimer >= 0 && mBlinkTimer <= duration)
            {
                mValue = mBlinkStart + mBlinkTimer;
            }
            else
                mValue = mBlinkStop;

            if (mBlinkTimer > duration)
                resetBlinkTimer();
        }
        else
        {
            // FIXME: would be nice to hold on to the SoundPtr so we don't have to retrieve it every frame
            mValue = mTalkStart
                + (mTalkStop - mTalkStart)
                    * std::min(1.f,
                        MWBase::Environment::get().getSoundManager()->getSaySoundLoudness(mReference)
                            * 2); // Rescale a bit (most voices are not very loud)
        }
    }

    float HeadAnimationTime::getValue(osg::NodeVisitor*)
    {
        return mValue;
    }

    void HeadAnimationTime::setTalkStart(float value)
    {
        mTalkStart = value;
    }

    void HeadAnimationTime::setTalkStop(float value)
    {
        mTalkStop = value;
    }

    void HeadAnimationTime::setBlinkStart(float value)
    {
        mBlinkStart = value;
    }

    void HeadAnimationTime::setBlinkStop(float value)
    {
        mBlinkStop = value;
    }

    // ----------------------------------------------------

    NpcAnimation::NpcType NpcAnimation::getNpcType() const
    {
        const MWWorld::Class& cls = mPtr.getClass();
        // Dead vampires should typically stay vampires.
        if (mNpcType == Type_Vampire && cls.getNpcStats(mPtr).isDead() && !cls.getNpcStats(mPtr).isWerewolf())
            return mNpcType;
        return getNpcType(mPtr);
    }

    NpcAnimation::NpcType NpcAnimation::getNpcType(const MWWorld::Ptr& ptr)
    {
        const MWWorld::Class& cls = ptr.getClass();
        NpcAnimation::NpcType curType = Type_Normal;
        if (cls.getCreatureStats(ptr).getMagicEffects().getOrDefault(ESM::MagicEffect::Vampirism).getMagnitude() > 0)
            curType = Type_Vampire;
        if (cls.getNpcStats(ptr).isWerewolf())
            curType = Type_Werewolf;

        return curType;
    }

    static const inline NpcAnimation::PartBoneMap createPartListMap()
    {
        return { { ESM::PRT_Head, "Head" },
            { ESM::PRT_Hair, "Head" }, // note it uses "Head" as attach bone, but "Hair" as filter
            { ESM::PRT_Neck, "Neck" }, { ESM::PRT_Cuirass, "Chest" }, { ESM::PRT_Groin, "Groin" },
            { ESM::PRT_Skirt, "Groin" }, { ESM::PRT_RHand, "Right Hand" }, { ESM::PRT_LHand, "Left Hand" },
            { ESM::PRT_RWrist, "Right Wrist" }, { ESM::PRT_LWrist, "Left Wrist" }, { ESM::PRT_Shield, "Shield Bone" },
            { ESM::PRT_RForearm, "Right Forearm" }, { ESM::PRT_LForearm, "Left Forearm" },
            { ESM::PRT_RUpperarm, "Right Upper Arm" }, { ESM::PRT_LUpperarm, "Left Upper Arm" },
            { ESM::PRT_RFoot, "Right Foot" }, { ESM::PRT_LFoot, "Left Foot" }, { ESM::PRT_RAnkle, "Right Ankle" },
            { ESM::PRT_LAnkle, "Left Ankle" }, { ESM::PRT_RKnee, "Right Knee" }, { ESM::PRT_LKnee, "Left Knee" },
            { ESM::PRT_RLeg, "Right Upper Leg" }, { ESM::PRT_LLeg, "Left Upper Leg" },
            { ESM::PRT_RPauldron, "Right Clavicle" }, { ESM::PRT_LPauldron, "Left Clavicle" },
            { ESM::PRT_Weapon, "Weapon Bone" }, // Fallback. The real node name depends on the current weapon type.
            { ESM::PRT_Tail, "Tail" } };
    }
    const NpcAnimation::PartBoneMap NpcAnimation::sPartList = createPartListMap();

    NpcAnimation::~NpcAnimation()
    {
        mLimbSevering.reset();
        mBisection.reset();
        mDecapitation.reset();
        mAmmunition.reset();
    }

    NpcAnimation::NpcAnimation(const MWWorld::Ptr& ptr, osg::ref_ptr<osg::Group> parentNode,
        Resource::ResourceSystem* resourceSystem, bool disableSounds, ViewMode viewMode, float firstPersonFieldOfView)
        : ActorAnimation(ptr, std::move(parentNode), resourceSystem)
        , mViewMode(viewMode)
        , mShowWeapons(false)
        , mShowCarriedLeft(true)
        , mNpcType(getNpcType(ptr))
        , mFirstPersonFieldOfView(firstPersonFieldOfView)
        , mSoundsDisabled(disableSounds)
        , mAccurateAiming(false)
        , mAimingFactor(0.f)
    {
        mNpc = mPtr.get<ESM::NPC>()->mBase;

        mHeadAnimationTime = std::make_shared<HeadAnimationTime>(mPtr);
        mWeaponAnimationTime = std::make_shared<WeaponAnimationTime>(this);

        for (size_t i = 0; i < ESM::PRT_Count; i++)
        {
            mPartslots[i] = -1; // each slot is empty
            mPartPriorities[i] = 0;
        }

        std::fill(mSounds.begin(), mSounds.end(), nullptr);

        updateNpcBase();
    }

    void NpcAnimation::setViewMode(NpcAnimation::ViewMode viewMode)
    {
        assert(viewMode != VM_HeadOnly);
        if (mViewMode == viewMode)
            return;
        // FIXME: sheathing state must be consistent if the third person skeleton doesn't have the necessary node, but
        // third person skeleton is unavailable in first person view. This is a hack to avoid cosmetic issues.
        bool viewChange = mViewMode == VM_FirstPerson || viewMode == VM_FirstPerson;
        mViewMode = viewMode;
        MWBase::Environment::get().getWorld()->scaleObject(
            mPtr, mPtr.getCellRef().getScale(), true); // apply race height after view change

        mAmmunition.reset();
        rebuild();
        setRenderBin();

        if (viewChange && Settings::game().mShieldSheathing)
        {
            ESM::RefId weaponTypeId;
            MWMechanics::getActiveWeapon(mPtr, &weaponTypeId);
            showCarriedLeft(updateCarriedLeftVisible(weaponTypeId));
        }
    }

    /// @brief A RenderBin callback to clear the depth buffer before rendering.
    /// Switches depth attachments to a proxy renderbuffer, reattaches original depth then redraws first person root.
    /// This gives a complete depth buffer which can be used for postprocessing, buffer resolves as if depth was never
    /// cleared.
    class DepthClearCallback : public osgUtil::RenderBin::DrawCallback
    {
    public:
        DepthClearCallback()
        {
            mDepth = new SceneUtil::AutoDepth;
            mDepth->setWriteMask(true);

            mStateSet = new osg::StateSet;
            mStateSet->setAttributeAndModes(new osg::ColorMask(false, false, false, false), osg::StateAttribute::ON);
        }

        void drawImplementation(
            osgUtil::RenderBin* bin, osg::RenderInfo& renderInfo, osgUtil::RenderLeaf*& previous) override
        {
            osg::State* state = renderInfo.getState();

            PostProcessor* postProcessor = static_cast<PostProcessor*>(renderInfo.getCurrentCamera()->getUserData());

            state->applyAttribute(mDepth);

            unsigned int frameId = state->getFrameStamp()->getFrameNumber() % 2;

            postProcessor->getFbo(PostProcessor::FBO_FirstPerson, frameId)->apply(*state);
            glClear(GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
            // color accumulation pass
            bin->drawImplementation(renderInfo, previous);

            auto primaryFBO = postProcessor->getPrimaryFbo(frameId);
            primaryFBO->apply(*state);

            postProcessor->getFbo(PostProcessor::FBO_OpaqueDepth, frameId)->apply(*state);

            // depth accumulation pass
            osg::ref_ptr<osg::StateSet> restore = bin->getStateSet();
            bin->setStateSet(mStateSet);
            bin->drawImplementation(renderInfo, previous);
            bin->setStateSet(restore);

            primaryFBO->apply(*state);

            state->checkGLErrors("after DepthClearCallback::drawImplementation");
        }

        osg::ref_ptr<osg::Depth> mDepth;
        osg::ref_ptr<osg::StateSet> mStateSet;
    };

    // For paired first-person animations, use the world depth buffer rather than
    // the isolated weapon depth buffer. Keep the opaque-depth pass for effects.
    class WorldDepthCallback : public osgUtil::RenderBin::DrawCallback
    {
    public:
        WorldDepthCallback()
        {
            mDepth = new SceneUtil::AutoDepth;
            mDepth->setWriteMask(true);
            mStateSet = new osg::StateSet;
            mStateSet->setAttributeAndModes(new osg::ColorMask(false, false, false, false), osg::StateAttribute::ON);
        }

        void drawImplementation(
            osgUtil::RenderBin* bin, osg::RenderInfo& renderInfo, osgUtil::RenderLeaf*& previous) override
        {
            osg::State* state = renderInfo.getState();
            auto* postProcessor = static_cast<PostProcessor*>(renderInfo.getCurrentCamera()->getUserData());
            const unsigned int frameId = state->getFrameStamp()->getFrameNumber() % 2;
            auto primaryFBO = postProcessor->getPrimaryFbo(frameId);
            primaryFBO->apply(*state);
            state->applyAttribute(mDepth);
            bin->drawImplementation(renderInfo, previous);

            postProcessor->getFbo(PostProcessor::FBO_OpaqueDepth, frameId)->apply(*state);
            osg::ref_ptr<osg::StateSet> restore = bin->getStateSet();
            bin->setStateSet(mStateSet);
            bin->drawImplementation(renderInfo, previous);
            bin->setStateSet(restore);
            primaryFBO->apply(*state);
            state->checkGLErrors("after WorldDepthCallback::drawImplementation");
        }

    private:
        osg::ref_ptr<osg::Depth> mDepth;
        osg::ref_ptr<osg::StateSet> mStateSet;
    };

    /// Overrides Field of View to given value for rendering the subgraph.
    /// Must be added as cull callback.
    class OverrideFieldOfViewCallback : public osg::NodeCallback
    {
    public:
        OverrideFieldOfViewCallback(float fov, RenderingManager* renderingManager)
            : mFov(fov)
            , mRenderingManager(renderingManager)
        {
        }

        void operator()(osg::Node* node, osg::NodeVisitor* nv) override
        {
            // The bin is selected on the update thread from the active animation.
            // With world depth, the weapon must share the scene projection.
            if (node->getStateSet() && node->getStateSet()->getBinName() == "BrutalWorldDepth")
            {
                traverse(node, nv);
                return;
            }
            osgUtil::CullVisitor* cv = static_cast<osgUtil::CullVisitor*>(nv);
            float fov, aspect, zNear, zFar;
            if (cv->getProjectionMatrix()->getPerspective(fov, aspect, zNear, zFar) && std::abs(fov - mFov) > 0.001)
            {
                fov = mFov;
                osg::ref_ptr<osg::RefMatrix> newProjectionMatrix = new osg::RefMatrix();
                newProjectionMatrix->makePerspective(fov, aspect, zNear, zFar);

                osg::Vec2f offset = mRenderingManager->getProjectionOffset();

                double offsetX = (offset.x() / cv->getViewport()->width()) * 2.0;
                double offsetY = (offset.y() / cv->getViewport()->height()) * 2.0;

                const osg::Matrix translation = osg::Matrix::translate(offsetX, offsetY, 0.0);
                newProjectionMatrix->postMult(translation);

                osg::ref_ptr<osg::RefMatrix> invertedOldMatrix = cv->getProjectionMatrix();
                invertedOldMatrix = new osg::RefMatrix(osg::RefMatrix::inverse(*invertedOldMatrix));
                osg::ref_ptr<osg::RefMatrix> viewMatrix = new osg::RefMatrix(*cv->getModelViewMatrix());
                viewMatrix->postMult(*newProjectionMatrix);
                viewMatrix->postMult(*invertedOldMatrix);
                cv->pushModelViewMatrix(viewMatrix, osg::Transform::ReferenceFrame::ABSOLUTE_RF);
                traverse(node, nv);
                cv->popModelViewMatrix();
            }
            else
                traverse(node, nv);
        }

    private:
        float mFov;
        RenderingManager* mRenderingManager;
    };

    void NpcAnimation::setRenderBin()
    {
        if (mViewMode == VM_FirstPerson)
        {
            [[maybe_unused]] static const bool prototypeAdded = [&] {
                osg::ref_ptr<osgUtil::RenderBin> depthClearBin(new osgUtil::RenderBin);
                depthClearBin->setDrawCallback(new DepthClearCallback());
                osgUtil::RenderBin::addRenderBinPrototype("DepthClear", depthClearBin);
                osg::ref_ptr<osgUtil::RenderBin> worldDepthBin(new osgUtil::RenderBin);
                worldDepthBin->setDrawCallback(new WorldDepthCallback());
                osgUtil::RenderBin::addRenderBinPrototype("BrutalWorldDepth", worldDepthBin);
                return true;
            }();
            const bool paired = isPlaying("brutal_backstab_in") || isPlaying("brutal_backstab_out")
                || isPlaying("brutal_backstab_idle") || isPlaying("brutal_backstab_cancel")
                || isPlaying("brutal_impale_sword") || isPlaying("brutal_impale_shield")
                || isPlaying("brutal_impale_twohand");
            auto* stateset = mObjectRoot->getOrCreateStateSet();
            const char* binName = paired ? "BrutalWorldDepth" : "DepthClear";
            if (stateset->getBinName() != binName || stateset->getBinNumber() != RenderBin_FirstPerson)
                stateset->setRenderBinDetails(
                    RenderBin_FirstPerson, binName, osg::StateSet::OVERRIDE_RENDERBIN_DETAILS);
        }
        else if (osg::StateSet* stateset = mObjectRoot->getStateSet())
            stateset->setRenderBinToInherit();
    }

    bool NpcAnimation::rebuildSeveredLimbs(unsigned mask)
    {
        const auto started = std::chrono::steady_clock::now();
        mLimbSeveringFailure = 1;
        if (!mask || (mask & ~15u) || mDecapitation || mBisection || mPtr == MWMechanics::getPlayer()
            || mNpcType == Type_Werewolf || mViewMode != VM_Normal) return false;
        const auto& nodes = getNodeMap();
        using WeakBoneMap = std::unordered_map<std::string, osg::observer_ptr<osg::MatrixTransform>,
            Misc::StringUtils::CiHash, Misc::StringUtils::CiEqual>;
        auto liveNodes = std::make_shared<WeakBoneMap>();
        for (const auto& [name, node] : nodes) liveNodes->emplace(name, node.get());
        const LimbSeveringGeometry::BoneWorld liveBones = [liveNodes](std::string_view name) -> std::optional<osg::Matrixf> {
            const auto found = liveNodes->find(std::string(name));
            osg::ref_ptr<osg::MatrixTransform> node;
            if (found == liveNodes->end() || !found->second.lock(node)) return {};
            const auto paths = node->getParentalNodePaths();
            if (paths.empty()) return {};
            return osg::computeLocalToWorld(paths.front());
        };
        const auto descendant = [&](std::string_view name, std::string_view ancestor) {
            const auto found = nodes.find(std::string(name));
            if (found == nodes.end()) return false;
            const auto paths = found->second->getParentalNodePaths();
            if (paths.empty()) return false;
            return std::any_of(paths.front().begin(), paths.front().end(), [&](const auto* node) {
                return Misc::StringUtils::ciEqual(node->getName(), ancestor);
            });
        };
        std::vector<LimbSeveringGeometry::Cut> cuts;
        std::vector<std::string> nextBones;
        for (const auto& [bit, name, parent, child, next] : {
                 std::tuple{ 1u, "leftLeg", "Bip01 L Thigh", "Bip01 L Calf", "Bip01 L Foot" },
                 std::tuple{ 2u, "rightLeg", "Bip01 R Thigh", "Bip01 R Calf", "Bip01 R Foot" },
                 std::tuple{ 4u, "leftArm", "Bip01 L Clavicle", "Bip01 L UpperArm", "Bip01 L Forearm" },
                 std::tuple{ 8u, "rightArm", "Bip01 R Clavicle", "Bip01 R UpperArm", "Bip01 R Forearm" } })
            if (mask & bit)
            {
                if (!liveBones(parent) || !liveBones(child) || !liveBones(next)) return false;
                LimbSeveringGeometry::Cut cut;
                cut.bit = bit; cut.name = name; cut.parent = parent; cut.child = child;
                cuts.push_back(std::move(cut));
                nextBones.emplace_back(next);
            }
        const LimbSeveringGeometry::BoneRegion boneRegion = [&](std::string_view name) {
            for (unsigned i = 0; i < cuts.size(); ++i)
                if (descendant(name, cuts[i].child)) return i + 1;
            return 0u;
        };
        const LimbSeveringGeometry::BoneTargets boneTargets = [&](std::string_view name) {
            unsigned targets = 0;
            for (const auto& cut : cuts) if (descendant(name, cut.parent)) targets |= cut.bit;
            return targets;
        };
        const LimbSeveringGeometry::BoneTargets distalTargets = [&](std::string_view name) {
            unsigned targets = 0;
            for (const auto& cut : cuts)
                if (!Misc::StringUtils::ciEqual(name, cut.child) && descendant(name, cut.child)) targets |= cut.bit;
            return targets;
        };
        // Reconstruct each original joint while rebuilding equipment on an already
        // detached ragdoll. Replacement coordinates are then attached to the live
        // fragment bone, so there is no teleport or double application of its pose.
        const LimbSeveringGeometry::BoneWorld posedBones = [&](std::string_view name) -> std::optional<osg::Matrixf> {
            auto result = liveBones(name);
            if (result && mLimbSevering)
                for (const auto& previous : mLimbSevering->cuts)
                    if (descendant(name, previous.child))
                    {
                        const auto actual = liveBones(previous.child), parent = liveBones(previous.parent);
                        if (actual && parent)
                            *result *= osg::Matrixf::inverse(*actual) * previous.childInParent * *parent;
                        break;
                    }
            return result;
        };
        for (std::size_t i = 0; i < cuts.size(); ++i)
        {
            auto& cut = cuts[i];
            cut.parentWorld = *posedBones(cut.parent);
            cut.childWorld = *posedBones(cut.child);
            cut.normal = posedBones(nextBones[i])->getTrans() - cut.childWorld.getTrans();
            cut.length = cut.normal.normalize();
            if (cut.length < .1f) return false;
            // The cut lies just inside the calf/upper arm. This includes modular
            // skin and armor whose proximal end is exactly on the joint seam.
            cut.distance = std::clamp(cut.length * .075f, .75f, 2.5f);
            if (mLimbSevering)
                for (const auto& previous : mLimbSevering->cuts)
                    if (previous.bit == cut.bit) cut.distance = previous.distance;
            cut.center = cut.childWorld.getTrans() + cut.normal * cut.distance;
        }
        try
        {
            mLimbSeveringFailure = 2;
            std::vector<DecapitationGeometry::Snapshot> snapshots;
            std::array<bool, ESM::PRT_Count> replaced{};
            for (int part = 0; part < ESM::PRT_Count; ++part)
            {
                if (!mObjectParts[part] || part == ESM::PRT_Head || part == ESM::PRT_Hair
                    || part == ESM::PRT_Shield || part == ESM::PRT_Weapon) continue;
                const bool skirt = part == ESM::PRT_Skirt
                    || mPartslots[part] == MWWorld::InventoryStore::Slot_Skirt;
                bool relevant = skirt;
                // A rigged full-body garment can live in any part slot. Inspect
                // its actual bones so that no skin bridge survives the cut.
                DecapitationGeometry::RetainedRigVisitor retained;
                retained.setNodeMaskOverride(~0u);
                retained.snapshot(mObjectParts[part]->getNode());
                for (const auto& [rig, path] : retained.rigs)
                    for (const auto& name : rig->getInfluencingBoneNames())
                        if (boneTargets(name) && !rig->getVerticesInfluencedBy(name).empty()) relevant = true;
                const auto paths = mObjectParts[part]->getNode()->getParentalNodePaths();
                if (!paths.empty())
                    for (const auto* node : paths.front()) if (boneTargets(node->getName())) relevant = true;
                if (!relevant) continue;
                const std::size_t first = snapshots.size();
                DecapitationGeometry::SnapshotVisitor visitor(snapshots, posedBones, osg::Matrixf::identity(), false);
                visitor.snapshot(mObjectParts[part]->getNode());
                if (visitor.failed) return false;
                for (std::size_t i = first; i < snapshots.size(); ++i)
                {
                    auto& snapshot = snapshots[i];
                    snapshot.pelvisGarment = snapshot.pelvisGarment || skirt;
                    if (dynamic_cast<SceneUtil::RigGeometry*>(snapshot.sourceDrawable.get())) continue;
                    for (auto node = snapshot.sourcePath.rbegin(); node != snapshot.sourcePath.rend(); ++node)
                        if (const auto actual = liveBones((*node)->getName()))
                        {
                            const auto posed = posedBones((*node)->getName());
                            const auto correction = osg::Matrixf::inverse(*actual) * *posed;
                            for (auto& p : *static_cast<osg::Vec3Array*>(snapshot.geometry->getVertexArray())) p = p * correction;
                            if (auto* normals = dynamic_cast<osg::Vec3Array*>(snapshot.geometry->getNormalArray()))
                                for (auto& n : *normals) n = osg::Matrixf::transform3x3(n, correction);
                            if (auto* tangents = dynamic_cast<osg::Vec4Array*>(snapshot.geometry->getTexCoordArray(7)))
                                for (auto& t : *tangents) t = osg::Vec4f(osg::Matrixf::transform3x3(
                                    osg::Vec3f(t.x(), t.y(), t.z()), correction), t.w());
                            break;
                        }
                }
                replaced[part] = snapshots.size() > first;
            }
            if (!prewarmDecapitationMaterial()) { mLimbSeveringFailure = 11; return false; }
            auto prepared = std::make_unique<LimbSeveringGeometry>();
            if (!prepared->build(snapshots, cuts, posedBones, liveBones, boneRegion, boneTargets, distalTargets,
                    mDecapitationCapState, mDecapitationHeadCapState))
            {
                mLimbSeveringFailure = prepared->failure;
                Log(Debug::Warning) << "Procedural limb separation unavailable, stage " << mLimbSeveringFailure;
                return false;
            }
            for (const auto& region : prepared->regions) mResourceSystem->getSceneManager()->recreateShaders(region);
            for (const auto& cut : prepared->cuts)
                for (const auto& cap : cut.caps) mResourceSystem->getSceneManager()->recreateShaders(cap);
            prepared->prepareDrawBuffers();
            // Stage every attachment while hidden. Allocation or attachment
            // failure destroys only this candidate; the old visible state remains.
            for (const auto& anchor : prepared->anchors) if (nodes.find(anchor) == nodes.end()) return false;
            for (const auto& cut : prepared->cuts)
                if (nodes.find(cut.parent) == nodes.end() || nodes.find(cut.child) == nodes.end()) return false;
            for (int part = 0; part < ESM::PRT_Count; ++part)
                if (replaced[part] && mObjectParts[part])
                    prepared->originals.emplace_back(mObjectParts[part]->getNode(), 0);
            for (std::size_t i = 0; i < prepared->regions.size(); ++i)
            {
                prepared->regions[i]->setNodeMask(0);
                if (!nodes.at(prepared->anchors[i])->addChild(prepared->regions[i])) return false;
            }
            for (const auto& cut : prepared->cuts)
            {
                cut.caps[0]->setNodeMask(0); cut.caps[1]->setNodeMask(0);
                if (!nodes.at(cut.parent)->addChild(cut.caps[0])
                    || !nodes.at(cut.child)->addChild(cut.caps[1])) return false;
            }
            if (mLimbSevering) mLimbSevering->restore();
            for (auto& [node, oldMask] : prepared->originals)
            {
                oldMask = node->getNodeMask();
                node->setNodeMask(0);
            }
            for (const auto& region : prepared->regions) region->setNodeMask(~0u);
            for (const auto& cut : prepared->cuts)
                for (const auto& cap : cut.caps) cap->setNodeMask(~0u);
            prepared->committed = true;
            prepared->preparationMilliseconds = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - started).count();
            mLimbReplacedParts = replaced;
            mLimbSevering = std::move(prepared);
            mLimbSeveringFailure = 0;
            return true;
        }
        catch (const std::exception& error)
        {
            Log(Debug::Warning) << "Procedural limb separation rejected: " << error.what();
            return false;
        }
    }


    bool NpcAnimation::rebuildSeveredTorso()
    {
        const auto started = std::chrono::steady_clock::now();
        mBisectionFailure = 1;
        if (mDecapitation || mLimbSevering || mPtr == MWMechanics::getPlayer()
            || mNpcType == Type_Werewolf || mViewMode != VM_Normal)
            return false;
        const auto pelvis = getBoneWorldMatrix("Bip01 Pelvis"), actualSpine = getBoneWorldMatrix("Bip01 Spine1"),
            actualNeck = getBoneWorldMatrix("Bip01 Neck");
        const auto& nodes = getNodeMap();
        const auto lowerNode = nodes.find("Bip01 Pelvis"), upperNode = nodes.find("Bip01 Spine1");
        if (!pelvis || !actualSpine || !actualNeck || lowerNode == nodes.end() || upperNode == nodes.end())
            return false;
        const osg::Matrixf spine = mBisection ? mBisection->spineInPelvis * *pelvis : *actualSpine;
        const osg::Matrixf correction = osg::Matrixf::inverse(*actualSpine) * spine;
        osg::Vec3f axis = ((*actualNeck) * correction).getTrans() - pelvis->getTrans();
        if (axis.normalize() < .1f) return false;
        using WeakBoneMap = std::unordered_map<std::string, osg::observer_ptr<osg::MatrixTransform>,
            Misc::StringUtils::CiHash, Misc::StringUtils::CiEqual>;
        auto liveNodes = std::make_shared<WeakBoneMap>();
        for (const auto& [name, node] : nodes) liveNodes->emplace(name, node.get());
        // Cull may outlive the animation owner while the renderer releases the
        // previous frame. Never retain a callback into a raw NpcAnimation here.
        const BisectionGeometry::BoneWorld liveBoneWorld = [liveNodes](std::string_view name) -> std::optional<osg::Matrixf> {
            const auto found = liveNodes->find(std::string(name));
            osg::ref_ptr<osg::MatrixTransform> node;
            if (found == liveNodes->end() || !found->second.lock(node)) return {};
            const auto paths = node->getParentalNodePaths();
            if (paths.empty()) return {};
            return osg::computeLocalToWorld(paths.front());
        };
        const BisectionGeometry::BoneSide boneSide = [&](std::string_view name) {
            const auto found = nodes.find(std::string(name));
            if (found == nodes.end()) return -1;
            const auto paths = found->second->getParentalNodePaths();
            if (paths.empty()) return -1;
            for (const auto* node : paths.front())
                if (Misc::StringUtils::ciEqual(node->getName(), "Bip01 Spine1")) return 1;
            return 0;
        };
        const BisectionGeometry::BoneWorld boneWorld = [&](std::string_view name) -> std::optional<osg::Matrixf> {
            auto matrix = liveBoneWorld(name);
            if (matrix && boneSide(name) == 1) *matrix *= correction;
            return matrix;
        };
        const BisectionGeometry::LimbSide limbSide = [&](std::string_view name) {
            const auto found = nodes.find(std::string(name));
            if (found == nodes.end()) return -1;
            const auto paths = found->second->getParentalNodePaths();
            if (paths.empty()) return -1;
            for (const auto* node : paths.front())
            {
                for (const auto* upper : { "Bip01 L Clavicle", "Bip01 R Clavicle", "Bip01 L UpperArm",
                         "Bip01 R UpperArm", "Bip01 Neck" })
                    if (Misc::StringUtils::ciEqual(node->getName(), upper)) return 1;
                for (const auto* lower : { "Bip01 L Thigh", "Bip01 R Thigh", "Bip01 Tail" })
                    if (Misc::StringUtils::ciEqual(node->getName(), lower)) return 0;
            }
            return -1;
        };
        try
        {
            mBisectionFailure = 2;
            std::vector<DecapitationGeometry::Snapshot> snapshots;
            // A custom full-body mesh installed in an extremity slot must not
            // remain as an uncut skin bridge. Ordinary modular limbs stay on
            // their existing bone branch and do not enter the clipping path.
            std::array<bool, ESM::PRT_Count> waistParts{};
            waistParts[ESM::PRT_Cuirass] = waistParts[ESM::PRT_Groin] = waistParts[ESM::PRT_Skirt] = true;
            for (int part = 0; part < ESM::PRT_Count; ++part)
                if (mPartslots[part] == MWWorld::InventoryStore::Slot_Skirt) waistParts[part] = true;
            for (int part = 0; part < ESM::PRT_Count; ++part)
                if (!waistParts[part]
                    && mObjectParts[part])
                {
                    DecapitationGeometry::RetainedRigVisitor retained;
                    retained.snapshot(mObjectParts[part]->getNode());
                    for (const auto& [rig, path] : retained.rigs)
                    {
                        unsigned branches = 0;
                        for (const auto& name : rig->getInfluencingBoneNames())
                            if (!rig->getVerticesInfluencedBy(name).empty())
                            {
                                const int side = boneSide(name);
                                if (side < 0) { mBisectionFailure = 13; return false; }
                                branches |= 1u << side;
                            }
                        if (branches == 3) waistParts[part] = true;
                    }
                }
            for (int part = 0; part < ESM::PRT_Count; ++part)
                if (waistParts[part] && mObjectParts[part])
                {
                    DecapitationGeometry::SnapshotVisitor visitor(snapshots, boneWorld, osg::Matrixf::identity(), false);
                    const std::size_t first = snapshots.size();
                    visitor.snapshot(mObjectParts[part]->getNode());
                    if (visitor.failed) return false;
                    for (std::size_t i = first; i < snapshots.size(); ++i)
                    {
                        auto& snapshot = snapshots[i];
                        snapshot.pelvisGarment = snapshot.pelvisGarment || part == ESM::PRT_Skirt
                            || mPartslots[part] == MWWorld::InventoryStore::Slot_Skirt;
                        if (dynamic_cast<SceneUtil::RigGeometry*>(snapshot.sourceDrawable.get())) continue;
                        const bool upper = std::any_of(snapshot.sourcePath.begin(), snapshot.sourcePath.end(),
                            [](const auto* node) { return Misc::StringUtils::ciEqual(node->getName(), "Bip01 Spine1"); });
                        if (!upper) continue;
                        for (auto& p : *static_cast<osg::Vec3Array*>(snapshot.geometry->getVertexArray())) p = p * correction;
                        if (auto* normals = dynamic_cast<osg::Vec3Array*>(snapshot.geometry->getNormalArray()))
                            for (auto& n : *normals) n = osg::Matrixf::transform3x3(n, correction);
                        if (auto* tangents = dynamic_cast<osg::Vec4Array*>(snapshot.geometry->getTexCoordArray(7)))
                            for (auto& t : *tangents) t = osg::Vec4f(osg::Matrixf::transform3x3(
                                osg::Vec3f(t.x(), t.y(), t.z()), correction), t.w());
                    }
                }
            if (!prewarmDecapitationMaterial()) { mBisectionFailure = 11; return false; }
            std::unique_ptr<BisectionGeometry> prepared;
            // Strict intersections can coincide with a source seam or vertex.
            // Search only inside a narrow anatomical band around the waist joint.
            for (float offset : { 0.f, .125f, -.125f, .5f, -.5f, 1.f, -1.f, 2.f, -2.f })
            {
                auto candidate = std::make_unique<BisectionGeometry>();
                if (candidate->build(snapshots, boneWorld, liveBoneWorld, boneSide, limbSide, *pelvis, spine, axis,
                        offset, mDecapitationCapState, mDecapitationHeadCapState))
                { prepared = std::move(candidate); break; }
                mBisectionFailure = candidate->failure;
            }
            if (!prepared)
            {
                Log(Debug::Warning) << "Procedural waist separation unavailable, stage " << mBisectionFailure;
                return false;
            }
            mResourceSystem->getSceneManager()->recreateShaders(prepared->lower);
            mResourceSystem->getSceneManager()->recreateShaders(prepared->upper);
            prepared->prepareDrawBuffers();
            // Geometry, contours, materials, and both draw buffers are ready.
            // This is the only mutation of the actor's visible source graph.
            if (mBisection) mBisection->restore();
            for (int part = 0; part < ESM::PRT_Count; ++part)
                if (waistParts[part] && mObjectParts[part])
                {
                    auto node = mObjectParts[part]->getNode();
                    prepared->originals.emplace_back(node, node->getNodeMask());
                }
            for (const auto& [node, mask] : prepared->originals) node->setNodeMask(0);
            lowerNode->second->addChild(prepared->lower);
            upperNode->second->addChild(prepared->upper);
            prepared->committed = true;
            prepared->preparationMilliseconds = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - started).count();
            mBisection = std::move(prepared);
            mBisectionFailure = 0;
            return true;
        }
        catch (const std::exception& error)
        {
            Log(Debug::Warning) << "Procedural waist separation rejected: " << error.what();
            return false;
        }
    }


    bool NpcAnimation::rebuildSeveredHead()
    {
        const auto preparationStart=std::chrono::steady_clock::now();
        const int previousFailure=mDecapitationFailure;
        constexpr bool prewarmOnly=false;
        mDecapitationFailure=1;
        if (mPtr==MWMechanics::getPlayer() || mNpcType==Type_Werewolf || mViewMode!=VM_Normal)
            return false;
        const auto neck=getBoneWorldMatrix("Bip01 Neck"), actualHead=getBoneWorldMatrix("Bip01 Head");
        const auto& nodes=getNodeMap();
        auto neckNode=nodes.find("Bip01 Neck"), headNode=nodes.find("Bip01 Head");
        if (!neck || !actualHead || neckNode==nodes.end() || headNode==nodes.end()) return false;
        const osg::Matrixf head=mDecapitation ? mDecapitation->headInNeck * *neck : *actualHead;
        const osg::Matrixf correction=osg::Matrixf::inverse(*actualHead)*head;
        const std::function<std::optional<osg::Matrixf>(std::string_view)> boneWorld=
            [&](std::string_view name)->std::optional<osg::Matrixf>
            {
                auto world=getBoneWorldMatrix(name);if(!world)return {};
                auto found=nodes.find(std::string(name));
                if(found!=nodes.end())
                {
                    auto paths=found->second->getParentalNodePaths();
                    if(!paths.empty())for(auto* node:paths.front())
                        if(Misc::StringUtils::ciEqual(node->getName(),"Bip01 Head"))
                        { *world *= correction;break; }
                }
                return world;
            };
        try
        {
            mDecapitationFailure=2;
            std::vector<DecapitationGeometry::Snapshot> snapshots;
            std::vector<ESM::PartReferenceType> snapshotParts;
            for(auto type:{ESM::PRT_Head,ESM::PRT_Hair,ESM::PRT_Neck})
                if(mObjectParts[type])
                {
                    const bool wholeHeadPart=type==ESM::PRT_Hair
                        || mPartslots[type]==MWWorld::InventoryStore::Slot_Helmet;
                    DecapitationGeometry::SnapshotVisitor visitor(snapshots,boneWorld,correction,wholeHeadPart,
                        mPartslots[type]==MWWorld::InventoryStore::Slot_Helmet);
                    visitor.snapshot(mObjectParts[type]->getNode());
                    if(visitor.failed)return false;
                    snapshotParts.resize(snapshots.size(),type);
                }
            if(snapshots.empty())return false;
            mDecapitationFailure=11;
            if(!prewarmDecapitationMaterial())return false;
            const auto state=mDecapitationCapState;
            auto prepared=std::make_unique<DecapitationGeometry>();
            osg::Vec3f cutAxis=head.getTrans()-neck->getTrans();
            const float neckLength=cutAxis.normalize();
            if(neckLength<.1f){mDecapitationFailure=3;return false;}
            const osg::Matrixf neckInverse=osg::Matrixf::inverse(*neck);
            DecapitationGeometry::RetainedRigVisitor retained;
            std::vector<osg::Vec3f> retainedPoints;
            constexpr bool auditRejection = false;
            std::vector<osg::ref_ptr<osg::Geometry>> retainedAuditSurfaces;
            for(int part=0;part<ESM::PRT_Count;++part)
                if(part!=ESM::PRT_Head && part!=ESM::PRT_Hair && part!=ESM::PRT_Neck && mObjectParts[part])
                    retained.snapshot(mObjectParts[part]->getNode());
            for(const auto& [rig,path]:retained.rigs)
            {
                SceneUtil::RigGeometry::BonePoseOverrides overrides;
                std::set<unsigned short> affected;
                for(const auto& name:rig->getInfluencingBoneNames())
                {
                    auto bone=nodes.find(name);if(bone==nodes.end())continue;
                    auto paths=bone->second->getParentalNodePaths();if(paths.empty())continue;
                    const bool followsHead=std::any_of(paths.front().begin(),paths.front().end(),[](const osg::Node* node){
                        return Misc::StringUtils::ciEqual(node->getName(),"Bip01 Head");});
                    if(!followsHead)continue;
                    const auto vertices=rig->getVerticesInfluencedBy(name);
                    if(vertices.empty())continue;
                    auto world=boneWorld(name);if(!world)
                    {mDecapitationFailure=13;if(!prewarmOnly && previousFailure!=13)Log(Debug::Warning)<<"Decapitation retained bone unavailable: "<<name;return false;}
                    overrides.emplace(name,SceneUtil::RigGeometry::BonePoseOverride{"Bip01 Neck",*world*neckInverse,nullptr});
                    affected.insert(vertices.begin(),vertices.end());
                }
                if(overrides.empty())continue;
                const auto snapshot=rig->snapshotWorldGeometry(path,boneWorld);
                if(!snapshot)
                {mDecapitationFailure=13;if(!prewarmOnly && previousFailure!=13)Log(Debug::Warning)<<"Decapitation retained rig snapshot unavailable";return false;}
                const auto* vertices=static_cast<const osg::Vec3Array*>(snapshot->getVertexArray());
                if (auditRejection)
                    retainedAuditSurfaces.push_back(snapshot);
                for(auto index:affected)
                {
                    if(index>=vertices->size())
                    {mDecapitationFailure=13;if(!prewarmOnly && previousFailure!=13)Log(Debug::Warning)<<"Decapitation retained vertex out of range: "<<index<<"/"<<vertices->size();return false;}
                    prepared->retainedVertexMaximum=std::max(prepared->retainedVertexMaximum,
                        ((*vertices)[index]-neck->getTrans())*cutAxis);
                    retainedPoints.push_back((*vertices)[index]);
                }
                prepared->retainedVertices+=affected.size();
                prepared->retainedRigs.push_back({rig,std::move(overrides)});
            }
            // Keep the plane above retained body skin. The usual bone-distance limit is
            // conservative, but a bent loaded death pose can place valid neck skin past it.
            // In that case require the actual Neck surface to cross the plane, with all
            // non-helmet Head geometry strictly above it; never move the cut into the chin.
            float cutDistance=std::max(neckLength*.5f,prepared->retainedVertexMaximum+.15f);
            if(cutDistance>neckLength*.9f)
            {
                float neckMinimum=std::numeric_limits<float>::max();
                float neckMaximum=std::numeric_limits<float>::lowest();
                float headMinimum=std::numeric_limits<float>::max();
                std::vector<osg::Vec3f> neckPoints,headPoints;
                std::vector<std::array<osg::Vec3f,3>> neckTriangles;
                AnatomicalCutSearchDiagnostics searchDiagnostics;
                for(std::size_t i=0;i<snapshots.size();++i)
                {
                    const auto& snapshot=snapshots[i];
                    if(snapshot.hair || snapshot.helmet)continue;
                    if(snapshotParts[i]!=ESM::PRT_Head && snapshotParts[i]!=ESM::PRT_Neck)continue;
                    const auto* vertices=dynamic_cast<const osg::Vec3Array*>(snapshot.geometry->getVertexArray());
                    if(!vertices)continue;
                    for(const auto& vertex:*vertices)
                    {
                        const float distance=(vertex-neck->getTrans())*cutAxis;
                        if(snapshotParts[i]==ESM::PRT_Neck)
                        {
                            neckPoints.push_back(vertex);
                            neckMinimum=std::min(neckMinimum,distance);
                            neckMaximum=std::max(neckMaximum,distance);
                        }
                        else
                        {
                            headPoints.push_back(vertex);
                            headMinimum=std::min(headMinimum,distance);
                        }
                    }
                }
                // A helmet may replace the flesh Head part entirely. Its complete mesh
                // stays with the head; the Head bone origin remains the upper limit.
                const float ceiling=std::min({neckMaximum,headMinimum,neckLength});
                bool insideNeck=cutDistance>neckMinimum+.05f && cutDistance<ceiling-.05f;
                if(!insideNeck)
                {
                    // Head flesh was required to lie wholly above every candidate
                    // plane; hair and helmets remain whole. Only Neck triangles can
                    // contribute a cut contour. Cache them once for bounded graph
                    // validation instead of repeatedly building complete geometry.
                    for(std::size_t i=0;i<snapshots.size();++i)
                    {
                        const auto& snapshot=snapshots[i];
                        if(snapshotParts[i]!=ESM::PRT_Neck || snapshot.hair || snapshot.helmet)continue;
                        const auto* vertices=dynamic_cast<const osg::Vec3Array*>(snapshot.geometry->getVertexArray());
                        if(!vertices)continue;
                        osg::TriangleIndexFunctor<DecapitationGeometry::TriangleList> triangles;
                        snapshot.geometry->accept(triangles);
                        for(const auto& triangle:triangles.triangles)
                        {
                            if(triangle[0]>=vertices->size() || triangle[1]>=vertices->size()
                                || triangle[2]>=vertices->size())return false;
                            neckTriangles.push_back({(*vertices)[triangle[0]],(*vertices)[triangle[1]],(*vertices)[triangle[2]]});
                        }
                    }
                    AnatomicalCutPlane posed;
                    if(selectAnatomicalCutPlane(neck->getTrans(),head.getTrans(),
                        osg::Matrixf::transform3x3(osg::Vec3f(1,0,0),head),
                        osg::Matrixf::transform3x3(osg::Vec3f(1,0,0),*neck),
                        osg::Matrixf::transform3x3(osg::Vec3f(0,1,0),head),
                        retainedPoints,neckPoints,headPoints,posed,
                        [&](const osg::Vec3f& normal,float distance){
                            return hasClosedCutContour(neckTriangles,neck->getTrans()+normal*distance,normal);
                        }, &searchDiagnostics))
                    {
                        cutAxis=posed.normal;
                        cutDistance=posed.distance;
                        prepared->retainedVertexMaximum=posed.retainedMaximum;
                        prepared->posedCutPlane=true;
                        neckMinimum=posed.neckMinimum;
                        neckMaximum=posed.neckMaximum;
                        headMinimum=posed.headMinimum;
                        insideNeck=true;
                        if(!prewarmOnly)
                            Log(Debug::Info)<<"Decapitation posed plane accepted: clearance="<<posed.clearance
                                <<" normal="<<cutAxis.x()<<","<<cutAxis.y()<<","<<cutAxis.z();
                    }
                }
                if(!prewarmOnly && (previousFailure!=13 || insideNeck))
                    Log(insideNeck?Debug::Info:Debug::Warning)<<"Decapitation anatomical plane "
                        <<(insideNeck?"accepted":"rejected")<<": neckLength="<<neckLength
                        <<" retainedMaximum="<<prepared->retainedVertexMaximum<<" cutDistance="<<cutDistance
                        <<" neckRange="<<neckMinimum<<","<<neckMaximum<<" headMinimum="<<headMinimum;
                if(!insideNeck)
                {
                    mDecapitationFailure=13;
                    if (!prewarmOnly && previousFailure != 13)
                        Log(Debug::Warning) << "Decapitation plane search rejected: candidates="
                            << searchDiagnostics.normalCandidates << " axisRejected=" << searchDiagnostics.axisRejected
                            << " intervalRejected=" << searchDiagnostics.intervalRejected
                            << " contourTests=" << searchDiagnostics.contourTests
                            << " contourRejected=" << searchDiagnostics.contourRejected
                            << " bestClearance=" << searchDiagnostics.bestClearance
                            << " fallbackNormals=" << searchDiagnostics.fallbackNormalCandidates
                            << " fallbackContourTests=" << searchDiagnostics.fallbackContourTests
                            << " fallbackSlabTests=" << searchDiagnostics.fallbackSlabTests
                            << " budgetExhausted=" << searchDiagnostics.fallbackBudgetExhausted
                            << " invalidInput=" << searchDiagnostics.invalidInput;
                    if(!prewarmOnly && previousFailure!=13)
                        Log(Debug::Warning)<<"Decapitation retained-skin plane rejected: neckLength="<<neckLength
                            <<" retainedMaximum="<<prepared->retainedVertexMaximum<<" cutDistance="<<cutDistance
                            <<" retainedRigs="<<prepared->retainedRigs.size()<<" retainedVertices="<<prepared->retainedVertices
                            <<" neck="<<neck->getTrans().x()<<","<<neck->getTrans().y()<<","<<neck->getTrans().z()
                            <<" head="<<head.getTrans().x()<<","<<head.getTrans().y()<<","<<head.getTrans().z();
                    return false;
                }
            }
            prepared->lower->setName("Brutal Decapitation Lower");
            prepared->upper->setName("Brutal Decapitation Upper");
            if(!prepared->build(snapshots,*neck,head,state,cutDistance,cutAxis,mDecapitationHeadCapState))
            {
                mDecapitationFailure=prepared->failure?prepared->failure:12;
                if(!prewarmOnly && previousFailure!=mDecapitationFailure)
                {
                Log(Debug::Warning)<<"Decapitation contour diagnostic stage="<<mDecapitationFailure
                    <<" sourceTriangles="<<prepared->sourceTriangles
                    <<" plane="<<prepared->diagnosticCenter.x()<<","<<prepared->diagnosticCenter.y()<<","<<prepared->diagnosticCenter.z()
                    <<" normal="<<prepared->diagnosticNormal.x()<<","<<prepared->diagnosticNormal.y()<<","<<prepared->diagnosticNormal.z();
                for(const auto& range:prepared->diagnosticRanges)
                    Log(Debug::Warning)<<"Decapitation snapshot plane range="<<range.x()<<","<<range.y()<<" triangles="<<range.z();
                }
                return false;
            }
            mResourceSystem->getSceneManager()->recreateShaders(prepared->lower);
            mResourceSystem->getSceneManager()->recreateShaders(prepared->upper);
            // All allocation, decoding and contour validation finished before any visible mutation.
            if(mDecapitation)mDecapitation->restore();
            for(auto type:{ESM::PRT_Head,ESM::PRT_Hair,ESM::PRT_Neck})
                if(mObjectParts[type])
                {
                    auto node=mObjectParts[type]->getNode();
                    prepared->originals.emplace_back(node,node->getNodeMask());node->setNodeMask(0);
                }
            neckNode->second->addChild(prepared->lower);
            headNode->second->addChild(prepared->upper);
            prepared->committed=true;
            for(auto& retained:prepared->retainedRigs)
                retained.geometry->setBonePoseOverrides(std::move(retained.poses));
            prepared->preparationMilliseconds=std::chrono::duration<double,std::milli>(
                std::chrono::steady_clock::now()-preparationStart).count();
            mDecapitation=std::move(prepared);
            mDecapitationFailure=0;
            return true;
        }
        catch(const std::exception& error)
        { if(!prewarmOnly)Log(Debug::Warning)<<"Procedural head separation rejected: "<<error.what();return false; }
    }


    bool NpcAnimation::prepareFatalCut(unsigned region)
    {
        if (mLimbSevering || mBisection || mDecapitation) return false;
        bool ready = false;
        int failure = 0;
        if (region == 16) { ready = rebuildSeveredHead(); failure = mDecapitationFailure; }
        else if (region == 32) { ready = rebuildSeveredTorso(); failure = mBisectionFailure; }
        else if (region == 1 || region == 2 || region == 4 || region == 8)
        { ready = rebuildSeveredLimbs(region); failure = mLimbSeveringFailure; }
        Log(Debug::Info) << "[Dismemberment] Geometry region " << region
            << " ready " << ready << " failure stage " << failure;
        return ready;
    }

    void NpcAnimation::clearFatalCutGeometry()
    {
        mLimbSevering.reset();
        mBisection.reset();
        mDecapitation.reset();
    }

    bool NpcAnimation::prewarmDecapitationMaterial()
    {
        if(mDecapitationCapState&&mDecapitationHeadCapState)return true;
        if(mPtr==MWMechanics::getPlayer()||mViewMode!=VM_Normal)return false;
        static std::mutex mutex;
        using MaterialPair=std::array<osg::observer_ptr<osg::StateSet>,2>;
        static std::map<Resource::ResourceSystem*,MaterialPair> materials;
        std::lock_guard lock(mutex);
        auto& cached=materials[mResourceSystem];
        if(cached[0].lock(mDecapitationCapState)&&cached[1].lock(mDecapitationHeadCapState))return true;
        try
        {
            std::array<osg::ref_ptr<osg::StateSet>,2> prepared;
            for(unsigned side=0;side<2;++side)
            {
                const VFS::Path::NormalizedView original(side?"textures/brutal_dm/cut_head.png":"textures/brutal_dm/cut_body.png");
                const auto path=original;
                osg::ref_ptr<osg::Image> image;
                // Use a known opaque RGB material rather than importing a foreign packed texture.
                (void)path;
                
                {
                    // A standalone fork must not require external game assets to cut.
                    // Opaque neutral dark-red cap, shared through the material cache.
                    image = new osg::Image;
                    image->allocateImage(32, 32, 1, GL_RGBA, GL_UNSIGNED_BYTE);
                    for (int y = 0; y < 32; ++y)
                        for (int x = 0; x < 32; ++x)
                        {
                            auto* pixel = image->data(x, y);
                            const unsigned shade = (x * 17u + y * 31u + x * y * 7u) % 23u;
                            pixel[0] = static_cast<unsigned char>(92u + shade);
                            pixel[1] = static_cast<unsigned char>(25u + shade / 3u);
                            pixel[2] = static_cast<unsigned char>(22u + shade / 4u);
                            pixel[3] = 255;
                        }
                    Log(Debug::Info) << "[Dismemberment] Using built-in cap material, side " << side;
                }
                osg::ref_ptr<osg::Texture2D> texture = new osg::Texture2D(image.get());
                texture->setName("diffuseMap");
                texture->setWrap(osg::Texture::WRAP_S,osg::Texture::CLAMP_TO_EDGE);
                texture->setWrap(osg::Texture::WRAP_T,osg::Texture::CLAMP_TO_EDGE);
                texture->setResizeNonPowerOfTwoHint(false);
                mResourceSystem->getSceneManager()->applyFilterSettings(texture);
                osg::ref_ptr<osg::StateSet> state=new osg::StateSet;
                state->setName("Brutal isolated cap");
                osg::ref_ptr<osg::Material> material=new osg::Material;
                material->setColorMode(osg::Material::OFF);
                material->setDiffuse(osg::Material::FRONT_AND_BACK,osg::Vec4(1,1,1,1));
                material->setAmbient(osg::Material::FRONT_AND_BACK,osg::Vec4(.6f,.6f,.6f,1));
                state->setAttributeAndModes(material,osg::StateAttribute::ON);
                state->setMode(GL_LIGHTING,osg::StateAttribute::ON);
                state->setMode(GL_CULL_FACE,osg::StateAttribute::ON);
                state->setMode(GL_BLEND,osg::StateAttribute::OFF);
                state->setAttributeAndModes(new SceneUtil::AutoDepth);
                state->setTextureAttributeAndModes(0,texture,osg::StateAttribute::ON);
                state->setTextureAttribute(0,new SceneUtil::TextureType("diffuseMap"));
                const std::vector<DecapitationGeometry::Vertex> vertices{
                    {osg::Vec3f(0,0,0),osg::Vec3f(0,0,1),osg::Vec2f(0,0),osg::Vec4f(1,1,1,1)},
                    {osg::Vec3f(1,0,0),osg::Vec3f(0,0,1),osg::Vec2f(1,0),osg::Vec4f(1,1,1,1)},
                    {osg::Vec3f(0,1,0),osg::Vec3f(0,0,1),osg::Vec2f(0,1),osg::Vec4f(1,1,1,1)}};
                auto warm=DecapitationGeometry::makeGeometry(vertices,state,osg::Matrixf::identity());
                mResourceSystem->getSceneManager()->recreateShaders(warm);
                prepared[side]=warm->getStateSet();
                prepared[side]->setName("Brutal isolated cap");
                cached[side]=prepared[side];
            }
            mDecapitationCapState=prepared[0];mDecapitationHeadCapState=prepared[1];return true;
        }
        catch(const std::exception& error)
        {Log(Debug::Warning)<<"Could not prewarm neck material: "<<error.what();return false;}
    }


    void NpcAnimation::rebuild()
    {
        mLimbSevering.reset();
        mBisection.reset();
        mDecapitation.reset();
        mScabbard.reset();
        mHolsteredShield.reset();
        updateNpcBase();

        MWBase::Environment::get().getMechanicsManager()->forceStateUpdate(mPtr);
    }

    int NpcAnimation::getSlot(const osg::NodePath& path) const
    {
        for (int i = 0; i < ESM::PRT_Count; ++i)
        {
            const PartHolder* const part = mObjectParts[i].get();
            if (part == nullptr)
                continue;
            if (std::find(path.begin(), path.end(), part->getNode().get()) != path.end())
            {
                return mPartslots[i];
            }
        }
        return -1;
    }

    void NpcAnimation::updateNpcBase()
    {
        clearAnimSources();
        for (size_t i = 0; i < ESM::PRT_Count; i++)
            removeIndividualPart((ESM::PartReferenceType)i);

        const MWWorld::ESMStore& store = *MWBase::Environment::get().getESMStore();
        const ESM::Race* race = store.get<ESM::Race>().find(mNpc->mRace);
        NpcType curType = getNpcType();
        bool isWerewolf = (curType == Type_Werewolf);
        bool isVampire = (curType == Type_Vampire);
        bool isFemale = !mNpc->isMale();

        mHeadModel.clear();
        mHairModel.clear();

        const ESM::RefId headName = isWerewolf ? ESM::RefId::stringRefId("WerewolfHead") : mNpc->mHead;
        const ESM::RefId hairName = isWerewolf ? ESM::RefId::stringRefId("WerewolfHair") : mNpc->mHair;

        if (!headName.empty())
        {
            const ESM::BodyPart* bp = store.get<ESM::BodyPart>().search(headName);
            if (bp)
                mHeadModel = Misc::ResourceHelpers::correctMeshPath(bp->mModel.getNormalized());
            else
                Log(Debug::Warning) << "Warning: Failed to load body part '" << headName << "'";
        }

        if (!hairName.empty())
        {
            const ESM::BodyPart* bp = store.get<ESM::BodyPart>().search(hairName);
            if (bp)
                mHairModel = Misc::ResourceHelpers::correctMeshPath(bp->mModel.getNormalized());
            else
                Log(Debug::Warning) << "Warning: Failed to load body part '" << hairName << "'";
        }

        if (!isWerewolf && isVampire)
            if (VFS::Path::Normalized vampireHead = getVampireHead(mNpc->mRace, isFemale); !vampireHead.empty())
                mHeadModel = std::move(vampireHead);

        bool is1stPerson = mViewMode == VM_FirstPerson;
        bool isBeast = (race->mData.mFlags & ESM::Race::Beast) != 0;

        std::string_view base;
        if (!isWerewolf)
        {
            if (!is1stPerson)
                base = Settings::models().mXbaseanim.get().value();
            else
                base = Settings::models().mXbaseanim1st.get().value();
        }

        const std::string defaultSkeleton = Misc::ResourceHelpers::correctActorModelPath(
            VFS::Path::toNormalized(getActorSkeleton(is1stPerson, isFemale, isBeast, isWerewolf)),
            mResourceSystem->getVFS());

        std::string smodel = defaultSkeleton;
        bool isCustomModel = false;
        if (!is1stPerson && !isWerewolf && !mNpc->mModel.empty())
        {
            const VFS::Path::Normalized model = Misc::ResourceHelpers::correctMeshPath(mNpc->mModel.getNormalized());
            isCustomModel = !isDefaultActorSkeleton(model);
            smodel = Misc::ResourceHelpers::correctActorModelPath(model, mResourceSystem->getVFS());
        }

        setObjectRoot(smodel, true, true, false);

        updateParts();

        if (!base.empty())
            addAnimSource(base, smodel);

        if (defaultSkeleton != base)
            addAnimSource(defaultSkeleton, smodel);

        if (isCustomModel)
            addAnimSource(smodel, smodel);

        const bool customArgonianSwim = !is1stPerson && !isWerewolf && isBeast && mNpc->mRace.contains("argonian");
        if (customArgonianSwim)
            addAnimSource(Settings::models().mXargonianswimkna.get().value(), smodel);

        if (is1stPerson)
        {
            mObjectRoot->setNodeMask(Mask_FirstPerson);
            mObjectRoot->addCullCallback(new OverrideFieldOfViewCallback(
                mFirstPersonFieldOfView, MWBase::Environment::get().getWorld()->getRenderingManager()));
        }

        mWeaponAnimationTime->updateStartTime();
    }

    std::string NpcAnimation::getSheathedShieldMesh(const MWWorld::ConstPtr& shield) const
    {
        std::string mesh = getShieldMesh(shield, !mNpc->isMale());

        if (mesh.empty())
            return std::string();

        const VFS::Path::Normalized holsteredName(addSuffixBeforeExtension(mesh, "_sh"));
        if (mResourceSystem->getVFS()->exists(holsteredName))
        {
            osg::ref_ptr<osg::Node> shieldTemplate = mResourceSystem->getSceneManager()->getInstance(holsteredName);
            SceneUtil::FindByNameVisitor findVisitor("Bip01 Sheath");
            shieldTemplate->accept(findVisitor);
            osg::ref_ptr<osg::Node> sheathNode = findVisitor.mFoundNode;
            if (!sheathNode)
                return std::string();
        }

        return mesh;
    }

    void NpcAnimation::updateParts()
    {
        // Keep the committed cut geometry until detached-pose equipment rebuild is implemented.
        // Inventory operations still proceed; only the corpse's visible equipment is retained.
        if ((mLimbSevering || mBisection || mDecapitation)
            && mPtr.getClass().getCreatureStats(mPtr).isDead())
            return;
        clearFatalCutGeometry();
        if (!mObjectRoot.get())
            return;

        NpcType curType = getNpcType();
        if (curType != mNpcType)
        {
            mNpcType = curType;
            rebuild();
            return;
        }

        static const struct
        {
            int mSlot;
            int mBasePriority;
        } slotlist[] = { // FIXME: Priority is based on the number of reserved slots. There should be a better way.
            { MWWorld::InventoryStore::Slot_Robe, 11 }, { MWWorld::InventoryStore::Slot_Skirt, 3 },
            { MWWorld::InventoryStore::Slot_Helmet, 0 }, { MWWorld::InventoryStore::Slot_Cuirass, 0 },
            { MWWorld::InventoryStore::Slot_Greaves, 0 }, { MWWorld::InventoryStore::Slot_LeftPauldron, 0 },
            { MWWorld::InventoryStore::Slot_RightPauldron, 0 }, { MWWorld::InventoryStore::Slot_Boots, 0 },
            { MWWorld::InventoryStore::Slot_LeftGauntlet, 0 }, { MWWorld::InventoryStore::Slot_RightGauntlet, 0 },
            { MWWorld::InventoryStore::Slot_Shirt, 0 }, { MWWorld::InventoryStore::Slot_Pants, 0 },
            { MWWorld::InventoryStore::Slot_CarriedLeft, 0 }, { MWWorld::InventoryStore::Slot_CarriedRight, 0 }
        };
        static const size_t slotlistsize = sizeof(slotlist) / sizeof(slotlist[0]);

        bool wasArrowAttached = isArrowAttached();
        mAmmunition.reset();

        const MWWorld::InventoryStore& inv = mPtr.getClass().getInventoryStore(mPtr);
        for (size_t i = 0; i < slotlistsize && mViewMode != VM_HeadOnly; i++)
        {
            MWWorld::ConstContainerStoreIterator store = inv.getSlot(slotlist[i].mSlot);

            removePartGroup(slotlist[i].mSlot);

            if (store == inv.end())
                continue;

            if (slotlist[i].mSlot == MWWorld::InventoryStore::Slot_Helmet)
                removeIndividualPart(ESM::PRT_Hair);

            int prio = 1;
            bool enchantedGlow = !store->getClass().getEnchantment(*store).empty();
            osg::Vec4f glowColor = store->getClass().getEnchantmentColor(*store);
            if (store->getType() == ESM::Clothing::sRecordId)
            {
                prio = ((slotlist[i].mBasePriority + 1) << 1) + 0;
                const ESM::Clothing* clothes = store->get<ESM::Clothing>()->mBase;
                addPartGroup(slotlist[i].mSlot, prio, clothes->mParts.mParts, enchantedGlow, &glowColor);
            }
            else if (store->getType() == ESM::Armor::sRecordId)
            {
                prio = ((slotlist[i].mBasePriority + 1) << 1) + 1;
                const ESM::Armor* armor = store->get<ESM::Armor>()->mBase;
                addPartGroup(slotlist[i].mSlot, prio, armor->mParts.mParts, enchantedGlow, &glowColor);
            }

            if (slotlist[i].mSlot == MWWorld::InventoryStore::Slot_Robe)
            {
                ESM::PartReferenceType parts[] = { ESM::PRT_Groin, ESM::PRT_Skirt, ESM::PRT_RLeg, ESM::PRT_LLeg,
                    ESM::PRT_RUpperarm, ESM::PRT_LUpperarm, ESM::PRT_RKnee, ESM::PRT_LKnee, ESM::PRT_RForearm,
                    ESM::PRT_LForearm, ESM::PRT_Cuirass };
                const size_t partsSize = sizeof(parts) / sizeof(parts[0]);
                for (size_t p = 0; p < partsSize; ++p)
                    reserveIndividualPart(parts[p], slotlist[i].mSlot, prio);
            }
            else if (slotlist[i].mSlot == MWWorld::InventoryStore::Slot_Skirt)
            {
                reserveIndividualPart(ESM::PRT_Groin, slotlist[i].mSlot, prio);
                reserveIndividualPart(ESM::PRT_RLeg, slotlist[i].mSlot, prio);
                reserveIndividualPart(ESM::PRT_LLeg, slotlist[i].mSlot, prio);
            }
        }

        if (mViewMode != VM_FirstPerson)
        {
            if (mPartPriorities[ESM::PRT_Head] < 1 && !mHeadModel.empty())
                addOrReplaceIndividualPart(ESM::PRT_Head, -1, 1, mHeadModel);
            if (mPartPriorities[ESM::PRT_Hair] < 1 && mPartPriorities[ESM::PRT_Head] <= 1 && !mHairModel.empty())
                addOrReplaceIndividualPart(ESM::PRT_Hair, -1, 1, mHairModel);
        }
        if (mViewMode == VM_HeadOnly)
            return;

        if (mPartPriorities[ESM::PRT_Shield] < 1)
        {
            MWWorld::ConstContainerStoreIterator store = inv.getSlot(MWWorld::InventoryStore::Slot_CarriedLeft);
            MWWorld::ConstPtr part;
            if (store != inv.end() && (part = *store).getType() == ESM::Light::sRecordId)
            {
                const ESM::Light* light = part.get<ESM::Light>()->mBase;
                addOrReplaceIndividualPart(ESM::PRT_Shield, MWWorld::InventoryStore::Slot_CarriedLeft, 1,
                    Misc::ResourceHelpers::correctMeshPath(light->mModel.getNormalized()), false, nullptr, true);
                if (mObjectParts[ESM::PRT_Shield])
                    addExtraLight(mObjectParts[ESM::PRT_Shield]->getNode()->asGroup(), SceneUtil::LightCommon(*light));
            }
        }

        showWeapons(mShowWeapons);
        showCarriedLeft(mShowCarriedLeft);

        bool isWerewolf = (getNpcType() == Type_Werewolf);
        ESM::RefId race = (isWerewolf ? ESM::RefId::stringRefId("werewolf") : mNpc->mRace);

        const std::vector<const ESM::BodyPart*>& parts
            = getBodyParts(race, !mNpc->isMale(), mViewMode == VM_FirstPerson, isWerewolf);
        for (int part = ESM::PRT_Neck; part < ESM::PRT_Count; ++part)
        {
            if (mPartPriorities[part] < 1)
            {
                if (const ESM::BodyPart* bodypart = parts[part])
                    addOrReplaceIndividualPart(static_cast<ESM::PartReferenceType>(part), -1, 1,
                        Misc::ResourceHelpers::correctMeshPath(bodypart->mModel.getNormalized()));
            }
        }

        if (wasArrowAttached)
            attachArrow();
    }

    PartHolderPtr NpcAnimation::insertBoundedPart(VFS::Path::NormalizedView model, std::string_view bonename,
        std::string_view bonefilter, bool enchantedGlow, osg::Vec4f* glowColor, bool isLight)
    {
        osg::ref_ptr<osg::Node> attached = attach(model, bonename, bonefilter, isLight);
        if (enchantedGlow)
            mGlowUpdater = SceneUtil::addEnchantedGlow(attached, mResourceSystem, *glowColor);

        return std::make_unique<PartHolder>(std::move(attached), model);
    }

    osg::Vec3f NpcAnimation::runAnimation(float timepassed)
    {
        osg::Vec3f ret = Animation::runAnimation(timepassed);
        if (mViewMode == VM_FirstPerson && mObjectRoot)
            setRenderBin();

        mHeadAnimationTime->update(timepassed);

        if (mFirstPersonNeckController)
        {
            if (mAccurateAiming)
                mAimingFactor = 1.f;
            else
                mAimingFactor = std::max(0.f, mAimingFactor - timepassed * 0.5f);

            float rotateFactor = 0.75f + 0.25f * mAimingFactor;

            mFirstPersonNeckController->setRotate(
                osg::Quat(mPtr.getRefData().getPosition().rot[0] * rotateFactor, osg::Vec3f(-1, 0, 0)));
            mFirstPersonNeckController->setOffset(mFirstPersonOffset);
        }

        WeaponAnimation::configureControllers(mPtr.getRefData().getPosition().rot[0] + getBodyPitchRadians());

        return ret;
    }

    void NpcAnimation::removeIndividualPart(ESM::PartReferenceType type)
    {
        if (type != ESM::PRT_Weapon && type != ESM::PRT_Shield && type != ESM::PRT_Hair
            && mObjectParts[type] && !mMeleeBloodMaterials.empty())
            mMeleeBloodRestored = false;
        mPartPriorities[type] = 0;
        mPartslots[type] = -1;

        mObjectParts[type].reset();
        if (mSounds[type] != nullptr && !mSoundsDisabled)
        {
            MWBase::Environment::get().getSoundManager()->stopSound(mSounds[type]);
            mSounds[type] = nullptr;
        }
    }

    void NpcAnimation::reserveIndividualPart(ESM::PartReferenceType type, int group, int priority)
    {
        if (priority > mPartPriorities[type])
        {
            removeIndividualPart(type);
            mPartPriorities[type] = priority;
            mPartslots[type] = group;
        }
    }

    void NpcAnimation::removePartGroup(int group)
    {
        for (int i = 0; i < ESM::PRT_Count; i++)
        {
            if (mPartslots[i] == group)
                removeIndividualPart((ESM::PartReferenceType)i);
        }
    }

    bool NpcAnimation::isFemalePart(const ESM::BodyPart* bodypart)
    {
        return bodypart->mData.mFlags & ESM::BodyPart::BPF_Female;
    }

    bool NpcAnimation::addOrReplaceIndividualPart(ESM::PartReferenceType type, int group, int priority,
        VFS::Path::NormalizedView mesh, bool enchantedGlow, osg::Vec4f* glowColor, bool isLight)
    {
        if (priority <= mPartPriorities[type])
            return false;

        removeIndividualPart(type);
        mPartslots[type] = group;
        mPartPriorities[type] = priority;
        try
        {
            std::string_view bonename = sPartList.at(type);
            if (type == ESM::PRT_Weapon)
            {
                const MWWorld::InventoryStore& inv = mPtr.getClass().getInventoryStore(mPtr);
                MWWorld::ConstContainerStoreIterator weapon = inv.getSlot(MWWorld::InventoryStore::Slot_CarriedRight);
                if (weapon != inv.end() && weapon->getType() == ESM::Weapon::sRecordId)
                {
                    const ESM::RefId weaponTypeId = weapon->get<ESM::Weapon>()->mBase->mData.mType;
                    const std::string& weaponBonename = MWMechanics::getWeaponType(weaponTypeId)->mAttachBone;

                    if (weaponBonename != bonename)
                    {
                        const NodeMap& nodeMap = getNodeMap();
                        NodeMap::const_iterator found = nodeMap.find(weaponBonename);
                        if (found != nodeMap.end())
                            bonename = weaponBonename;
                    }
                }
            }

            // PRT_Hair seems to be the only type that breaks consistency and uses a filter that's different from the
            // attachment bone
            const std::string_view bonefilter = (type == ESM::PRT_Hair) ? std::string_view{ "hair" } : bonename;
            mObjectParts[type] = insertBoundedPart(mesh, bonename, bonefilter, enchantedGlow, glowColor, isLight);
        }
        catch (std::exception& e)
        {
            Log(Debug::Error) << "Error adding NPC part: " << e.what();
            return false;
        }

        if (!mSoundsDisabled && group == MWWorld::InventoryStore::Slot_CarriedLeft)
        {
            const MWWorld::InventoryStore& inv = mPtr.getClass().getInventoryStore(mPtr);
            MWWorld::ConstContainerStoreIterator csi = inv.getSlot(group);
            if (csi != inv.end())
            {
                const auto soundId = csi->getClass().getSound(*csi);
                if (!soundId.empty())
                {
                    mSounds[type] = MWBase::Environment::get().getSoundManager()->playSound3D(
                        mPtr, soundId, 1.0f, 1.0f, MWSound::Type::Sfx, MWSound::PlayMode::Loop);
                }
            }
        }

        osg::Node* node = mObjectParts[type]->getNode();
        if (node->getNumChildrenRequiringUpdateTraversal() > 0)
        {
            std::shared_ptr<SceneUtil::ControllerSource> src;
            if (type == ESM::PRT_Head)
            {
                src = mHeadAnimationTime;

                if (const SceneUtil::TextKeyMap* keys = SceneUtil::findUserData<SceneUtil::TextKeyMap>(*node))
                {
                    for (const auto& key : *keys)
                    {
                        if (Misc::StringUtils::ciEqual(key.second, "talk: start"))
                            mHeadAnimationTime->setTalkStart(key.first);
                        if (Misc::StringUtils::ciEqual(key.second, "talk: stop"))
                            mHeadAnimationTime->setTalkStop(key.first);
                        if (Misc::StringUtils::ciEqual(key.second, "blink: start"))
                            mHeadAnimationTime->setBlinkStart(key.first);
                        if (Misc::StringUtils::ciEqual(key.second, "blink: stop"))
                            mHeadAnimationTime->setBlinkStop(key.first);
                    }
                }
                SceneUtil::ForceControllerSourcesVisitor assignVisitor(std::move(src));
                node->accept(assignVisitor);
            }
            else
            {
                if (type == ESM::PRT_Weapon)
                    src = mWeaponAnimationTime;
                else
                    src = mAnimationTimePtr[0];
                SceneUtil::AssignControllerSourcesVisitor assignVisitor(std::move(src));
                node->accept(assignVisitor);
            }
        }

        return true;
    }

    void NpcAnimation::addPartGroup(int group, int priority, const std::vector<ESM::PartReference>& parts,
        bool enchantedGlow, osg::Vec4f* glowColor)
    {
        const MWWorld::ESMStore& store = *MWBase::Environment::get().getESMStore();
        const MWWorld::Store<ESM::BodyPart>& partStore = store.get<ESM::BodyPart>();

        const char* ext = (mViewMode == VM_FirstPerson) ? ".1st" : "";
        for (const ESM::PartReference& part : parts)
        {
            const ESM::BodyPart* bodypart = nullptr;
            if (!mNpc->isMale() && !part.mFemale.empty())
            {
                bodypart = partStore.search(ESM::RefId::stringRefId(part.mFemale.getRefIdString() + ext));
                if (!bodypart && mViewMode == VM_FirstPerson)
                {
                    bodypart = partStore.search(part.mFemale);
                    if (bodypart
                        && !(bodypart->mData.mPart == ESM::BodyPart::MP_Hand
                            || bodypart->mData.mPart == ESM::BodyPart::MP_Wrist
                            || bodypart->mData.mPart == ESM::BodyPart::MP_Forearm
                            || bodypart->mData.mPart == ESM::BodyPart::MP_Upperarm))
                        bodypart = nullptr;
                }
                else if (!bodypart)
                    Log(Debug::Warning) << "Warning: Failed to find body part '" << part.mFemale << "'";
            }
            if (!bodypart && !part.mMale.empty())
            {
                bodypart = partStore.search(ESM::RefId::stringRefId(part.mMale.getRefIdString() + ext));
                if (!bodypart && mViewMode == VM_FirstPerson)
                {
                    bodypart = partStore.search(part.mMale);
                    if (bodypart
                        && !(bodypart->mData.mPart == ESM::BodyPart::MP_Hand
                            || bodypart->mData.mPart == ESM::BodyPart::MP_Wrist
                            || bodypart->mData.mPart == ESM::BodyPart::MP_Forearm
                            || bodypart->mData.mPart == ESM::BodyPart::MP_Upperarm))
                        bodypart = nullptr;
                }
                else if (!bodypart)
                    Log(Debug::Warning) << "Warning: Failed to find body part '" << part.mMale << "'";
            }

            if (bodypart)
                addOrReplaceIndividualPart(static_cast<ESM::PartReferenceType>(part.mPart), group, priority,
                    Misc::ResourceHelpers::correctMeshPath(bodypart->mModel.getNormalized()), enchantedGlow, glowColor);
            else
                reserveIndividualPart((ESM::PartReferenceType)part.mPart, group, priority);
        }
    }

    void NpcAnimation::addControllers()
    {
        Animation::addControllers();

        mFirstPersonNeckController = nullptr;
        WeaponAnimation::deleteControllers();

        if (mViewMode == VM_FirstPerson)
        {
            // If there is no active animation, then the bip01 neck node will not be updated each frame, and the
            // RotateController will accumulate rotations.
            if (mStates.size() > 0)
            {
                NodeMap::iterator found = mNodeMap.find("bip01 neck");
                if (found != mNodeMap.end())
                {
                    osg::MatrixTransform* node = found->second.get();
                    mFirstPersonNeckController = new RotateController(mObjectRoot.get());
                    node->addUpdateCallback(mFirstPersonNeckController);
                    mActiveControllers.emplace_back(node, mFirstPersonNeckController);
                }
            }
        }
        else if (mViewMode == VM_Normal)
        {
            WeaponAnimation::addControllers(mNodeMap, mActiveControllers, mObjectRoot.get());
        }
    }

    void NpcAnimation::showWeapons(bool showWeapon)
    {
        mShowWeapons = showWeapon;
        mAmmunition.reset();
        if (showWeapon)
        {
            const MWWorld::InventoryStore& inv = mPtr.getClass().getInventoryStore(mPtr);
            MWWorld::ConstContainerStoreIterator weapon = inv.getSlot(MWWorld::InventoryStore::Slot_CarriedRight);
            if (weapon != inv.end())
            {
                osg::Vec4f glowColor = weapon->getClass().getEnchantmentColor(*weapon);
                const VFS::Path::Normalized mesh = weapon->getClass().getCorrectedModel(*weapon);
                addOrReplaceIndividualPart(ESM::PRT_Weapon, MWWorld::InventoryStore::Slot_CarriedRight, 1, mesh,
                    !weapon->getClass().getEnchantment(*weapon).empty(), &glowColor);

                // Crossbows start out with a bolt attached
                if (weapon->getType() == ESM::Weapon::sRecordId
                    && weapon->get<ESM::Weapon>()->mBase->mData.mType == ESM::WeaponType::MarksmanCrossbow)
                {
                    const ESM::RefId ammotype
                        = MWMechanics::getWeaponType(ESM::WeaponType::MarksmanCrossbow)->mAmmoType;
                    MWWorld::ConstContainerStoreIterator ammo = inv.getSlot(MWWorld::InventoryStore::Slot_Ammunition);
                    if (ammo != inv.end() && ammo->get<ESM::Weapon>()->mBase->mData.mType == ammotype)
                        attachArrow();
                }
            }
            else
                removeIndividualPart(ESM::PRT_Weapon);
        }
        else
        {
            removeIndividualPart(ESM::PRT_Weapon);
            // If we remove/hide weapon from player, we should reset attack animation as well
            if (mPtr == MWMechanics::getPlayer())
                mPtr.getClass().getCreatureStats(mPtr).setAttackingOrSpell(false);
        }

        updateHolsteredWeapon(!mShowWeapons);
        updateQuiver();
    }

    bool NpcAnimation::updateCarriedLeftVisible(ESM::RefId weaptype) const
    {
        if (Settings::game().mShieldSheathing)
        {
            const MWWorld::Class& cls = mPtr.getClass();
            MWMechanics::CreatureStats& stats = cls.getCreatureStats(mPtr);
            if (stats.getDrawState() == MWMechanics::DrawState::Nothing)
            {
                SceneUtil::FindByNameVisitor findVisitor("Bip01 AttachShield");
                mObjectRoot->accept(findVisitor);
                if (findVisitor.mFoundNode || mViewMode == VM_FirstPerson)
                {
                    const MWWorld::InventoryStore& inv = cls.getInventoryStore(mPtr);
                    const MWWorld::ConstContainerStoreIterator shield
                        = inv.getSlot(MWWorld::InventoryStore::Slot_CarriedLeft);
                    if (shield != inv.end() && shield->getType() == ESM::Armor::sRecordId
                        && !getSheathedShieldMesh(*shield).empty())
                        return false;
                }
            }
        }

        return !(MWMechanics::getWeaponType(weaptype)->mFlags & ESM::WeaponType::TwoHanded);
    }

    void NpcAnimation::showCarriedLeft(bool show)
    {
        mShowCarriedLeft = show;
        const MWWorld::InventoryStore& inv = mPtr.getClass().getInventoryStore(mPtr);
        MWWorld::ConstContainerStoreIterator iter = inv.getSlot(MWWorld::InventoryStore::Slot_CarriedLeft);
        if (show && iter != inv.end())
        {
            osg::Vec4f glowColor = iter->getClass().getEnchantmentColor(*iter);
            VFS::Path::Normalized mesh = iter->getClass().getCorrectedModel(*iter);
            // For shields we must try to use the body part model
            if (iter->getType() == ESM::Armor::sRecordId)
            {
                mesh = getShieldMesh(*iter, !mNpc->isMale());
            }
            if (mesh.empty()
                || addOrReplaceIndividualPart(ESM::PRT_Shield, MWWorld::InventoryStore::Slot_CarriedLeft, 1, mesh,
                    !iter->getClass().getEnchantment(*iter).empty(), &glowColor,
                    iter->getType() == ESM::Light::sRecordId))
            {
                if (mesh.empty())
                    reserveIndividualPart(ESM::PRT_Shield, MWWorld::InventoryStore::Slot_CarriedLeft, 1);
                if (iter->getType() == ESM::Light::sRecordId && mObjectParts[ESM::PRT_Shield])
                    addExtraLight(mObjectParts[ESM::PRT_Shield]->getNode()->asGroup(),
                        SceneUtil::LightCommon(*iter->get<ESM::Light>()->mBase));
            }
        }
        else
            removeIndividualPart(ESM::PRT_Shield);

        updateHolsteredShield(mShowCarriedLeft);
    }

    void NpcAnimation::attachArrow()
    {
        WeaponAnimation::attachArrow(mPtr);

        const MWWorld::InventoryStore& inv = mPtr.getClass().getInventoryStore(mPtr);
        MWWorld::ConstContainerStoreIterator ammo = inv.getSlot(MWWorld::InventoryStore::Slot_Ammunition);
        if (ammo != inv.end() && !ammo->getClass().getEnchantment(*ammo).empty())
        {
            osg::Group* bone = getArrowBone();
            if (bone != nullptr && bone->getNumChildren())
                SceneUtil::addEnchantedGlow(
                    bone->getChild(0), mResourceSystem, ammo->getClass().getEnchantmentColor(*ammo));
        }

        updateQuiver();
    }

    void NpcAnimation::detachArrow()
    {
        WeaponAnimation::detachArrow(mPtr);
        updateQuiver();
    }

    void NpcAnimation::releaseArrow(float attackStrength, float attackWindUp)
    {
        WeaponAnimation::releaseArrow(mPtr, attackStrength, attackWindUp);
        updateQuiver();
    }

    osg::Group* NpcAnimation::getArrowBone()
    {
        const PartHolder* const part = mObjectParts[ESM::PRT_Weapon].get();
        if (part == nullptr)
            return nullptr;

        const MWWorld::InventoryStore& inv = mPtr.getClass().getInventoryStore(mPtr);
        MWWorld::ConstContainerStoreIterator weapon = inv.getSlot(MWWorld::InventoryStore::Slot_CarriedRight);
        if (weapon == inv.end() || weapon->getType() != ESM::Weapon::sRecordId)
            return nullptr;

        const ESM::RefId type = weapon->get<ESM::Weapon>()->mBase->mData.mType;
        const ESM::RefId ammoType = MWMechanics::getWeaponType(type)->mAmmoType;
        if (ammoType.empty())
            return nullptr;

        // Try to find and attachment bone in actor's skeleton, otherwise fall back to the ArrowBone in weapon's mesh
        osg::Group* bone = getBoneByName(MWMechanics::getWeaponType(ammoType)->mAttachBone);
        if (bone == nullptr)
        {
            SceneUtil::FindByNameVisitor findVisitor("ArrowBone");
            part->getNode()->accept(findVisitor);
            bone = findVisitor.mFoundNode;
        }
        return bone;
    }

    osg::Node* NpcAnimation::getWeaponNode()
    {
        const PartHolder* const part = mObjectParts[ESM::PRT_Weapon].get();
        if (part == nullptr)
            return nullptr;
        return part->getNode();
    }

    Resource::ResourceSystem* NpcAnimation::getResourceSystem()
    {
        return mResourceSystem;
    }

    void NpcAnimation::enableHeadAnimation(bool enable)
    {
        mHeadAnimationTime->setEnabled(enable);
    }

    void NpcAnimation::setWeaponGroup(const std::string& group, bool relativeDuration)
    {
        mWeaponAnimationTime->setGroup(group, relativeDuration);
    }

    void NpcAnimation::equipmentChanged()
    {
        if (Settings::game().mShieldSheathing)
        {
            ESM::RefId weaponTypeId;
            MWMechanics::getActiveWeapon(mPtr, &weaponTypeId);
            showCarriedLeft(updateCarriedLeftVisible(weaponTypeId));
        }

        updateParts();
    }

    void NpcAnimation::setVampire(bool vampire)
    {
        if (mNpcType == Type_Werewolf) // we can't have werewolf vampires, can we
            return;
        if ((mNpcType == Type_Vampire) != vampire)
        {
            if (mPtr == MWMechanics::getPlayer())
                MWBase::Environment::get().getWorld()->reattachPlayerCamera();
            else
                rebuild();
        }
    }

    void NpcAnimation::setFirstPersonOffset(const osg::Vec3f& offset)
    {
        mFirstPersonOffset = offset;
    }

    void NpcAnimation::updatePtr(const MWWorld::Ptr& updated)
    {
        Animation::updatePtr(updated);
        mHeadAnimationTime->updatePtr(updated);
    }

    // Remember body parts so we only have to search through the store once for each race/gender/viewmode combination
    typedef std::map<std::pair<ESM::RefId, int>, std::vector<const ESM::BodyPart*>> RaceMapping;
    static RaceMapping sRaceMapping;

    const std::vector<const ESM::BodyPart*>& NpcAnimation::getBodyParts(
        const ESM::RefId& race, bool female, bool firstPerson, bool werewolf)
    {
        constexpr int flagFirstPerson = 1 << 1;
        constexpr int flagFemale = 1 << 0;

        int flags = (werewolf ? -1 : 0);
        if (female)
            flags |= flagFemale;
        if (firstPerson)
            flags |= flagFirstPerson;

        RaceMapping::iterator found = sRaceMapping.find(std::make_pair(race, flags));
        if (found != sRaceMapping.end())
            return found->second;
        else
        {
            std::vector<const ESM::BodyPart*>& parts = sRaceMapping[std::make_pair(race, flags)];

            typedef std::multimap<ESM::BodyPart::MeshPart, ESM::PartReferenceType> BodyPartMapType;
            static const BodyPartMapType sBodyPartMap = { { ESM::BodyPart::MP_Neck, ESM::PRT_Neck },
                { ESM::BodyPart::MP_Chest, ESM::PRT_Cuirass }, { ESM::BodyPart::MP_Groin, ESM::PRT_Groin },
                { ESM::BodyPart::MP_Hand, ESM::PRT_RHand }, { ESM::BodyPart::MP_Hand, ESM::PRT_LHand },
                { ESM::BodyPart::MP_Wrist, ESM::PRT_RWrist }, { ESM::BodyPart::MP_Wrist, ESM::PRT_LWrist },
                { ESM::BodyPart::MP_Forearm, ESM::PRT_RForearm }, { ESM::BodyPart::MP_Forearm, ESM::PRT_LForearm },
                { ESM::BodyPart::MP_Upperarm, ESM::PRT_RUpperarm }, { ESM::BodyPart::MP_Upperarm, ESM::PRT_LUpperarm },
                { ESM::BodyPart::MP_Foot, ESM::PRT_RFoot }, { ESM::BodyPart::MP_Foot, ESM::PRT_LFoot },
                { ESM::BodyPart::MP_Ankle, ESM::PRT_RAnkle }, { ESM::BodyPart::MP_Ankle, ESM::PRT_LAnkle },
                { ESM::BodyPart::MP_Knee, ESM::PRT_RKnee }, { ESM::BodyPart::MP_Knee, ESM::PRT_LKnee },
                { ESM::BodyPart::MP_Upperleg, ESM::PRT_RLeg }, { ESM::BodyPart::MP_Upperleg, ESM::PRT_LLeg },
                { ESM::BodyPart::MP_Tail, ESM::PRT_Tail } };

            parts.resize(ESM::PRT_Count, nullptr);

            if (werewolf)
                return parts;

            const MWWorld::ESMStore& store = *MWBase::Environment::get().getESMStore();

            for (const ESM::BodyPart& bodypart : store.get<ESM::BodyPart>())
            {
                if (bodypart.mData.mFlags & ESM::BodyPart::BPF_NotPlayable)
                    continue;
                if (bodypart.mData.mType != ESM::BodyPart::MT_Skin)
                    continue;

                if (!(bodypart.mRace == race))
                    continue;

                const bool partFirstPerson = ESM::isFirstPersonBodyPart(bodypart);

                bool isHand = bodypart.mData.mPart == ESM::BodyPart::MP_Hand
                    || bodypart.mData.mPart == ESM::BodyPart::MP_Wrist
                    || bodypart.mData.mPart == ESM::BodyPart::MP_Forearm
                    || bodypart.mData.mPart == ESM::BodyPart::MP_Upperarm;

                bool isSameGender = isFemalePart(&bodypart) == female;

                /* A fallback for the arms if 1st person is missing:
                 1. Try to use 3d person skin for same gender
                 2. Try to use 1st person skin for male, if female == true
                 3. Try to use 3d person skin for male, if female == true

                 A fallback in another cases: allow to use male bodyparts, if female == true
                */
                if (firstPerson && isHand && !partFirstPerson)
                {
                    // Allow 3rd person skins as a fallback for the arms if 1st person is missing
                    BodyPartMapType::const_iterator bIt
                        = sBodyPartMap.lower_bound(BodyPartMapType::key_type(bodypart.mData.mPart));
                    while (bIt != sBodyPartMap.end() && bIt->first == bodypart.mData.mPart)
                    {
                        // If we have no fallback bodypart now and bodypart is for same gender (1)
                        if (!parts[bIt->second] && isSameGender)
                            parts[bIt->second] = &bodypart;

                        // If we have fallback bodypart for other gender and found fallback for current gender (1)
                        else if (isSameGender && isFemalePart(parts[bIt->second]) != female)
                            parts[bIt->second] = &bodypart;

                        // If we have no fallback bodypart and searching for female bodyparts (3)
                        else if (!parts[bIt->second] && female)
                            parts[bIt->second] = &bodypart;

                        ++bIt;
                    }

                    continue;
                }

                // Don't allow to use podyparts for a different view
                if (partFirstPerson != firstPerson)
                    continue;

                if (female && !isFemalePart(&bodypart))
                {
                    // Allow male parts as fallback for females if female parts are missing
                    BodyPartMapType::const_iterator bIt
                        = sBodyPartMap.lower_bound(BodyPartMapType::key_type(bodypart.mData.mPart));
                    while (bIt != sBodyPartMap.end() && bIt->first == bodypart.mData.mPart)
                    {
                        // If we have no fallback bodypart now
                        if (!parts[bIt->second])
                            parts[bIt->second] = &bodypart;

                        // If we have 3d person fallback bodypart for hand and 1st person fallback found (2)
                        else if (isHand && !ESM::isFirstPersonBodyPart(*parts[bIt->second]) && partFirstPerson)
                            parts[bIt->second] = &bodypart;

                        ++bIt;
                    }

                    continue;
                }

                // Don't allow to use podyparts for another gender
                if (female != isFemalePart(&bodypart))
                    continue;

                // Use properly found bodypart, replacing fallbacks
                BodyPartMapType::const_iterator bIt
                    = sBodyPartMap.lower_bound(BodyPartMapType::key_type(bodypart.mData.mPart));
                while (bIt != sBodyPartMap.end() && bIt->first == bodypart.mData.mPart)
                {
                    parts[bIt->second] = &bodypart;
                    ++bIt;
                }
            }
            return parts;
        }
    }

    void NpcAnimation::setAccurateAiming(bool enabled)
    {
        mAccurateAiming = enabled;
    }

    bool NpcAnimation::isArrowAttached() const
    {
        return mAmmunition != nullptr;
    }

}
