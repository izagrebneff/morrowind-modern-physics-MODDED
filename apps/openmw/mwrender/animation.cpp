#include "animation.hpp"
#include <sstream>
#include <charconv>
#include <cstring>
#include <osg/Image>
#include <osg/Geode>
#include <osg/Geometry>
#include <chrono>
#include <iomanip>
#include <locale>
#include <components/resource/imagemanager.hpp>
#include <components/resource/resourcesystem.hpp>
#include <components/sceneutil/depth.hpp>
#include <components/sceneutil/texturetype.hpp>
#include <osg/ColorMask>
#include <osg/PolygonOffset>
#include <osg/TexMat>
#include <osg/Texture2D>
#include <osg/Texture2DArray>
#include <random>
#include <cctype>
#include <osg/Uniform>
#include <osgUtil/IncrementalCompileOperation>
#include "npcanimation.hpp"
#include <components/sceneutil/decalprojector.hpp>
#include <components/sceneutil/morphgeometry.hpp>
#include <osg/TriangleIndexFunctor>
#include <osgUtil/CullVisitor>

#include <algorithm>
#include <set>
#include <limits>
#include <mutex>
#include <tuple>
#include <memory>

#include <osg/BlendFunc>
#include <osg/ComputeBoundsVisitor>
#include <osg/Matrix>
#include <osg/MatrixTransform>
#include <osg/Switch>

#include <osg/Vec4f>
#include <osgUtil/IntersectionVisitor>
#include <osgUtil/LineSegmentIntersector>
#include <osgParticle/ParticleProcessor>
#include <osgParticle/ParticleSystem>

#include <osgAnimation/Bone>
#include <osgAnimation/UpdateBone>

#include <components/debug/debuglog.hpp>
#include <components/misc/strings/lower.hpp>
#include <components/sceneutil/riggeometry.hpp>

#include <components/resource/animblendrulesmanager.hpp>
#include <components/resource/keyframemanager.hpp>
#include <components/resource/scenemanager.hpp>
#include <components/shader/shadermanager.hpp>
#include <osg/Program>
#include <osg/BufferObject>

#include <components/esm3/loadcont.hpp>
#include <components/esm3/loadarmo.hpp>
#include "../mwworld/inventorystore.hpp"
#include <components/esm3/loadcrea.hpp>
#include <components/esm3/loadmgef.hpp>
#include <components/esm3/loadnpc.hpp>
#include <components/esm3/loadrace.hpp>
#include <components/esm4/loadligh.hpp>

#include <components/misc/constants.hpp>
#include <components/misc/pathhelpers.hpp>
#include <components/misc/resourcehelpers.hpp>

#include <components/vfs/manager.hpp>
#include <components/vfs/pathutil.hpp>
#include <components/vfs/recursivedirectoryiterator.hpp>

#include <components/sceneutil/keyframe.hpp>
#include <components/sceneutil/lightcommon.hpp>
#include <components/sceneutil/lightmanager.hpp>
#include <components/sceneutil/lightutil.hpp>
#include <components/sceneutil/positionattitudetransform.hpp>
#include <components/sceneutil/skeleton.hpp>
#include <components/sceneutil/statesetupdater.hpp>
#include <components/sceneutil/util.hpp>
#include <components/sceneutil/visitor.hpp>

#include <components/settings/values.hpp>

#include "../mwbase/environment.hpp"
#include "../mwbase/luamanager.hpp"
#include "../mwbase/world.hpp"
#include "../mwworld/cellstore.hpp"
#include "../mwworld/class.hpp"
#include "../mwworld/containerstore.hpp"
#include "../mwworld/esmstore.hpp"

#include "../mwmechanics/character.hpp" // FIXME: for MWMechanics::Priority
#include "../mwmechanics/stuckprojectiles.hpp"
#include "../mwmechanics/weapontype.hpp"

#include "actorutil.hpp"
#include "rotatecontroller.hpp"
#include "util.hpp"
#include "vismask.hpp"

namespace
{
    /// Removes all particle systems and related nodes in a subgraph.
    class RemoveParticlesVisitor : public osg::NodeVisitor
    {
    public:
        RemoveParticlesVisitor()
            : osg::NodeVisitor(TRAVERSE_ALL_CHILDREN)
        {
        }

        void apply(osg::Node& node) override
        {
            if (dynamic_cast<osgParticle::ParticleProcessor*>(&node))
                mToRemove.emplace_back(&node);

            traverse(node);
        }

        void apply(osg::Drawable& drw) override
        {
            if (osgParticle::ParticleSystem* partsys = dynamic_cast<osgParticle::ParticleSystem*>(&drw))
                mToRemove.emplace_back(partsys);
        }

        void remove()
        {
            for (osg::Node* node : mToRemove)
            {
                // FIXME: a Drawable might have more than one parent
                if (node->getNumParents())
                    node->getParent(0)->removeChild(node);
            }
            mToRemove.clear();
        }

    private:
        std::vector<osg::ref_ptr<osg::Node>> mToRemove;
    };

    class DayNightCallback : public SceneUtil::NodeCallback<DayNightCallback, osg::Switch*>
    {
    public:
        DayNightCallback()
            : mCurrentState(0)
        {
        }

        void operator()(osg::Switch* node, osg::NodeVisitor* nv)
        {
            unsigned int state = MWBase::Environment::get().getWorld()->getNightDayMode();
            const unsigned int newState = node->getNumChildren() > state ? state : 0;

            if (newState != mCurrentState)
            {
                mCurrentState = newState;
                node->setSingleChildOn(mCurrentState);
            }

            traverse(node, nv);
        }

    private:
        unsigned int mCurrentState;
    };

    class AddSwitchCallbacksVisitor : public osg::NodeVisitor
    {
    public:
        AddSwitchCallbacksVisitor()
            : osg::NodeVisitor(TRAVERSE_ALL_CHILDREN)
        {
        }

        void apply(osg::Switch& switchNode) override
        {
            if (switchNode.getName() == Constants::NightDayLabel)
                switchNode.addUpdateCallback(new DayNightCallback());

            traverse(switchNode);
        }
    };

    class HarvestVisitor : public osg::NodeVisitor
    {
    public:
        HarvestVisitor()
            : osg::NodeVisitor(TRAVERSE_ALL_CHILDREN)
        {
        }

        void apply(osg::Switch& node) override
        {
            if (node.getName() == Constants::HerbalismLabel)
            {
                node.setSingleChildOn(1);
            }

            traverse(node);
        }
    };

    bool equalsParts(std::string_view value, std::string_view s1, std::string_view s2, std::string_view s3 = {})
    {
        if (value.starts_with(s1))
        {
            value = value.substr(s1.size());
            if (value.starts_with(s2))
                return value.substr(s2.size()) == s3;
        }
        return false;
    }

    float calcAnimVelocity(const SceneUtil::TextKeyMap& keys, SceneUtil::KeyframeController* nonaccumctrl,
        const osg::Vec3f& accum, std::string_view groupname)
    {
        float starttime = std::numeric_limits<float>::max();
        float stoptime = 0.0f;

        // Pick the last Loop Stop key and the last Loop Start key.
        // This is required because of broken text keys in AshVampire.nif.
        // It has *two* WalkForward: Loop Stop keys at different times, the first one is used for stopping playback
        // but the animation velocity calculation uses the second one.
        // As result the animation velocity calculation is not correct, and this incorrect velocity must be replicated,
        // because otherwise the Creature's Speed (dagoth uthol) would not be sufficient to move fast enough.
        auto keyiter = keys.rbegin();
        while (keyiter != keys.rend())
        {
            if (equalsParts(keyiter->second, groupname, ": start")
                || equalsParts(keyiter->second, groupname, ": loop start"))
            {
                starttime = keyiter->first;
                break;
            }
            ++keyiter;
        }
        keyiter = keys.rbegin();
        while (keyiter != keys.rend())
        {
            if (equalsParts(keyiter->second, groupname, ": stop"))
                stoptime = keyiter->first;
            else if (equalsParts(keyiter->second, groupname, ": loop stop"))
            {
                stoptime = keyiter->first;
                break;
            }
            ++keyiter;
        }

        if (stoptime > starttime)
        {
            osg::Vec3f startpos = osg::componentMultiply(nonaccumctrl->getTranslation(starttime), accum);
            osg::Vec3f endpos = osg::componentMultiply(nonaccumctrl->getTranslation(stoptime), accum);

            return (startpos - endpos).length() / (stoptime - starttime);
        }

        return 0.0f;
    }

    class GetExtendedBonesVisitor : public osg::NodeVisitor
    {
    public:
        GetExtendedBonesVisitor()
            : osg::NodeVisitor(TRAVERSE_ALL_CHILDREN)
        {
        }

        void apply(osg::Node& node) override
        {
            if (SceneUtil::hasUserDescription(&node, "CustomBone"))
            {
                mFoundBones.emplace_back(&node, node.getParent(0));
                return;
            }

            traverse(node);
        }

        std::vector<std::pair<osg::Node*, osg::Group*>> mFoundBones;
    };

    class RemoveFinishedCallbackVisitor : public SceneUtil::RemoveVisitor
    {
    public:
        bool mHasMagicEffects;

        RemoveFinishedCallbackVisitor()
            : RemoveVisitor()
            , mHasMagicEffects(false)
        {
        }

        void apply(osg::Node& node) override { traverse(node); }

        void apply(osg::MatrixTransform& node) override
        {
            traverse(node);

            osg::Callback* callback = node.getUpdateCallback();
            if (callback)
            {
                // We should remove empty transformation nodes and finished callbacks here
                MWRender::UpdateVfxCallback* vfxCallback = dynamic_cast<MWRender::UpdateVfxCallback*>(callback);
                if (vfxCallback)
                {
                    if (vfxCallback->mFinished)
                        mToRemove.emplace_back(node.asNode(), node.getParent(0));
                    else
                        mHasMagicEffects = true;
                }
            }
        }

        void apply(osg::Geometry&) override {}
    };

    class RemoveCallbackVisitor : public SceneUtil::RemoveVisitor
    {
    public:
        bool mHasMagicEffects;

        RemoveCallbackVisitor()
            : RemoveVisitor()
            , mHasMagicEffects(false)
        {
        }

        RemoveCallbackVisitor(std::string_view effectId)
            : RemoveVisitor()
            , mHasMagicEffects(false)
            , mEffectId(effectId)
        {
        }

        void apply(osg::Node& node) override { traverse(node); }

        void apply(osg::MatrixTransform& node) override
        {
            traverse(node);

            osg::Callback* callback = node.getUpdateCallback();
            if (callback)
            {
                MWRender::UpdateVfxCallback* vfxCallback = dynamic_cast<MWRender::UpdateVfxCallback*>(callback);
                if (vfxCallback)
                {
                    bool toRemove = mEffectId == "" || vfxCallback->mParams.mEffectId == mEffectId;
                    if (toRemove)
                        mToRemove.emplace_back(node.asNode(), node.getParent(0));
                    else
                        mHasMagicEffects = true;
                }
            }
        }

        void apply(osg::Geometry&) override {}

    private:
        std::string_view mEffectId;
    };

    class FindVfxCallbacksVisitor : public osg::NodeVisitor
    {
    public:
        std::vector<MWRender::UpdateVfxCallback*> mCallbacks;

        FindVfxCallbacksVisitor()
            : osg::NodeVisitor(TRAVERSE_ALL_CHILDREN)
        {
        }

        FindVfxCallbacksVisitor(std::string_view effectId)
            : osg::NodeVisitor(TRAVERSE_ALL_CHILDREN)
            , mEffectId(effectId)
        {
        }

        void apply(osg::Node& node) override { traverse(node); }

        void apply(osg::MatrixTransform& node) override
        {
            osg::Callback* callback = node.getUpdateCallback();
            if (callback)
            {
                MWRender::UpdateVfxCallback* vfxCallback = dynamic_cast<MWRender::UpdateVfxCallback*>(callback);
                if (vfxCallback)
                {
                    if (mEffectId == "" || vfxCallback->mParams.mEffectId == mEffectId)
                    {
                        mCallbacks.push_back(vfxCallback);
                    }
                }
            }
            traverse(node);
        }

        void apply(osg::Geometry&) override {}

    private:
        std::string_view mEffectId;
    };

    void assignBoneBlendCallbackRecursive(MWRender::BoneAnimBlendController* controller, osg::Node* parent, bool isRoot)
    {
        // Attempt to cast node to an osgAnimation::Bone
        if (!isRoot && dynamic_cast<osgAnimation::Bone*>(parent))
        {
            // Wrapping in a custom callback object allows for nested callback chaining, otherwise it has link to self
            // issues we need to share the base BoneAnimBlendController as that contains blending information and is
            // guaranteed to update before
            osgAnimation::Bone* bone = static_cast<osgAnimation::Bone*>(parent);
            osg::ref_ptr<osg::Callback> cb = new MWRender::BoneAnimBlendControllerWrapper(controller, bone);

            // Ensure there is no other AnimBlendController - this can happen when using
            // multiple animations with different roots, such as NPC animation
            osg::Callback* updateCb = bone->getUpdateCallback();
            while (updateCb)
            {
                if (dynamic_cast<MWRender::BoneAnimBlendController*>(updateCb))
                {
                    osg::ref_ptr<osg::Callback> nextCb = updateCb->getNestedCallback();
                    bone->removeUpdateCallback(updateCb);
                    updateCb = nextCb;
                }
                else
                {
                    updateCb = updateCb->getNestedCallback();
                }
            }

            // Find UpdateBone callback and bind to just after that (order is important)
            // NOTE: if it doesn't have an UpdateBone callback, we shouldn't be doing blending!
            updateCb = bone->getUpdateCallback();
            while (updateCb)
            {
                if (dynamic_cast<osgAnimation::UpdateBone*>(updateCb))
                {
                    // Override the immediate callback after the UpdateBone
                    osg::ref_ptr<osg::Callback> lastCb = updateCb->getNestedCallback();
                    updateCb->setNestedCallback(cb);
                    if (lastCb)
                        cb->setNestedCallback(lastCb);
                    break;
                }

                updateCb = updateCb->getNestedCallback();
            }
        }

        // Traverse child bones if this is a group
        osg::Group* group = parent->asGroup();
        if (group)
            for (unsigned int i = 0; i < group->getNumChildren(); ++i)
                assignBoneBlendCallbackRecursive(controller, group->getChild(i), false);
    }
}

namespace MWRender
{
    // Keep only immutable source iterators here, never actor-specific scene nodes,
    // controller clones, blend masks or time sources. The observer invalidates an
    // entry if the resource manager evicts/reloads its original keyframe holder.
    struct CompatibleAnimationControllers
    {
        osg::observer_ptr<const SceneUtil::KeyframeHolder> mSource;
        using Iterator = SceneUtil::KeyframeHolder::KeyframeControllerMap::const_iterator;
        std::vector<std::pair<std::string, Iterator>> mControllers;
    };

    struct AnimationCompatibilityCache
    {
        std::map<std::string, std::shared_ptr<const CompatibleAnimationControllers>, std::less<>> mSources;
    };

    namespace
    {
        struct AnimationCompatibilityState
        {
            std::mutex mMutex;
            std::map<std::vector<std::string>, std::shared_ptr<AnimationCompatibilityCache>> mSkeletons;
            // Diagnostics are independent of cache eviction: no repeated warnings
            // for the same model, source and missing bone in the current process.
            std::set<std::tuple<std::string, std::string, std::string>> mReportedMissing;
        };

        AnimationCompatibilityState& animationCompatibilityState()
        {
            static AnimationCompatibilityState state;
            return state;
        }

        std::shared_ptr<AnimationCompatibilityCache> getAnimationCompatibility(const Animation::NodeMap& nodes)
        {
            std::vector<std::string> names;
            names.reserve(nodes.size());
            for (const auto& entry : nodes)
                names.push_back(Misc::StringUtils::lowerCase(entry.first));
            std::sort(names.begin(), names.end());

            auto& state = animationCompatibilityState();
            std::lock_guard lock(state.mMutex);
            if (const auto found = state.mSkeletons.find(names); found != state.mSkeletons.end())
                return found->second;

            // Bound retained layouts. Existing Animation instances keep their
            // own shared entry alive even when the global index is cleared.
            constexpr size_t maxSkeletonLayouts = 128;
            if (state.mSkeletons.size() >= maxSkeletonLayouts)
                state.mSkeletons.clear();
            auto result = std::make_shared<AnimationCompatibilityCache>();
            state.mSkeletons.emplace(std::move(names), result);
            return result;
        }

        std::shared_ptr<const CompatibleAnimationControllers> getCompatibleAnimationControllers(
            AnimationCompatibilityCache& cache, const Animation::NodeMap& nodes,
            const osg::ref_ptr<const SceneUtil::KeyframeHolder>& holder, VFS::Path::NormalizedView filename,
            const std::string& baseModel)
        {
            auto& state = animationCompatibilityState();
            std::lock_guard lock(state.mMutex);
            const std::string path(filename.value());
            if (const auto found = cache.mSources.find(path); found != cache.mSources.end())
            {
                osg::ref_ptr<const SceneUtil::KeyframeHolder> oldSource;
                if (found->second->mSource.lock(oldSource) && oldSource.get() == holder.get())
                    return found->second;
                cache.mSources.erase(found);
            }

            auto result = std::make_shared<CompatibleAnimationControllers>();
            result->mSource = holder.get();
            const auto& controllers = holder->mKeyframeControllers;
            result->mControllers.reserve(controllers.size());
            for (auto it = controllers.cbegin(); it != controllers.cend(); ++it)
            {
                std::string bone = Misc::StringUtils::lowerCase(it->first);
                if (nodes.find(bone) == nodes.end())
                {
                    if (state.mReportedMissing.emplace(baseModel, path, bone).second)
                        Log(Debug::Warning) << "Warning: addAnimSource: can't find bone '" << bone << "' in "
                                            << baseModel << " (referenced by " << filename << ")";
                    continue;
                }
                result->mControllers.emplace_back(std::move(bone), it);
            }

            // Bounded even with very large animation mod lists. Invalidation
            // changes performance only; it cannot suppress valid controllers.
            constexpr size_t maxSourcesPerLayout = 1024;
            if (cache.mSources.size() >= maxSourcesPerLayout)
                cache.mSources.clear();
            cache.mSources.emplace(path, result);
            return result;
        }
    }

    class TransparencyUpdater : public SceneUtil::StateSetUpdater
    {
    public:
        TransparencyUpdater(float actorFade, float alpha)
            : mActorFade(actorFade)
            , mAlpha(alpha)
        {
        }

        void setAlpha(float actorFade, float alpha)
        {
            mActorFade = actorFade;
            mAlpha = alpha;
        }

    protected:
        void setDefaults(osg::StateSet* stateset) override
        {
            osg::BlendFunc* blendfunc(new osg::BlendFunc);
            stateset->setAttributeAndModes(blendfunc, osg::StateAttribute::ON);

            stateset->setRenderingHint(osg::StateSet::TRANSPARENT_BIN);
            stateset->setRenderBinMode(osg::StateSet::OVERRIDE_RENDERBIN_DETAILS);

            stateset->addUniform(new osg::Uniform("alpha", mAlpha));
            stateset->addUniform(new osg::Uniform("actorFade", mActorFade));
        }

        void apply(osg::StateSet* stateset, osg::NodeVisitor* /*nv*/) override
        {
            stateset->getUniform("actorFade")->set(mActorFade);
            stateset->getUniform("alpha")->set(mAlpha);
        }

    private:
        float mActorFade;
        float mAlpha;
    };

    struct Animation::AnimSource
    {
        osg::ref_ptr<const SceneUtil::KeyframeHolder> mKeyframes;

        typedef std::map<std::string, osg::ref_ptr<SceneUtil::KeyframeController>> ControllerMap;

        ControllerMap mControllerMap[sNumBlendMasks];

        const SceneUtil::TextKeyMap& getTextKeys() const;

        osg::ref_ptr<const SceneUtil::AnimBlendRules> mAnimBlendRules;
    };

    void UpdateVfxCallback::operator()(osg::Node* node, osg::NodeVisitor* nv)
    {
        traverse(node, nv);

        if (mFinished)
            return;

        double newTime = nv->getFrameStamp()->getSimulationTime();
        if (mStartingTime == 0)
        {
            mStartingTime = newTime;
            return;
        }

        double duration = newTime - mStartingTime;
        mStartingTime = newTime;

        mParams.mAnimTime->addTime(static_cast<float>(duration));
        if (mParams.mAnimTime->getTime() >= mParams.mMaxControllerLength)
        {
            if (mParams.mLoop)
            {
                // Start from the beginning again; carry over the remainder
                // Not sure if this is actually needed, the controller function might already handle loops
                float remainder = mParams.mAnimTime->getTime() - mParams.mMaxControllerLength;
                mParams.mAnimTime->resetTime(remainder);
            }
            else
            {
                // Hide effect immediately
                node->setNodeMask(0);
                mFinished = true;
            }
        }
    }

    class ResetAccumRootCallback : public SceneUtil::NodeCallback<ResetAccumRootCallback, osg::MatrixTransform*>
    {
    public:
        void operator()(osg::MatrixTransform* transform, osg::NodeVisitor* nv)
        {
            osg::Matrix mat = transform->getMatrix();
            osg::Vec3f position = mat.getTrans();
            position = osg::componentMultiply(mResetAxes, position);
            mat.setTrans(position);
            transform->setMatrix(mat);

            traverse(transform, nv);
        }

        void setAccumulate(const osg::Vec3f& accumulate)
        {
            // anything that accumulates (1.f) should be reset in the callback to (0.f)
            mResetAxes.x() = accumulate.x() != 0.f ? 0.f : 1.f;
            mResetAxes.y() = accumulate.y() != 0.f ? 0.f : 1.f;
            mResetAxes.z() = accumulate.z() != 0.f ? 0.f : 1.f;
        }

    private:
        osg::Vec3f mResetAxes;
    };

    Animation::Animation(
        const MWWorld::Ptr& ptr, osg::ref_ptr<osg::Group> parentNode, Resource::ResourceSystem* resourceSystem)
        : mInsert(std::move(parentNode))
        , mSkeleton(nullptr)
        , mNodeMapCreated(false)
        , mPtr(ptr)
        , mResourceSystem(resourceSystem)
        , mAccumulate(1.f, 1.f, 0.f)
        , mTextKeyListener(nullptr)
        , mHeadYawRadians(0.f)
        , mHeadPitchRadians(0.f)
        , mUpperBodyYawRadians(0.f)
        , mLegsYawRadians(0.f)
        , mBodyPitchRadians(0.f)
        , mHasMagicEffects(false)
        , mAlpha(1.f)
        , mActorFade(1.f)
        , mPlayScriptedOnly(false)
        , mRequiresBoneMap(false)
    {
        for (size_t i = 0; i < sNumBlendMasks; i++)
            mAnimationTimePtr[i] = std::make_shared<AnimationTime>();

        mLightListCallback = new SceneUtil::LightListCallback;
    }

    Animation::~Animation()
    {
        removeFromSceneImpl();
    }

    void Animation::setActive(int active)
    {
        if (mSkeleton)
            mSkeleton->setActive(static_cast<SceneUtil::Skeleton::ActiveType>(active));
    }

    void Animation::updatePtr(const MWWorld::Ptr& ptr)
    {
        mPtr = ptr;
    }

    void Animation::setAccumulation(const osg::Vec3f& accum)
    {
        mAccumulate = accum;

        if (mResetAccumRootCallback)
            mResetAccumRootCallback->setAccumulate(mAccumulate);
    }

    // controllerName is used for Collada animated deforming models
    size_t Animation::detectBlendMask(const osg::Node* node, const std::string& controllerName) const
    {
        static const std::string_view sBlendMaskRoots[sNumBlendMasks] = {
            "", /* Lower body / character root */
            "Bip01 Spine1", /* Torso */
            "Bip01 L Clavicle", /* Left arm */
            "Bip01 R Clavicle", /* Right arm */
        };

        while (node != mObjectRoot)
        {
            const std::string& name = node->getName();
            for (size_t i = 1; i < sNumBlendMasks; i++)
            {
                if (name == sBlendMaskRoots[i] || controllerName == sBlendMaskRoots[i])
                    return i;
            }

            assert(node->getNumParents() > 0);

            node = node->getParent(0);
        }

        return 0;
    }

    const SceneUtil::TextKeyMap& Animation::AnimSource::getTextKeys() const
    {
        return mKeyframes->mTextKeys;
    }

    void Animation::loadAdditionalAnimations(VFS::Path::NormalizedView model, const std::string& baseModel)
    {
        constexpr VFS::Path::NormalizedView meshes("meshes/");
        if (!model.value().starts_with(meshes.value()))
            return;

        std::string path(model.value());

        constexpr VFS::Path::NormalizedView animations("animations/");
        path.replace(0, meshes.value().size(), animations.value());

        const std::string::size_type extensionStart = path.find_last_of(VFS::Path::extensionSeparator);
        if (extensionStart == std::string::npos)
            return;

        path.replace(extensionStart, path.size() - extensionStart, "/");

        constexpr VFS::Path::ExtensionView kf("kf");
        for (const VFS::Path::Normalized& name : mResourceSystem->getVFS()->getRecursiveDirectoryIterator(path))
            if (name.extension() == kf)
                addSingleAnimSource(name, baseModel);
    }

    void Animation::addAnimSource(std::string_view model, const std::string& baseModel)
    {
        constexpr VFS::Path::ExtensionView kf("kf");
        constexpr VFS::Path::ExtensionView nif("nif");

        VFS::Path::Normalized kfname(model);

        if (kfname.extension() == nif)
            kfname.changeExtension(kf);

        addSingleAnimSource(kfname, baseModel);

        if (Settings::game().mUseAdditionalAnimSources)
            loadAdditionalAnimations(kfname, baseModel);
    }

    std::shared_ptr<Animation::AnimSource> Animation::addSingleAnimSource(
        VFS::Path::NormalizedView kfname, const std::string& baseModel)
    {
        if (!mResourceSystem->getVFS()->exists(kfname))
            return nullptr;

        osg::ref_ptr<const SceneUtil::KeyframeHolder> keyframes = mResourceSystem->getKeyframeManager()->get(kfname);

        if (keyframes == nullptr || keyframes->mTextKeys.empty() || keyframes->mKeyframeControllers.empty())
            return nullptr;

        std::shared_ptr<AnimSource> animsrc = std::make_shared<AnimSource>();

        animsrc->mKeyframes = std::move(keyframes);

        const NodeMap& nodeMap = getNodeMap();
        if (!mAnimationCompatibility)
            mAnimationCompatibility = getAnimationCompatibility(nodeMap);
        const auto compatible = getCompatibleAnimationControllers(
            *mAnimationCompatibility, nodeMap, animsrc->mKeyframes, kfname, baseModel);
        for (const auto& [bonename, it] : compatible->mControllers)
        {
            // Nodes and blend masks are specific to this instance. Do not cache
            // them with the source compatibility list.
            const auto found = nodeMap.find(bonename);
            if (found == nodeMap.end())
                continue;
            osg::Node* node = found->second;

            size_t blendMask = detectBlendMask(node, it->second->getName());

            // clone the controller, because each Animation needs its own ControllerSource
            osg::ref_ptr<SceneUtil::KeyframeController> cloned
                = osg::clone(it->second.get(), osg::CopyOp::SHALLOW_COPY);
            cloned->setSource(mAnimationTimePtr[blendMask]);

            animsrc->mControllerMap[blendMask].insert(std::make_pair(bonename, cloned));
        }

        mAnimSources.push_back(animsrc);

        mSupportedDirections.clear();
        for (const std::string& group : mAnimSources.back()->getTextKeys().getGroups())
            mSupportedAnimations.insert(group);

        SceneUtil::AssignControllerSourcesVisitor assignVisitor(mAnimationTimePtr[0]);
        mObjectRoot->accept(assignVisitor);

        // Determine the movement accumulation bone if necessary
        if (!mAccumRoot)
        {
            // Priority matters! bip01 is preferred.
            static const std::initializer_list<std::string_view> accumRootNames = { "bip01", "root bone" };
            NodeMap::const_iterator found = nodeMap.end();
            for (const std::string_view& name : accumRootNames)
            {
                found = nodeMap.find(name);
                if (found == nodeMap.end())
                    continue;
                for (const auto& entry : compatible->mControllers)
                {
                    if (entry.first == name)
                    {
                        mAccumRoot = found->second;
                        break;
                    }
                }
                if (mAccumRoot)
                    break;
            }
        }

        // Get the blending rules
        if (Settings::game().mSmoothAnimTransitions)
        {
            constexpr VFS::Path::ExtensionView yaml("yaml");

            // Note, even if the actual config is .json - we should send a .yaml path to AnimBlendRulesManager, the
            // manager will check for .json if it will not find a specified .yaml file.
            VFS::Path::Normalized blendConfigPath(kfname);
            blendConfigPath.changeExtension(yaml);

            // globalBlendConfigPath is only used with actors! Objects have no default blending.
            constexpr VFS::Path::NormalizedView globalBlendConfigPath("animations/animation-config.yaml");

            osg::ref_ptr<const SceneUtil::AnimBlendRules> blendRules;
            if (mPtr.getClass().isActor())
            {
                blendRules
                    = mResourceSystem->getAnimBlendRulesManager()->getRules(globalBlendConfigPath, blendConfigPath);
                if (blendRules == nullptr)
                    Log(Debug::Warning) << "Unable to find animation blending rules: '" << blendConfigPath << "' or '"
                                        << globalBlendConfigPath << "'";
            }
            else
            {
                blendRules = mResourceSystem->getAnimBlendRulesManager()->getRules(blendConfigPath, blendConfigPath);
            }

            // At this point blendRules will either be nullptr or an AnimBlendRules instance with > 0 rules inside.
            animsrc->mAnimBlendRules = blendRules;
        }

        return animsrc;
    }

    void Animation::clearAnimSources()
    {
        mStates.clear();

        for (size_t i = 0; i < sNumBlendMasks; i++)
            mAnimationTimePtr[i]->setTimePtr(std::shared_ptr<float>());

        mAccumCtrl = nullptr;

        mSupportedAnimations.clear();
        mSupportedDirections.clear();
        mAnimSources.clear();

        mAnimVelocities.clear();
    }

    bool Animation::hasAnimation(std::string_view anim) const
    {
        return mSupportedAnimations.find(anim) != mSupportedAnimations.end();
    }

    bool Animation::isLoopingAnimation(std::string_view group) const
    {
        // In Morrowind, a some animation groups are always considered looping, regardless
        // of loop start/stop keys.
        // To be match vanilla behavior we probably only need to check this list, but we don't
        // want to prevent modded animations with custom group names from looping either.
        static const std::unordered_set<std::string_view> loopingAnimations = { "walkforward", "walkback", "walkleft",
            "walkright", "swimwalkforward", "swimwalkback", "swimwalkleft", "swimwalkright", "runforward", "runback",
            "runleft", "runright", "swimrunforward", "swimrunback", "swimrunleft", "swimrunright", "sneakforward",
            "sneakback", "sneakleft", "sneakright", "turnleft", "turnright", "swimturnleft", "swimturnright",
            "spellturnleft", "spellturnright", "torch", "idle", "idle2", "idle3", "idle4", "idle5", "idle6", "idle7",
            "idle8", "idle9", "idlesneak", "idlestorm", "idleswim", "jump", "inventoryhandtohand",
            "inventoryweapononehand", "inventoryweapontwohand", "inventoryweapontwowide" };
        static const std::vector<std::string_view> shortGroups = MWMechanics::getAllWeaponTypeShortGroups();

        if (getTextKeyTime(std::string(group) + ": loop start") >= 0)
            return true;

        // Most looping animations have variants for each weapon type shortgroup.
        // Just remove the shortgroup instead of enumerating all of the possible animation groupnames.
        // Make sure we pick the longest shortgroup so e.g. "bow" doesn't get picked over "crossbow"
        // when the shortgroup is crossbow.
        std::size_t suffixLength = 0;
        for (std::string_view suffix : shortGroups)
        {
            if (suffix.length() > suffixLength && group.ends_with(suffix))
            {
                suffixLength = suffix.length();
            }
        }
        group.remove_suffix(suffixLength);

        return loopingAnimations.count(group) > 0;
    }

    float Animation::getStartTime(const std::string& groupname) const
    {
        for (AnimSourceList::const_reverse_iterator iter(mAnimSources.rbegin()); iter != mAnimSources.rend(); ++iter)
        {
            const SceneUtil::TextKeyMap& keys = (*iter)->getTextKeys();

            const auto found = keys.findGroupStart(groupname);
            if (found != keys.end())
                return found->first;
        }
        return -1.f;
    }

    float Animation::getTextKeyTime(std::string_view textKey) const
    {
        for (AnimSourceList::const_reverse_iterator iter(mAnimSources.rbegin()); iter != mAnimSources.rend(); ++iter)
        {
            const SceneUtil::TextKeyMap& keys = (*iter)->getTextKeys();

            for (auto iterKey = keys.begin(); iterKey != keys.end(); ++iterKey)
            {
                if (iterKey->second.starts_with(textKey))
                    return iterKey->first;
            }
        }

        return -1.f;
    }

    void Animation::getTextKeyMaps(std::vector<const SceneUtil::TextKeyMap*>& out) const
    {
        for (const auto& source : mAnimSources)
            out.push_back(&source->getTextKeys());
    }

    void Animation::handleTextKey(AnimState& state, std::string_view groupname,
        SceneUtil::TextKeyMap::ConstIterator key, const SceneUtil::TextKeyMap& map)
    {
        std::string_view evt = key->second;

        if (evt.starts_with(groupname) && evt.substr(groupname.size()).starts_with(": "))
        {
            size_t off = groupname.size() + 2;
            if (evt.substr(off) == "loop start")
                state.mLoopStartTime = key->first;
            else if (evt.substr(off) == "loop stop")
                state.mLoopStopTime = key->first;
        }

        try
        {
            if (mTextKeyListener != nullptr)
                mTextKeyListener->handleTextKey(groupname, key, map);
        }
        catch (std::exception& e)
        {
            Log(Debug::Error) << "Error handling text key " << evt << ": " << e.what();
        }
    }

    void Animation::play(std::string_view groupname, const AnimPriority& priority, int blendMask, bool autodisable,
        float speedmult, std::string_view start, std::string_view stop, float startpoint, uint32_t loops,
        bool loopfallback)
    {
        if (!mObjectRoot || mAnimSources.empty())
            return;

        if (groupname.empty())
        {
            resetActiveGroups();
            return;
        }

        AnimStateMap::iterator foundstateiter = mStates.find(groupname);
        if (foundstateiter != mStates.end())
        {
            foundstateiter->second.mPriority = priority;
        }

        AnimStateMap::iterator stateiter = mStates.begin();
        while (stateiter != mStates.end())
        {
            if (stateiter->second.mPriority == priority && stateiter->first != groupname)
            {
                animationEnded(stateiter->second);
                stateiter = mStates.erase(stateiter);
            }
            else
                ++stateiter;
        }

        if (foundstateiter != mStates.end())
        {
            resetActiveGroups();
            return;
        }

        /* Look in reverse; last-inserted source has priority. */
        AnimState state;
        AnimSourceList::reverse_iterator iter(mAnimSources.rbegin());
        for (; iter != mAnimSources.rend(); ++iter)
        {
            const SceneUtil::TextKeyMap& textkeys = (*iter)->getTextKeys();
            if (reset(state, textkeys, groupname, start, stop, startpoint, loopfallback))
            {
                state.mSource = *iter;
                state.mSpeedMult = speedmult;
                state.mLoopCount = loops;
                state.mPlaying = (state.getTime() < state.mStopTime);
                state.mPriority = priority;
                state.mBlendMask = blendMask;
                state.mAutoDisable = autodisable;
                state.mGroupname = groupname;
                state.mStartKey = start;
                state.mStopKey = stop;
                mStates[std::string{ groupname }] = state;

                if (state.mPlaying)
                {
                    auto textkey = textkeys.lowerBound(state.getTime());
                    while (textkey != textkeys.end() && textkey->first <= state.getTime())
                    {
                        handleTextKey(state, groupname, textkey, textkeys);
                        ++textkey;
                    }
                }

                if (state.getTime() >= state.mLoopStopTime && state.mLoopCount > 0)
                {
                    state.mLoopCount--;
                    state.setTime(state.mLoopStartTime);
                    state.mPlaying = true;
                    if (state.getTime() >= state.mLoopStopTime)
                        break;

                    auto textkey = textkeys.lowerBound(state.getTime());
                    while (textkey != textkeys.end() && textkey->first <= state.getTime())
                    {
                        handleTextKey(state, groupname, textkey, textkeys);
                        ++textkey;
                    }
                }

                break;
            }
        }

        resetActiveGroups();
    }

    bool Animation::reset(AnimState& state, const SceneUtil::TextKeyMap& keys, std::string_view groupname,
        std::string_view start, std::string_view stop, float startpoint, bool loopfallback)
    {
        // Look for text keys in reverse. This normally wouldn't matter, but for some reason undeadwolf_2.nif has two
        // separate walkforward keys, and the last one is supposed to be used.
        auto groupend = keys.rbegin();
        for (; groupend != keys.rend(); ++groupend)
        {
            if (groupend->second.starts_with(groupname) && groupend->second.compare(groupname.size(), 2, ": ") == 0)
                break;
        }

        auto startkey = groupend;
        while (startkey != keys.rend() && !equalsParts(startkey->second, groupname, ": ", start))
            ++startkey;
        if (startkey == keys.rend() && start == "loop start")
        {
            startkey = groupend;
            while (startkey != keys.rend() && !equalsParts(startkey->second, groupname, ": start"))
                ++startkey;
        }
        if (startkey == keys.rend())
            return false;

        auto stopkey = groupend;
        std::size_t checkLength = groupname.size() + 2 + stop.size();
        while (stopkey != keys.rend()
            // We have to ignore extra garbage at the end.
            // The Scrib's idle3 animation has "Idle3: Stop." instead of "Idle3: Stop".
            // Why, just why? :(
            && !equalsParts(std::string_view{ stopkey->second }.substr(0, checkLength), groupname, ": ", stop))
            ++stopkey;
        if (stopkey == keys.rend())
            return false;

        if (startkey->first > stopkey->first)
            return false;

        state.mStartTime = startkey->first;
        if (loopfallback)
        {
            state.mLoopStartTime = startkey->first;
            state.mLoopStopTime = stopkey->first;
        }
        else
        {
            state.mLoopStartTime = startkey->first;
            state.mLoopStopTime = std::numeric_limits<float>::max();
        }
        state.mStopTime = stopkey->first;

        state.setTime(state.mStartTime + ((state.mStopTime - state.mStartTime) * startpoint));

        // mLoopStartTime and mLoopStopTime normally get assigned when encountering these keys while playing the
        // animation (see handleTextKey). But if startpoint is already past these keys, or start time is == stop time,
        // we need to assign them now.

        auto key = groupend;
        for (; key != startkey && key != keys.rend(); ++key)
        {
            if (key->first > state.getTime())
                continue;

            if (equalsParts(key->second, groupname, ": loop start"))
                state.mLoopStartTime = key->first;
            else if (equalsParts(key->second, groupname, ": loop stop"))
                state.mLoopStopTime = key->first;
        }

        return true;
    }

    void Animation::setTextKeyListener(TextKeyListener* listener)
    {
        mTextKeyListener = listener;
    }

    std::optional<osg::Matrixf> Animation::getBoneWorldMatrix(std::string_view bone) const
    {
        const auto found = getNodeMap().find(std::string(bone));
        if (found == getNodeMap().end())
            return std::nullopt;
        const osg::NodePathList paths = found->second->getParentalNodePaths();
        if (paths.empty())
            return std::nullopt;
        return osg::computeLocalToWorld(paths.front());
    }

    void Animation::sampleDeathRagdollMotion(float duration)
    {
        // Capture only death animations, not every living actor's skeleton.
        // Subtract pelvis translation: PhysicsSystem already inherits root motion.
        if (!(duration > 0.f && duration <= 0.2f))
        {
            mRagdollPreviousPositions.clear();
            mRagdollBoneVelocities.clear();
            return;
        }
        static constexpr std::string_view bones[] = { "Bip01 Pelvis", "Bip01 Spine1", "Bip01 Head",
            "Bip01 L UpperArm", "Bip01 L Forearm", "Bip01 R UpperArm", "Bip01 R Forearm",
            "Bip01 L Thigh", "Bip01 L Calf", "Bip01 R Thigh", "Bip01 R Calf" };
        std::map<std::string, osg::Vec3f, std::less<>> positions;
        for (std::string_view name : bones)
        {
            const auto world = getBoneWorldMatrix(name);
            if (!world)
            {
                mRagdollPreviousPositions.clear();
                mRagdollBoneVelocities.clear();
                return;
            }
            positions.emplace(std::string(name), world->getTrans());
        }
        const auto pelvis = positions.find("Bip01 Pelvis");
        const auto previousPelvis = mRagdollPreviousPositions.find("Bip01 Pelvis");
        mRagdollBoneVelocities.clear();
        if (previousPelvis != mRagdollPreviousPositions.end())
        {
            const osg::Vec3f rootDelta = pelvis->second - previousPelvis->second;
            for (const auto& [name, position] : positions)
            {
                const auto previous = mRagdollPreviousPositions.find(name);
                if (previous == mRagdollPreviousPositions.end())
                    continue;
                osg::Vec3f velocity = (position - previous->second - rootDelta) / duration;
                // Avoid explosive velocities from looping/death animation discontinuities.
                constexpr float maxRelativeSpeed = 220.f;
                const float speed = velocity.length();
                if (std::isfinite(speed) && speed > maxRelativeSpeed)
                    velocity *= maxRelativeSpeed / speed;
                if (std::isfinite(speed))
                    mRagdollBoneVelocities.emplace(name, velocity);
            }
        }
        mRagdollPreviousPositions = std::move(positions);
    }

    void Animation::setBoneWorldMatrix(std::string_view bone, const osg::Matrixf& world)
    {
        const auto found = getNodeMap().find(std::string(bone));
        if (found == getNodeMap().end())
            return;
        osg::NodePathList paths = found->second->getParentalNodePaths();
        if (paths.empty())
            return;
        osg::NodePath& toParent = paths.front();
        toParent.pop_back();
        found->second->setMatrix(world * osg::Matrixf::inverse(osg::computeLocalToWorld(toParent)));
    }

    void Animation::stopAllAnimations()
    {
        mStates.clear();
        resetActiveGroups();
    }

    namespace
    {
        // Adds the bounds of the meshes under node (in the space matrix takes them to), not going into stopAt.
        void collectMeshBounds(const osg::Node& node, const osg::Matrixf& matrix,
            const std::set<const osg::Node*>* stopAt, osg::BoundingBox& box)
        {
            if (node.getNodeMask() == 0 || (stopAt != nullptr && stopAt->count(&node) != 0))
                return;
            if (const osg::Drawable* drawable = node.asDrawable())
            {
                // Particles (smoke, sparks...) aren't part of the body.
                if (dynamic_cast<const osgParticle::ParticleSystem*>(drawable) != nullptr)
                    return;
                const osg::BoundingBox& bounds = drawable->getBoundingBox();
                if (!bounds.valid())
                    return;
                for (unsigned int i = 0; i < 8; ++i)
                    box.expandBy(bounds.corner(i) * matrix);
                return;
            }
            osg::Matrixf toSpace = matrix;
            if (const osg::Transform* transform = node.asTransform())
            {
                osg::Matrix local;
                transform->computeLocalToWorldMatrix(local, nullptr);
                toSpace = osg::Matrixf(local) * matrix;
            }
            if (const osg::Group* group = node.asGroup())
                for (unsigned int i = 0; i < group->getNumChildren(); ++i)
                    collectMeshBounds(*group->getChild(i), toSpace, stopAt, box);
        }
    }

    std::vector<Animation::RigidPiece> Animation::getRigidPieces() const
    {
        // Only a model of nothing but rigid pieces comes apart: a skinned mesh (the wire between a centurion
        // spider's parts) would stretch between them. (Meshes that change shape in place, like a shalk's, stay on
        // their piece; one that is the whole body, like a kwama forager's, is just one piece.)
        class FindSkins : public osg::NodeVisitor
        {
        public:
            FindSkins()
                : osg::NodeVisitor(TRAVERSE_ALL_CHILDREN)
            {
            }
            void apply(osg::Drawable& drawable) override
            {
                if (dynamic_cast<SceneUtil::RigGeometry*>(&drawable) != nullptr)
                    mFound = true;
            }
            bool mFound = false;
        };
        if (mObjectRoot == nullptr)
            return {};
        FindSkins skins;
        mObjectRoot->accept(skins);
        if (skins.mFound)
            return {};

        std::set<const osg::Node*> nodes;
        for (const auto& [name, node] : getNodeMap())
            nodes.insert(node.get());

        // Each node's own pieces: what is under it, up to the next node.
        std::map<const osg::Node*, std::pair<std::string, osg::BoundingBox>> pieces;
        for (const auto& [name, node] : getNodeMap())
        {
            if (node->getNodeMask() == 0)
                continue;
            osg::BoundingBox bounds;
            for (unsigned int i = 0; i < node->getNumChildren(); ++i)
                collectMeshBounds(*node->getChild(i), osg::Matrixf(), &nodes, bounds);
            if (bounds.valid())
                pieces.emplace(node.get(), std::make_pair(name, bounds));
        }

        // Parents first: by depth in the scene graph.
        struct Entry
        {
            const osg::Node* mNode;
            const osg::Node* mParent;
            int mDepth;
        };
        std::vector<Entry> entries;
        for (const auto& [node, piece] : pieces)
        {
            Entry entry{ node, nullptr, 0 };
            for (const osg::Node* up = node; up->getNumParents() > 0;)
            {
                up = up->getParent(0);
                ++entry.mDepth;
                if (entry.mParent == nullptr && pieces.count(up) != 0)
                    entry.mParent = up;
            }
            entries.push_back(entry);
        }
        std::stable_sort(
            entries.begin(), entries.end(), [](const Entry& a, const Entry& b) { return a.mDepth < b.mDepth; });

        std::vector<RigidPiece> result;
        std::map<const osg::Node*, int> indices;
        for (const Entry& entry : entries)
        {
            const auto& [name, bounds] = pieces[entry.mNode];
            const std::optional<osg::Matrixf> world = getBoneWorldMatrix(name);
            if (!world)
                continue;
            const auto parent = indices.find(entry.mParent);
            indices.emplace(entry.mNode, static_cast<int>(result.size()));
            result.push_back({ name, parent != indices.end() ? parent->second : -1, *world, bounds });
        }
        return result;
    }

    std::vector<Animation::SkinnedBone> Animation::getSkinnedBones() const
    {
        // What each bone moves, over all the skinned meshes.
        class BoundsVisitor : public osg::NodeVisitor
        {
        public:
            BoundsVisitor()
                : osg::NodeVisitor(TRAVERSE_ALL_CHILDREN)
            {
            }

            void apply(osg::Drawable& drawable) override
            {
                const auto* rig = dynamic_cast<const SceneUtil::RigGeometry*>(&drawable);
                if (rig == nullptr)
                    return;
                for (const SceneUtil::RigGeometry::BoneInfo& info : rig->getBoneInfo())
                {
                    if (!info.mBoundSphere.valid())
                        continue;
                    const auto [found, inserted]
                        = mBounds.emplace(Misc::StringUtils::lowerCase(info.mName), info.mBoundSphere);
                    if (!inserted)
                        found->second.expandBy(info.mBoundSphere);
                }
            }

            std::map<std::string, osg::BoundingSpheref> mBounds;
        };

        if (mObjectRoot == nullptr)
            return {};
        BoundsVisitor visitor;
        mObjectRoot->accept(visitor);

        std::map<const osg::Node*, std::string> bones;
        for (const auto& [name, sphere] : visitor.mBounds)
            if (const auto found = getNodeMap().find(name); found != getNodeMap().end())
                bones.emplace(found->second.get(), name);

        // Parents first: by depth in the scene graph.
        struct Entry
        {
            const osg::Node* mNode;
            const osg::Node* mParent;
            int mDepth;
        };
        std::vector<Entry> entries;
        for (const auto& [node, name] : bones)
        {
            Entry entry{ node, nullptr, 0 };
            for (const osg::Node* up = node; up->getNumParents() > 0;)
            {
                up = up->getParent(0);
                ++entry.mDepth;
                if (entry.mParent == nullptr && bones.count(up) != 0)
                    entry.mParent = up;
            }
            entries.push_back(entry);
        }
        std::stable_sort(
            entries.begin(), entries.end(), [](const Entry& a, const Entry& b) { return a.mDepth < b.mDepth; });

        std::vector<SkinnedBone> result;
        std::map<const osg::Node*, int> indices;
        for (const Entry& entry : entries)
        {
            const std::string& name = bones[entry.mNode];
            const std::optional<osg::Matrixf> world = getBoneWorldMatrix(name);
            if (!world)
                continue;
            const osg::BoundingSpheref& sphere = visitor.mBounds[name];
            const auto parent = indices.find(entry.mParent);
            indices.emplace(entry.mNode, static_cast<int>(result.size()));
            result.push_back({ name, parent != indices.end() ? parent->second : -1, *world, sphere.center(),
                sphere.radius() });
        }
        return result;
    }


    namespace
    {
        class BloodMarkedGeometry final : public osg::Geometry
        {
        public:
            BloodMarkedGeometry() = default;
            explicit BloodMarkedGeometry(const osg::Geometry& source)
                : osg::Geometry(source, osg::CopyOp::SHALLOW_COPY)
            {
            }
            BloodMarkedGeometry(const BloodMarkedGeometry& source, const osg::CopyOp& op)
                : osg::Geometry(source, op)
                , undamagedPositions(source.undamagedPositions)
            {
            }
            META_Object(MWRender, BloodMarkedGeometry)
            osg::ref_ptr<SceneUtil::SurfaceDecals> decals;
            osg::ref_ptr<const osg::Vec3Array> undamagedPositions;
            void accept(osg::NodeVisitor& visitor) override
            {
                if (!visitor.validNodeMask(*this))
                    return;
                osg::Geometry::accept(visitor);
                if (decals)
                    if (auto* cull = dynamic_cast<osgUtil::CullVisitor*>(&visitor))
                    {
                        visitor.pushOntoNodePath(this);
                        decals->cull(*this, *cull);
                        visitor.popFromNodePath();
                    }
            }
        };

        struct Triangles
        {
            std::vector<SceneUtil::DecalProjector::Triangle> triangles;
            void operator()(unsigned a, unsigned b, unsigned c) { triangles.push_back({ a, b, c }); }
        };
        struct Surface
        {
            int part = 0;
            unsigned ordinal = 0;
            std::string model;
            osg::ref_ptr<osg::Drawable> drawable;
            osg::ref_ptr<osg::Geometry> source;
            osg::NodePath path;
            osg::Matrixf attachmentMatrix;
            bool gripSurface = false;
            std::vector<SceneUtil::DecalProjector::Triangle> triangles;
            std::uint64_t fingerprint = 0;

            SceneUtil::SurfaceDecals* attach()
            {
                if (auto* rig = dynamic_cast<SceneUtil::RigGeometry*>(drawable.get()))
                    return rig->getOrCreateSurfaceDecals();
                if (auto* morph = dynamic_cast<SceneUtil::MorphGeometry*>(drawable.get()))
                    return morph->getOrCreateSurfaceDecals();
                if (auto* plain = dynamic_cast<BloodMarkedGeometry*>(drawable.get()))
                {
                    if (!plain->decals)
                        plain->decals = new SceneUtil::SurfaceDecals;
                    return plain->decals;
                }
                if (path.size() < 2 || !path[path.size() - 2]->asGroup())
                    return nullptr;
                auto* plain = drawable->asGeometry();
                if (!plain)
                    return nullptr;
                osg::ref_ptr<BloodMarkedGeometry> replacement = new BloodMarkedGeometry(*plain);
                replacement->decals = new SceneUtil::SurfaceDecals;
                auto* parent = path[path.size() - 2]->asGroup();
                if (!parent->replaceChild(drawable, replacement))
                    return nullptr;
                drawable = replacement;
                source = replacement;
                path.back() = replacement;
                return replacement->decals;
            }
        };

        osg::ref_ptr<osg::Geometry> posed(
            const Surface& s, const std::function<std::optional<osg::Matrixf>(std::string_view)>& bones)
        {
            if (auto* rig = dynamic_cast<SceneUtil::RigGeometry*>(s.drawable.get()))
                return rig->snapshotWorldGeometry(s.path, bones, true);
            const auto* source = dynamic_cast<const osg::Vec3Array*>(s.source->getVertexArray());
            if (!source)
                return {};
            osg::ref_ptr<osg::Geometry> result = new osg::Geometry;
            osg::ref_ptr<osg::Vec3Array> vertices = new osg::Vec3Array(*source);
            if (auto* morph = dynamic_cast<SceneUtil::MorphGeometry*>(s.drawable.get()))
            {
                const auto& targets = morph->getMorphTargetList();
                if (!targets.empty())
                {
                    if (targets[0].getOffsets()->size() != vertices->size())
                        return {};
                    *vertices = *targets[0].getOffsets();
                    for (std::size_t i = 1; i < targets.size(); ++i)
                    {
                        if (targets[i].getOffsets()->size() != vertices->size())
                            return {};
                        for (std::size_t j = 0; j < vertices->size(); ++j)
                            (*vertices)[j] += (*targets[i].getOffsets())[j] * targets[i].getWeight();
                    }
                }
            }
            const auto matrix = osg::computeLocalToWorld(s.path);
            for (auto& p : *vertices)
                p = p * matrix;
            result->setVertexArray(vertices);
            return result;
        }

        struct SurfacesVisitor final : osg::NodeVisitor
        {
            std::vector<Surface>& out;
            int part;
            std::string model;
            unsigned ordinal = 0;
            std::size_t attachmentPrefix = 0;
            SurfacesVisitor(std::vector<Surface>& output, int p, std::string m)
                : osg::NodeVisitor(TRAVERSE_ALL_CHILDREN)
                , out(output)
                , part(p)
                , model(std::move(m))
            {
            }
            void collect(osg::Node* root)
            {
                const auto paths = root->getParentalNodePaths();
                if (paths.empty()) return;
                const auto& prefix = paths.front();
                attachmentPrefix = prefix.size() - 1;
                for (std::size_t i = 0; i + 1 < prefix.size(); ++i)
                    pushOntoNodePath(prefix[i]);
                root->accept(*this);
                for (std::size_t i = 0; i + 1 < prefix.size(); ++i)
                    popFromNodePath();
            }
            void apply(osg::Drawable& drawable) override
            {
                Surface s;
                s.part = part;
                s.model = model;
                s.ordinal = ordinal++;
                s.drawable = &drawable;
                s.path = getNodePath();
                if (part == ESM::PRT_Weapon && attachmentPrefix < s.path.size())
                {
                    osg::NodePath local(s.path.begin()+attachmentPrefix,s.path.end());
                    s.attachmentMatrix = osg::computeLocalToWorld(local);
                    for (const auto* node : local)
                    {
                        std::string name = node->getName();
                        std::transform(name.begin(),name.end(),name.begin(),[](unsigned char c){return static_cast<char>(std::tolower(c));});
                        if (name.find("grip") != std::string::npos || name.find("handle") != std::string::npos || name.find("pommel") != std::string::npos || name.find("guard") != std::string::npos)
                            s.gripSurface = true;
                    }
                }
                if (auto* rig = dynamic_cast<SceneUtil::RigGeometry*>(&drawable))
                    s.source = rig->getSourceGeometry();
                else if (auto* morph = dynamic_cast<SceneUtil::MorphGeometry*>(&drawable))
                    s.source = morph->getSourceGeometry();
                else if (typeid(drawable) == typeid(osg::Geometry) || dynamic_cast<BloodMarkedGeometry*>(&drawable))
                    s.source = drawable.asGeometry();
                if (!s.source)
                    return;
                const auto* vertices = dynamic_cast<const osg::Vec3Array*>(s.source->getVertexArray());
                if (!vertices || vertices->empty() || vertices->size() > 65535)
                    return;
                osg::TriangleIndexFunctor<Triangles> functor;
                s.source->accept(functor);
                s.triangles = std::move(functor.triangles);
                std::uint64_t hash = 14695981039346656037ull;
                const auto bytes = [&](const void* data, std::size_t size) {
                    auto* p = static_cast<const unsigned char*>(data);
                    while (size--)
                    {
                        hash ^= *p++;
                        hash *= 1099511628211ull;
                    }
                };
                const auto* fingerprintVertices = vertices;
                if (const auto* rig = dynamic_cast<const SceneUtil::RigGeometry*>(&drawable))
                    if (const auto* original = rig->getUndamagedPositions())
                        fingerprintVertices = original;
                if (const auto* plain = dynamic_cast<const BloodMarkedGeometry*>(&drawable))
                    if (plain->undamagedPositions)
                        fingerprintVertices = plain->undamagedPositions.get();
                for (const auto& p : *fingerprintVertices)
                    for (unsigned i = 0; i < 3; ++i)
                    {
                        const float value = p[i];
                        bytes(&value, sizeof(value));
                    }
                for (const auto& t : s.triangles)
                    for (auto i : t)
                        bytes(&i, sizeof(i));
                s.fingerprint = hash;
                out.push_back(std::move(s));
            }
        };


    }

    namespace
    {
        struct MaterialBloodWound
        {
            osg::Vec4f u, v, plane, colorStyle;
            bool newest = false;
        };

        osg::Vec3f meleeBloodPigment(std::string_view color, bool weapon = false)
        {
            if (color == "magic_fire") return osg::Vec3f(.055f,.028f,.018f);
            if (color == "magic_frost") return osg::Vec3f(.76f,.88f,.98f);
            if (color == "magic_shock") return osg::Vec3f(.16f,.075f,.22f);
            if (color == "magic_poison") return osg::Vec3f(.29f,.56f,.075f);
            if (color == "magic_damage") return osg::Vec3f(.30f,.10f,.42f);
            const auto& cfg = Settings::modernPhysics();
            int value = (weapon ? static_cast<int>(cfg.mWeaponBloodBrightnessRed) : static_cast<int>(cfg.mBloodBrightnessRed));
            if (color == "tx_blood_green.dds") value = (weapon ? static_cast<int>(cfg.mWeaponBloodBrightnessGreen) : static_cast<int>(cfg.mBloodBrightnessGreen));
            if (color == "tx_blood_blue.dds") value = (weapon ? static_cast<int>(cfg.mWeaponBloodBrightnessBlue) : static_cast<int>(cfg.mBloodBrightnessBlue));
            if (color == "tx_blood_gold.dds") value = (weapon ? static_cast<int>(cfg.mWeaponBloodBrightnessGold) : static_cast<int>(cfg.mBloodBrightnessGold));
            if (color == "tx_blood_orange.dds") value = (weapon ? static_cast<int>(cfg.mWeaponBloodBrightnessOrange) : static_cast<int>(cfg.mBloodBrightnessOrange));
            if (color == "tx_blood_dark.dds") value = (weapon ? static_cast<int>(cfg.mWeaponBloodBrightnessDark) : static_cast<int>(cfg.mBloodBrightnessDark));
            int saturation = weapon ? static_cast<int>(cfg.mWeaponBloodSaturationRed) : static_cast<int>(cfg.mBloodSaturationRed);
            if (color == "tx_blood_green.dds") saturation = weapon ? static_cast<int>(cfg.mWeaponBloodSaturationGreen) : static_cast<int>(cfg.mBloodSaturationGreen);
            if (color == "tx_blood_blue.dds") saturation = weapon ? static_cast<int>(cfg.mWeaponBloodSaturationBlue) : static_cast<int>(cfg.mBloodSaturationBlue);
            if (color == "tx_blood_gold.dds") saturation = weapon ? static_cast<int>(cfg.mWeaponBloodSaturationGold) : static_cast<int>(cfg.mBloodSaturationGold);
            if (color == "tx_blood_orange.dds") saturation = weapon ? static_cast<int>(cfg.mWeaponBloodSaturationOrange) : static_cast<int>(cfg.mBloodSaturationOrange);
            if (color == "tx_blood_dark.dds") saturation = weapon ? static_cast<int>(cfg.mWeaponBloodSaturationDark) : static_cast<int>(cfg.mBloodSaturationDark);
            const float brightness = std::clamp(value, 0, 100) / 100.f;
            const float chroma = std::clamp(saturation, 0, 100) / 100.f;
            osg::Vec3f pigment(.46f,.025f,.018f);
            if (color == "tx_blood_blue.dds") pigment = osg::Vec3f(.09f, .24f, .78f);
            if (color == "tx_blood_green.dds") pigment = osg::Vec3f(.12f, .62f, .08f);
            if (color == "tx_blood_gold.dds") pigment = osg::Vec3f(.89f, .65f, .10f);
            if (color == "tx_blood_orange.dds") pigment = osg::Vec3f(.95f, .43f, .035f);
            if (color == "tx_blood_dark.dds") pigment = osg::Vec3f(.09f, .07f, .08f);
            const float gray = pigment.x()*.2126f + pigment.y()*.7152f + pigment.z()*.0722f;
            return (osg::Vec3f(gray,gray,gray)*(1.f-chroma)+pigment*chroma)*brightness;
        }

        std::optional<MaterialBloodWound> materialBloodWound(const Surface& surface,
            const std::vector<SceneUtil::SurfaceDecals::Anchor>& anchors, unsigned style, const std::string& color)
        {
            const auto* vertices = dynamic_cast<const osg::Vec3Array*>(surface.source->getVertexArray());
            if (!vertices || color == "none" || color == "tx_blood_energy.dds" || color == "tx_blood_white.dds") return {};
            float best = std::numeric_limits<float>::infinity();
            std::optional<MaterialBloodWound> result;
            for (std::size_t i = 0; i + 2 < anchors.size(); i += 3)
            {
                osg::Vec3f p[3];
                bool valid = true;
                for (unsigned j = 0; j < 3; ++j)
                {
                    const auto& a = anchors[i+j];
                    if (a.indices[0] >= vertices->size() || a.indices[1] >= vertices->size()
                        || a.indices[2] >= vertices->size()) { valid = false; break; }
                    const auto& x = (*vertices)[a.indices[0]];
                    p[j] = x + ((*vertices)[a.indices[1]] - x) * a.weights.y()
                        + ((*vertices)[a.indices[2]] - x) * a.weights.z();
                }
                if (!valid) continue;
                const osg::Vec3f e1 = p[1] - p[0], e2 = p[2] - p[0];
                osg::Vec3f normal = e1 ^ e2;
                const float area = normal.normalize();
                if (!std::isfinite(area) || area <= 1e-5f) continue;
                const auto center = (anchors[i].uv + anchors[i+1].uv + anchors[i+2].uv) / 3.f;
                const float score = (center - osg::Vec2f(.5f,.5f)).length2();
                if (score >= best) continue;
                const osg::Vec2f du = anchors[i+1].uv - anchors[i].uv;
                const osg::Vec2f dv = anchors[i+2].uv - anchors[i].uv;
                if (std::abs(du.x()*dv.y() - du.y()*dv.x()) < 1e-7f) continue;
                const osg::Vec3f dual1 = (e2 ^ normal) / area;
                const osg::Vec3f dual2 = (normal ^ e1) / area;
                const osg::Vec3f u = dual1 * du.x() + dual2 * dv.x();
                const osg::Vec3f v = dual1 * du.y() + dual2 * dv.y();
                const float gradient = std::max(u.length(), v.length());
                if (!std::isfinite(gradient) || gradient < 1e-6f) continue;
                const float depth = std::clamp(.30f / gradient, .5f, 8.f);
                MaterialBloodWound wound;
                wound.u = osg::Vec4f(u, anchors[i].uv.x() - u*p[0]);
                wound.v = osg::Vec4f(v, anchors[i].uv.y() - v*p[0]);
                wound.plane = osg::Vec4f(normal/depth, -(normal*p[0])/depth);
                wound.colorStyle = osg::Vec4f(meleeBloodPigment(color), static_cast<float>(style));
                best = score;
                result = wound;
            }
            return result;
        }

        const osg::Program* bloodBaseProgram(const Surface& surface)
        {
            for (auto it = surface.path.rbegin(); it != surface.path.rend(); ++it)
                if (const auto* state = (*it)->getStateSet())
                    if (const auto* program = dynamic_cast<const osg::Program*>(state->getAttribute(osg::StateAttribute::PROGRAM)))
                        return program;
            return nullptr;
        }

        osg::Drawable* prepareBloodBindGeometry(Surface& surface)
        {
            constexpr unsigned unit = 6;
            constexpr const char* name = "meleeBloodBindPosition";
            const auto* vertices = dynamic_cast<const osg::Vec3Array*>(surface.source->getVertexArray());
            if (!vertices) return nullptr;
            if (const auto* existing = surface.source->getTexCoordArray(unit))
            {
                if (existing->getName() == name) return surface.drawable.get();
                Log(Debug::Warning) << "[MeleeBlood] Bind coordinate slot 6 already occupied";
                return nullptr;
            }
            if (const auto* rig = dynamic_cast<const SceneUtil::RigGeometry*>(surface.drawable.get()))
                if (const auto* original = rig->getUndamagedPositions())
                    vertices = original;
            if (const auto* plain = dynamic_cast<const BloodMarkedGeometry*>(surface.drawable.get()))
                if (plain->undamagedPositions)
                    vertices = plain->undamagedPositions.get();
            osg::ref_ptr<osg::Vec3Array> bind = new osg::Vec3Array(*vertices);
            bind->setName(name);
            bind->setVertexBufferObject(new osg::VertexBufferObject);
            if (auto* rig = dynamic_cast<SceneUtil::RigGeometry*>(surface.drawable.get()))
                rig->setSharedTexCoordArray(unit, bind);
            else if (auto* morph = dynamic_cast<SceneUtil::MorphGeometry*>(surface.drawable.get()))
            {
                osg::ref_ptr<osg::Geometry> carrier = new osg::Geometry(*surface.source, osg::CopyOp::SHALLOW_COPY);
                carrier->setTexCoordArray(unit, bind, osg::Array::BIND_PER_VERTEX);
                morph->setSourceGeometry(carrier);
                morph->dirty();
            }
            else if (surface.drawable->asGeometry() && surface.path.size() >= 2)
            {
                auto* parent = surface.path[surface.path.size()-2]->asGroup();
                if (!parent) return nullptr;
                if (auto* plain = dynamic_cast<BloodMarkedGeometry*>(surface.drawable.get()))
                {
                    plain->setTexCoordArray(unit, bind, osg::Array::BIND_PER_VERTEX);
                    return plain;
                }
                osg::ref_ptr<osg::Geometry> copy = new osg::Geometry(*surface.source, osg::CopyOp::SHALLOW_COPY);
                copy->setTexCoordArray(unit, bind, osg::Array::BIND_PER_VERTEX);
                if (!parent->replaceChild(surface.drawable, copy)) return nullptr;
                surface.drawable = copy;
                surface.source = copy;
                surface.path.back() = copy.get();
            }
            else return nullptr;
            return surface.drawable.get();
        }
    }

    osg::Texture2D* Animation::getMeleeBloodTexture(Resource::ResourceSystem* resources, unsigned style)
    {
        if (style >= 80) return nullptr;
        static std::map<unsigned, osg::ref_ptr<osg::Texture2D>> textures;
        static std::set<unsigned> missing;
        if (missing.count(style)) return nullptr;
        auto& texture = textures[style];
        if (!texture)
        {
            constexpr const char* legacy[] = {
                "textures/brutal_dm/model_blood_slash.png",
                "textures/brutal_dm/model_blood_small.png",
                "textures/brutal_dm/model_blood_big.png",
                "textures/brutal_dm/model_blood_tiny.png"
            };
            constexpr const char* magicNames[] = {"fire","frost","shock","poison","damage"};
            std::string filename;
            if (style < 20)
                filename = "textures/brutal_dm/model_blood_" + std::to_string(style+1) + ".png";
            else if (style < 35)
                filename = "textures/brutal_dm/magic_" + std::string(magicNames[(style-20)/3]) + "_" + std::to_string((style-20)%3+1) + ".png";
            else if (style >= 70)
            {
                const unsigned index = style - 69;
                filename = "textures/brutal_dm/blood/weapon/weapon_blood_" + std::string(index < 10 ? "0" : "")
                    + std::to_string(index) + ".dds";
            }
            else
            {
                const char* category = style < 45 ? "blade" : style < 55 ? "blunt" : style < 60 ? "pierce" : "unarmed";
                const unsigned index = style < 45 ? style-34 : style < 55 ? style-44 : style < 60 ? style-54 : style-59;
                filename = "textures/brutal_dm/blood/" + std::string(category) + "_" + (index < 10 ? "0" : "")
                    + std::to_string(index) + ".dds";
            }
            VFS::Path::Normalized path(filename);
            if (style < 20 && !resources->getVFS()->exists(path))
                path = VFS::Path::Normalized(legacy[style % 4]);
            if (!resources->getVFS()->exists(path))
            {
                missing.insert(style);
                Log(Debug::Warning) << "[MeleeBlood] Missing texture: " << path.value();
                return nullptr;
            }
            auto image = resources->getImageManager()->getImage(path);
            if (!image) { missing.insert(style); return nullptr; }
            texture = new osg::Texture2D(image);
            texture->setWrap(osg::Texture::WRAP_S, osg::Texture::CLAMP_TO_EDGE);
            texture->setWrap(osg::Texture::WRAP_T, osg::Texture::CLAMP_TO_EDGE);
            resources->getSceneManager()->applyFilterSettings(texture);
            Log(Debug::Info) << "[MeleeBlood] Loaded texture " << path.value();
        }
        return texture.get();
    }

    // Conventional 2D atlas: same sampler and texture target as the working build.
    osg::Texture2D* Animation::getMeleeBloodArray(Resource::ResourceSystem* resources)
    {
        static osg::ref_ptr<osg::Texture2D> atlas;
        if (atlas) return atlas.get();
        const int quality = std::clamp(static_cast<int>(Settings::modernPhysics().mBloodTextureQuality), 0, 3);
        const int tile = 256 << std::min(quality, 2);
        constexpr int cols = 8, rows = 10, pad = 2;
        const auto started = std::chrono::steady_clock::now();
        osg::ref_ptr<osg::Image> image = new osg::Image;
        image->allocateImage(cols*tile, rows*tile, 1, GL_RGBA, GL_UNSIGNED_BYTE);
        std::memset(image->data(), 0, static_cast<std::size_t>(cols)*rows*tile*tile*4);
        for (unsigned style=0; style<80; ++style)
        {
            auto* texture = getMeleeBloodTexture(resources, style);
            const auto* src = texture ? texture->getImage() : nullptr;
            if (!src || src->s()<=0 || src->t()<=0) continue;
            for (int y=pad; y<tile-pad; ++y)
                for (int x=pad; x<tile-pad; ++x)
                {
                    const auto color=src->getColor(static_cast<unsigned>((x-pad)*src->s()/(tile-2*pad)),
                        static_cast<unsigned>((y-pad)*src->t()/(tile-2*pad)));
                    auto* dst=image->data(static_cast<int>(style%cols)*tile+x,static_cast<int>(style/cols)*tile+y);
                    for (int k=0;k<4;++k) dst[k]=static_cast<unsigned char>(std::clamp(color[k],0.f,1.f)*255.f+.5f);
                }
        }
        atlas=new osg::Texture2D(image);
        atlas->setResizeNonPowerOfTwoHint(false);
        atlas->setWrap(osg::Texture::WRAP_S,osg::Texture::CLAMP_TO_EDGE);
        atlas->setWrap(osg::Texture::WRAP_T,osg::Texture::CLAMP_TO_EDGE);
        atlas->setFilter(osg::Texture::MIN_FILTER,osg::Texture::LINEAR);
        atlas->setFilter(osg::Texture::MAG_FILTER,osg::Texture::LINEAR);
        Log(Debug::Info) << "[MeleeBlood] Prepared 2D atlas " << cols*tile << "x" << rows*tile
            << " in " << std::chrono::duration<double>(std::chrono::steady_clock::now()-started).count() << " s";
        return atlas.get();
    }

    namespace
    {
        // Queue resource compilation without attaching anything to the visible actor.
        void queueBloodCompile(Resource::ResourceSystem* resources, osg::StateSet* state)
        {
            auto* compile = resources->getSceneManager()->getIncrementalCompileOperation();
            if (!compile) return;
            osg::ref_ptr<osg::Geometry> geometry = new osg::Geometry;
            osg::ref_ptr<osg::Vec3Array> vertices = new osg::Vec3Array;
            vertices->push_back(osg::Vec3f(0,0,0));
            vertices->push_back(osg::Vec3f(1,0,0));
            vertices->push_back(osg::Vec3f(0,1,0));
            geometry->setVertexArray(vertices);
            geometry->addPrimitiveSet(new osg::DrawArrays(GL_TRIANGLES,0,3));
            geometry->setStateSet(state);
            osg::ref_ptr<osg::Geode> geode = new osg::Geode;
            geode->addDrawable(geometry);
            compile->add(geode);
        }
    }

    void Animation::preloadMeleeBlood(Resource::ResourceSystem* resources)
    {
        if (!Settings::modernPhysics().mBloodDecals && !Settings::modernPhysics().mWeaponBlood) return;
        try
        {
            auto* array = getMeleeBloodArray(resources);
            if (!array) return;
            osg::ref_ptr<osg::StateSet> state = new osg::StateSet;
            state->setTextureAttributeAndModes(0,array,osg::StateAttribute::ON);
            queueBloodCompile(resources,state);
        }
        catch (const std::exception& error)
        { Log(Debug::Warning) << "[MeleeBlood] Preload failed: " << error.what(); }
    }

    void Animation::prewarmMeleeBloodPrograms()
    {
        if ((!Settings::modernPhysics().mBloodDecals && !Settings::modernPhysics().mWeaponBlood) || mPtr.isEmpty()
            || !mPtr.getClass().isActor() || !mObjectRoot) return;
        try
        {
            std::vector<Surface> surfaces;
            if (const auto* npc = dynamic_cast<const NpcAnimation*>(this))
            {
                for (int part=0; part<ESM::PRT_Count; ++part)
                {
                    if (part==ESM::PRT_Shield || part==ESM::PRT_Hair) continue;
                    if (const auto* holder=npc->getPart(static_cast<ESM::PartReferenceType>(part)))
                    {
                        SurfacesVisitor visitor(surfaces,part,{});
                        visitor.collect(holder->getNode().get());
                    }
                }
            }
            else
            {
                SurfacesVisitor visitor(surfaces,0,{});
                visitor.collect(mObjectRoot.get());
            }
            // ShaderManager retains program identities for the renderer lifetime.
            static std::set<osg::ref_ptr<osg::Program>> queued;
            auto& manager=mResourceSystem->getSceneManager()->getShaderManager();
            for (const auto& surface : surfaces)
            {
                const auto* program=bloodBaseProgram(surface);
                if (!program) continue;
                auto variant=manager.getProgramVariant(program,{{"meleeBloodMaterial","1"}});
                if (!variant || variant.get()==program || !queued.insert(variant).second) continue;
                osg::ref_ptr<osg::StateSet> state=new osg::StateSet;
                state->setAttributeAndModes(variant,osg::StateAttribute::ON);
                queueBloodCompile(mResourceSystem,state);
            }
        }
        catch (const std::exception& error)
        { Log(Debug::Warning) << "[MeleeBlood] Shader prewarm failed: " << error.what(); }
    }

    namespace
    {
        bool dentRigidSurface(Surface& surface, const osg::Vec3Array& worldPositions,
            const osg::Vec3f& contact, float radius, float depth)
        {
            if (dynamic_cast<SceneUtil::MorphGeometry*>(surface.drawable.get()) || surface.path.size() < 2)
                return false;
            auto* geometry = surface.drawable->asGeometry();
            auto* parent = surface.path[surface.path.size() - 2]->asGroup();
            if (!geometry || !parent) return false;
            const auto* current = dynamic_cast<const osg::Vec3Array*>(geometry->getVertexArray());
            const auto* normals = dynamic_cast<const osg::Vec3Array*>(geometry->getNormalArray());
            const auto* marked = dynamic_cast<const BloodMarkedGeometry*>(geometry);
            const auto* original = marked && marked->undamagedPositions ? marked->undamagedPositions.get() : current;
            if (!current || !normals || !original || current->size() != worldPositions.size()
                || normals->size() != current->size() || original->size() != current->size())
                return false;
            osg::ref_ptr<osg::Vec3Array> changed = new osg::Vec3Array(*current);
            std::vector<bool> affected(current->size(), false);
            bool any = false;
            for (std::size_t i = 0; i < current->size(); ++i)
            {
                const float d2 = (worldPositions[i] - contact).length2();
                if (!std::isfinite(d2) || d2 >= radius * radius) continue;
                auto n = (*normals)[i];
                if (!(n.normalize() > 1e-4f)) continue;
                const float w = 1.f - d2 / (radius * radius);
                auto offset = (*current)[i] - (*original)[i] - n * (depth * w * w);
                const float length = offset.length();
                if (!std::isfinite(length)) continue;
                if (length > 5.f) offset *= 5.f / length;
                (*changed)[i] = (*original)[i] + offset;
                affected[i] = true;
                any = true;
            }
            if (!any) return false;
            // Adjust existing smooth normals by the change in adjacent face normals.
            osg::ref_ptr<osg::Vec3Array> adjusted = new osg::Vec3Array(*normals);
            std::vector<osg::Vec3f> delta(current->size());
            std::vector<unsigned> counts(current->size(), 0);
            for (const auto& tri : surface.triangles)
            {
                const auto i = tri[0], j = tri[1], k = tri[2];
                if (i >= current->size() || j >= current->size() || k >= current->size()
                    || (!affected[i] && !affected[j] && !affected[k])) continue;
                auto before = ((*current)[j] - (*current)[i]) ^ ((*current)[k] - (*current)[i]);
                auto after = ((*changed)[j] - (*changed)[i]) ^ ((*changed)[k] - (*changed)[i]);
                if (!(before.normalize() > 1e-6f) || !(after.normalize() > 1e-6f)) continue;
                for (const auto index : {i, j, k})
                {
                    delta[index] += after - before;
                    ++counts[index];
                }
            }
            for (std::size_t i = 0; i < counts.size(); ++i)
                if (counts[i])
                {
                    auto n = (*normals)[i] + delta[i] / static_cast<float>(counts[i]);
                    if (n.normalize() > 1e-4f) (*adjusted)[i] = n;
                }
            osg::ref_ptr<BloodMarkedGeometry> replacement = new BloodMarkedGeometry(*geometry);
            replacement->undamagedPositions = original;
            if (marked) replacement->decals = marked->decals;
            changed->setVertexBufferObject(new osg::VertexBufferObject);
            adjusted->setVertexBufferObject(new osg::VertexBufferObject);
            replacement->setVertexArray(changed);
            replacement->setNormalArray(adjusted, osg::Array::BIND_PER_VERTEX);
            replacement->dirtyBound();
            replacement->dirtyGLObjects();
            return parent->replaceChild(surface.drawable, replacement);
        }
    }

    bool Animation::addImpactDeformation(const osg::Vec3f& position, const osg::Vec3f& outward, float damage, bool allowBody)
    {
        const auto& cfg = Settings::modernPhysics();
        const float armorIntensity = std::clamp(static_cast<int>(cfg.mArmorDentIntensity), 0, 200) / 100.f;
        const float bodyIntensity = std::clamp(static_cast<int>(cfg.mBodyDentIntensity), 0, 200) / 100.f;
        auto* npc = dynamic_cast<NpcAnimation*>(this);
        if (!cfg.mDynamicDamage || !mObjectRoot || !std::isfinite(damage) || damage < 4.f
            || ((!cfg.mArmorDents || armorIntensity <= 0.f)
                && (!cfg.mBodyDents || !allowBody || bodyIntensity <= 0.f)))
            return false;
        osg::Vec3f normal = outward;
        if (!(normal.normalize() > 1e-4f))
            return false;
        try
        {
            std::vector<Surface> surfaces;
            if (npc)
            for (int part = 0; part < ESM::PRT_Count; ++part)
            {
                if (part == ESM::PRT_Weapon || part == ESM::PRT_Shield || part == ESM::PRT_Hair)
                    continue;
                if (const auto* holder = npc->getPart(static_cast<ESM::PartReferenceType>(part)))
                {
                    SurfacesVisitor visitor(surfaces, part, {});
                    visitor.collect(holder->getNode().get());
                }
            }
            else if (allowBody && cfg.mBodyDents && cfg.mCreatureDents)
            {
                SurfacesVisitor visitor(surfaces, 0, {});
                visitor.collect(mObjectRoot.get());
            }
            const auto bones = [this](std::string_view name) { return getBoneWorldMatrix(name); };
            const osg::Vec3f origin = position + normal * 45.f;
            const osg::Vec3f ray = -normal;
            float first = 90.f;
            Surface* selected = nullptr;
            osg::ref_ptr<osg::Geometry> selectedPose;
            for (auto& surface : surfaces)
            {
                const auto geometry = posed(surface, bones);
                if (!geometry) continue;
                const auto* vertices = dynamic_cast<const osg::Vec3Array*>(geometry->getVertexArray());
                if (!vertices) continue;
                for (const auto& tri : surface.triangles)
                {
                    if (tri[0] >= vertices->size() || tri[1] >= vertices->size() || tri[2] >= vertices->size())
                        continue;
                    const auto& p = (*vertices)[tri[0]];
                    const auto e1 = (*vertices)[tri[1]] - p;
                    const auto e2 = (*vertices)[tri[2]] - p;
                    const auto h = ray ^ e2;
                    const float det = e1 * h;
                    if (std::abs(det) < 1e-7f) continue;
                    const auto delta = origin - p;
                    const float u = (delta * h) / det;
                    if (u < 0.f || u > 1.f) continue;
                    const auto q = delta ^ e1;
                    const float v = (ray * q) / det;
                    if (v < 0.f || u + v > 1.f) continue;
                    const float t = (e2 * q) / det;
                    if (t < 0.f || t >= first) continue;
                    first = t;
                    selected = &surface;
                    selectedPose = geometry;
                }
            }
            if (!selected || !selectedPose || std::abs(first - 45.f) > 30.f)
                return false;
            auto* rig = dynamic_cast<SceneUtil::RigGeometry*>(selected->drawable.get());
             bool armor = false;
            if (npc)
            {
                const int slot = npc->getSlot(selected->path);
                if (slot >= 0)
                {
                    const auto& inventory = mPtr.getClass().getInventoryStore(mPtr);
                    const auto item = inventory.getSlot(slot);
                    if (item == inventory.end() || item->getType() != ESM::Armor::sRecordId)
                        return false; // do not deform clothing or unrelated equipment
                    armor = true;
                }
            }
            if (armor ? (!cfg.mArmorDents || armorIntensity <= 0.f)
                      : (!allowBody || !cfg.mBodyDents || bodyIntensity <= 0.f
                          || (!npc && !cfg.mCreatureDents)))
                return false;
            const auto* vertices = dynamic_cast<const osg::Vec3Array*>(selectedPose->getVertexArray());
            if (!vertices) return false;
            const float radius = armor ? std::clamp(8.f + damage * .15f, 9.f, 19.f)
                                       : std::clamp(5.f + damage * .10f, 6.f, 12.f);
            const float depth = armor ? std::clamp(damage * .065f, .4f, 3.2f) * armorIntensity
                                      : std::clamp(damage * .025f, .15f, 1.0f) * bodyIntensity;
            if (rig)
                return rig->applyInwardDent(*vertices, origin + ray * first, radius, depth);
            return dentRigidSurface(*selected, *vertices, origin + ray * first, radius, depth);
        }
        catch (const std::exception& error)
        {
            Log(Debug::Warning) << "[DynamicDamage] Impact deformation rejected: " << error.what();
            return false;
        }
    }

    bool Animation::addMeleeBlood(const osg::Vec3f& position, const osg::Vec3f& outward,
        std::string_view kind, bool power)
    {
        try
        {
            const bool added = projectMeleeBlood(position, outward, kind, power);
            Log(Debug::Info) << "[MeleeBlood] " << (added ? "Applied material wound" : "Material wound rejected")
                << " actor=" << mPtr.getCellRef().getRefId().serializeText();
            return added;
        }
        catch (const std::exception& error)
        {
            Log(Debug::Warning) << "[MeleeBlood] Material wound rejected: " << error.what();
            return false;
        }
    }

    void Animation::addWeaponBlood(std::string_view color)
    {
        const auto& cfg = Settings::modernPhysics();
        if (!cfg.mWeaponBlood || !getWeaponsShown() || color == "none"
            || color == "tx_blood_white.dds" || color == "tx_blood_energy.dds")
            return;
        static thread_local std::mt19937 rng(std::random_device{}());
        if (std::uniform_int_distribution<int>(1,100)(rng) > std::clamp(static_cast<int>(cfg.mWeaponBloodChance),0,100))
            return;
        mWeaponBloodMarks.emplace_back(std::uniform_int_distribution<unsigned>(70,79)(rng), std::string(color));
        const auto limit = static_cast<std::size_t>(std::clamp(static_cast<int>(cfg.mWeaponBloodLimit),1,12));
        while (mWeaponBloodMarks.size() > limit) mWeaponBloodMarks.erase(mWeaponBloodMarks.begin());
        mMeleeBloodRestored = false;
    }

    void Animation::clearWeaponBlood()
    {
        if (mWeaponBloodMarks.empty()) return;
        mWeaponBloodMarks.clear();
        mMeleeBloodRestored = false;
    }

    bool Animation::restoreMeleeBlood()
    {
        mMeleeBloodRestored = true;
        for (const auto& entry : mMeleeBloodMaterials)
            if (osg::ref_ptr<osg::Drawable> drawable; entry.drawable.lock(drawable)
                && drawable->getStateSet() == entry.applied.get())
                drawable->setStateSet(entry.base.get());
        mMeleeBloodMaterials.clear();
        if (mPtr.isEmpty() || !mPtr.getClass().isActor() || !mObjectRoot) return false;
        const auto& records = mPtr.getRefData().mMeleeBloodRecords;
        if (records.empty() && mWeaponBloodMarks.empty()) return false;
        bool newestApplied = false;
        try
        {
            std::vector<Surface> surfaces;
            if (const auto* npc = dynamic_cast<const NpcAnimation*>(this))
            {
                for (int part = 0; part < ESM::PRT_Count; ++part)
                {
                    if (part == ESM::PRT_Shield || part == ESM::PRT_Hair) continue;
                    if (part == ESM::PRT_Weapon && mWeaponBloodMarks.empty()) continue;
                    if (const auto* holder = npc->getPart(static_cast<ESM::PartReferenceType>(part)))
                    {
                        SurfacesVisitor visitor(surfaces, part, {});
                        visitor.collect(holder->getNode().get());
                    }
                }
            }
            else
            {
                SurfacesVisitor visitor(surfaces, 0, {});
                visitor.collect(mObjectRoot.get());
            }

            std::map<Surface*, std::vector<MaterialBloodWound>> grouped;
            for (std::size_t recordIndex = 0; recordIndex < records.size(); ++recordIndex)
            {
                std::istringstream in(records[recordIndex]);
                in.imbue(std::locale::classic());
                int part;
                unsigned ordinal, style;
                std::uint64_t fingerprint;
                std::size_t count;
                std::string color;
                if (!(in >> part >> ordinal >> fingerprint >> style >> std::quoted(color) >> count)
                    || style >= 70 || color.size() > 64 || count == 0 || count > 3072 || count % 3) continue;
                auto selected = std::find_if(surfaces.begin(), surfaces.end(), [&](const Surface& surface) {
                    return surface.part == part && surface.ordinal == ordinal && surface.fingerprint == fingerprint;
                });
                if (selected == surfaces.end()) continue;
                std::vector<SceneUtil::SurfaceDecals::Anchor> anchors(count);
                bool valid = true;
                for (auto& a : anchors)
                {
                    if (!(in >> a.indices[0] >> a.indices[1] >> a.indices[2]
                        >> a.weights.x() >> a.weights.y() >> a.weights.z() >> a.uv.x() >> a.uv.y()))
                    { valid = false; break; }
                }
                if (!valid) continue;
                auto wound = materialBloodWound(*selected, anchors, style, color);
                if (!wound) continue;
                wound->newest = recordIndex + 1 == records.size();
                auto& wounds = grouped[&*selected];
                if (wounds.size() >= 12) wounds.erase(wounds.begin());
                wounds.push_back(*wound);
            }
            // Use one shared attachment-space bounding box, not one per drawable.
            osg::BoundingBox weaponBounds;
            for (const auto& surface : surfaces)
                if (surface.part == ESM::PRT_Weapon)
                    if (const auto* vertices = dynamic_cast<const osg::Vec3Array*>(surface.source->getVertexArray()))
                    {
                        const osg::Matrixf toWeapon = surface.attachmentMatrix;
                        for (const auto& p : *vertices) weaponBounds.expandBy(p * toWeapon);
                    }
            if (Settings::modernPhysics().mWeaponBlood && getWeaponsShown() && weaponBounds.valid())
                for (auto& surface : surfaces)
                {
                    if (surface.part != ESM::PRT_Weapon || surface.gripSurface || mWeaponBloodMarks.empty()) continue;
                    const auto* vertices = dynamic_cast<const osg::Vec3Array*>(surface.source->getVertexArray());
                    if (!vertices || vertices->empty()) continue;
                    const osg::Matrixf toWeapon = surface.attachmentMatrix;
                    const osg::Vec3f lo(weaponBounds.xMin(),weaponBounds.yMin(),weaponBounds.zMin());
                    const osg::Vec3f hi(weaponBounds.xMax(),weaponBounds.yMax(),weaponBounds.zMax());
                    const osg::Vec3f span = hi-lo;
                    std::array<int,3> axes{0,1,2};
                    std::sort(axes.begin(),axes.end(),[&](int a,int b){return span[a]>span[b];});
                    const int longAxis=axes[0], wideAxis=axes[1];
                    if (span[longAxis]<.01f || span[wideAxis]<.01f) continue;
                    const float intensity = std::clamp(static_cast<int>(Settings::modernPhysics().mWeaponBloodIntensity),0,100)/100.f;
                    if (intensity <= 0.f) continue;
                    auto& wounds=grouped[&surface];
                    for (const auto& [style,color] : mWeaponBloodMarks)
                    {
                        MaterialBloodWound w{};
                        osg::Vec3f u(0,0,0),v(0,0,0);
                        u[wideAxis]=1.f/std::max(span[wideAxis],.01f);
                        // The hand is at the attachment origin: stain the far end.
                        const bool highTip = std::abs(hi[longAxis]) >= std::abs(lo[longAxis]);
                        const float coverage = std::max(span[longAxis]*std::min(intensity,.30f),.01f);
                        v[longAxis]=(highTip ? 1.f : -1.f)/coverage;
                        const float tip = highTip ? hi[longAxis] : lo[longAxis];
                        const float shift=static_cast<float>((style-70)%5)*.09f;
                        const float uOffset=-(u*lo)+shift-.18f;
                        const float vOffset=1.f-v[longAxis]*tip;
                        // Convert shared projection covectors back to each drawable's bind space.
                        const auto localPlane = [&](const osg::Vec3f& axis, float offset) {
                            const osg::Vec3f origin = osg::Vec3f(0,0,0)*toWeapon;
                            return osg::Vec4f((osg::Vec3f(1,0,0)*toWeapon-origin)*axis,
                                (osg::Vec3f(0,1,0)*toWeapon-origin)*axis,
                                (osg::Vec3f(0,0,1)*toWeapon-origin)*axis, origin*axis+offset);
                        };
                        w.u=localPlane(u,uOffset);
                        w.v=localPlane(v,vOffset);
                        w.plane=osg::Vec4f(0,0,0,0);
                        w.colorStyle=osg::Vec4f(meleeBloodPigment(color,true),static_cast<float>(style));
                        wounds.push_back(w);
                    }
                }
            if (grouped.empty()) return false;
            auto& manager = mResourceSystem->getSceneManager()->getShaderManager();
            const int firstUnit = manager.reserveGlobalTextureUnits(Shader::ShaderManager::Slot::MeleeBloodTextures, 4);
            for (auto& [surface, wounds] : grouped)
            {
                std::erase_if(wounds, [&](const MaterialBloodWound& wound) {
                    return getMeleeBloodTexture(mResourceSystem, static_cast<unsigned>(wound.colorStyle.w())) == nullptr;
                });
                if (wounds.empty()) continue;
                auto* atlas = getMeleeBloodArray(mResourceSystem);
                if (!atlas) continue;
                const auto* program = bloodBaseProgram(*surface);
                if (!program)
                {
                    Log(Debug::Warning) << "[MeleeBlood] No base shader on wounded model";
                    continue;
                }
                auto variant = manager.getProgramVariant(program, {{"meleeBloodMaterial", "1"}});
                if (!variant || variant.get() == program)
                {
                    Log(Debug::Warning) << "[MeleeBlood] No distinct material shader variant";
                    continue;
                }
                auto* drawable = prepareBloodBindGeometry(*surface);
                if (!drawable) continue;
                osg::ref_ptr<osg::StateSet> base = drawable->getStateSet();
                osg::ref_ptr<osg::StateSet> state = base ? new osg::StateSet(*base, osg::CopyOp::SHALLOW_COPY)
                    : new osg::StateSet;
                const auto flags = osg::StateAttribute::ON | osg::StateAttribute::OVERRIDE | osg::StateAttribute::PROTECTED;
                state->setAttributeAndModes(variant, flags);
                osg::ref_ptr<osg::Uniform> u = new osg::Uniform(osg::Uniform::FLOAT_VEC4, "meleeBloodU", 12);
                osg::ref_ptr<osg::Uniform> v = new osg::Uniform(osg::Uniform::FLOAT_VEC4, "meleeBloodV", 12);
                osg::ref_ptr<osg::Uniform> plane = new osg::Uniform(osg::Uniform::FLOAT_VEC4, "meleeBloodPlane", 12);
                osg::ref_ptr<osg::Uniform> colors = new osg::Uniform(osg::Uniform::FLOAT_VEC4, "meleeBloodColorStyle", 12);
                for (unsigned i = 0; i < 12; ++i)
                {
                    const MaterialBloodWound w = i < wounds.size() ? wounds[i] : MaterialBloodWound{};
                    u->setElement(i, w.u);
                    v->setElement(i, w.v);
                    plane->setElement(i, w.plane);
                    colors->setElement(i, w.colorStyle);
                }
                state->addUniform(u, flags);
                state->addUniform(v, flags);
                state->addUniform(plane, flags);
                state->addUniform(colors, flags);
                state->addUniform(new osg::Uniform("meleeBloodCount", static_cast<int>(wounds.size())), flags);
                state->setTextureAttributeAndModes(firstUnit, atlas, flags);
                state->addUniform(new osg::Uniform("meleeBloodTex0", firstUnit), flags);
                state->addUniform(new osg::Uniform("meleeBloodTileSize", static_cast<float>(atlas->getTextureWidth()/8)), flags);
                drawable->setStateSet(state);
                mMeleeBloodMaterials.push_back({drawable, base, state});
                for (const auto& wound : wounds) newestApplied |= wound.newest;
                Log(Debug::Info) << "[MeleeBlood] Material shader attached: wounds=" << wounds.size()
                    << " part=" << surface->part << " drawable=" << surface->ordinal;
            }
        }
        catch (const std::exception& error)
        {
            Log(Debug::Warning) << "[MeleeBlood] Material restore rejected: " << error.what();
        }
        return newestApplied;
    }

    void Animation::addMagicDamageMark(int type, float damage, float dt, const osg::Vec3f& outward)
    {
        if (type < 0 || type >= 5 || damage <= 0.f || !std::isfinite(damage) || !mObjectRoot) return;
        auto& elapsed = mMagicMarkTime[type];
        auto& accumulated = mMagicMarkDamage[type];
        auto& sequence = mMagicMarkSequence[type];
        elapsed += std::max(dt, 0.f);
        accumulated += damage;
        // A sustained spell leaves occasional marks, not one for every simulation frame.
        if (sequence != 0 && dt > 0.f && elapsed < 1.0f) return;
        elapsed = 0.f;
        const bool strong = accumulated >= 8.f;
        accumulated = 0.f;
        const auto direction = outward.length2() > .001f ? outward : osg::Vec3f(0,1,0);
        osg::Vec3f side = osg::Vec3f(0,0,1) ^ direction;
        if (side.normalize() < .001f) side.set(1,0,0);
        const auto* base = mPtr.getRefData().getBaseNode();
        if (!base) return;
        const unsigned n = sequence++;
        // Actual world-space skeleton landmarks: chest first, then head, shoulders and hips.
        // Avoid transforming the root's bounding sphere twice (its center is not a world-space hit point).
        static constexpr std::string_view landmarks[] = {
            "Bip01 Spine1", "Bip01 Head", "Bip01 L UpperArm", "Bip01 Spine1",
            "Bip01 R UpperArm", "Bip01 Pelvis", "Bip01 Head", "Bip01 L Thigh", "Bip01 R Thigh"
        };
        osg::Vec3f center;
        float offset = 8.f;
        if (const auto bone = getBoneWorldMatrix(landmarks[n % std::size(landmarks)]))
            center = bone->getTrans();
        else
        {
            // Creatures without humanoid bones: derive center from actual posed mesh in world space.
            std::vector<Surface> surfaces;
            SurfacesVisitor visitor(surfaces, 0, {});
            visitor.collect(mObjectRoot.get());
            osg::BoundingBox bounds;
            const auto bones = [this](std::string_view name) { return getBoneWorldMatrix(name); };
            for (const auto& surface : surfaces)
                if (const auto geometry = posed(surface, bones))
                    if (const auto* vertices = dynamic_cast<const osg::Vec3Array*>(geometry->getVertexArray()))
                        for (const auto& vertex : *vertices) bounds.expandBy(vertex);
            if (!bounds.valid()) return;
            center = bounds.center();
            constexpr float heights[] = {.65f,.85f,.50f,.65f,.35f,.75f};
            center.z() = bounds.zMin() + (bounds.zMax()-bounds.zMin()) * heights[n % std::size(heights)];
            offset = std::clamp((bounds.xMax()-bounds.xMin()+bounds.yMax()-bounds.yMin())*.12f, 3.f, 18.f);
        }
        const osg::Vec3f contact = center + direction * offset;
        projectMeleeBlood(contact, direction, "magic", strong, type);
    }

    bool Animation::projectMeleeBlood(const osg::Vec3f& position, const osg::Vec3f& outward,
        std::string_view kind, bool power, int magicType)
    {
        if (!mObjectRoot)
            return false;
        try
        {
            std::vector<Surface> surfaces;
            if (const auto* npc = dynamic_cast<const NpcAnimation*>(this))
            {
                for (int part = 0; part < ESM::PRT_Count; ++part)
                {
                    if (part == ESM::PRT_Weapon || part == ESM::PRT_Shield || part == ESM::PRT_Hair)
                        continue;
                    if (const auto* holder = npc->getPart(static_cast<ESM::PartReferenceType>(part)))
                    {
                        SurfacesVisitor visitor(surfaces, part, {});
                        visitor.collect(holder->getNode().get());
                    }
                }
            }
            else
            {
                SurfacesVisitor visitor(surfaces, 0, {});
                visitor.collect(mObjectRoot.get());
            }
            const auto bones = [this](std::string_view name) { return getBoneWorldMatrix(name); };
            const bool magical = magicType >= 0;
            osg::Vec3d normal(outward);
            if (normal.normalize() < 1e-8) return false;
            auto tangent = osg::Vec3d(0, 0, 1) ^ normal;
            const double scale = std::clamp(static_cast<int>(Settings::modernPhysics().mBloodSize), 25, 200) / 100.;
            const double size = magical ? 27. * (power ? 1.2 : 1.)
                : (kind == "pierce" ? 14. : kind == "blade" ? 22. : kind == "blunt" ? 24. : 17.) * scale;
            std::vector<std::pair<Surface*, std::vector<osg::Vec3d>>> snapshots;
            osg::BoundingBox bounds;
            for (auto& surface : surfaces)
            {
                const auto geometry = posed(surface, bones);
                if (!geometry) continue;
                const auto* vertices = dynamic_cast<const osg::Vec3Array*>(geometry->getVertexArray());
                if (!vertices || vertices->empty()) continue;
                for (const auto& vertex : *vertices) bounds.expandBy(vertex);
                snapshots.emplace_back(&surface, std::vector<osg::Vec3d>(vertices->begin(), vertices->end()));
            }
            if (!bounds.valid()) return false;
            const double reach = std::clamp(static_cast<double>(bounds.radius())*1.6, 32., 240.);
            const osg::Vec3d rayOrigin = osg::Vec3d(position) + normal*reach;
            const osg::Vec3d ray = -normal;
            osg::Vec3d contact(position), contactNormal(normal);
            Surface* selected = nullptr;
            double first = std::numeric_limits<double>::infinity();
            if (!magical)
                for (const auto& [surface, world] : snapshots)
                    for (const auto& tri : surface->triangles)
                    {
                        if (tri[0]>=world.size() || tri[1]>=world.size() || tri[2]>=world.size()) continue;
                        const auto& p = world[tri[0]];
                        const auto e1 = world[tri[1]]-p, e2 = world[tri[2]]-p;
                        const auto h = ray ^ e2;
                        const double det = e1*h;
                        if (std::abs(det)<1e-9) continue;
                        const auto delta = rayOrigin-p;
                        const double u = (delta*h)/det;
                        if (u<0 || u>1) continue;
                        const auto q = delta ^ e1;
                        const double v = (ray*q)/det;
                        if (v<0 || u+v>1) continue;
                        const double t = (e2*q)/det;
                        if (t<0 || t>2*reach || t>=first) continue;
                        auto n = e1 ^ e2;
                        if (n.normalize()<1e-8) continue;
                        if (n*normal<0) n=-n;
                        first=t;
                        contact=rayOrigin+ray*t;
                        contactNormal=n;
                        selected=surface;
                    }
            if (magical)
            {
                // Existing elemental scorch/frost/etc. marks are not blood.
                SceneUtil::DecalProjector::Result best;
                for (const auto& [surface, world] : snapshots)
                {
                    auto projection = SceneUtil::DecalProjector::project(world, surface->triangles,
                        osg::Vec3d(position), normal, tangent, size, size, 12., 65.);
                    if (!projection.vertices.empty() && projection.distance < best.distance)
                    {
                        best=std::move(projection);
                        selected=surface;
                    }
                }
                if (selected) { contact=best.point; contactNormal=best.normal; }
            }
            if (!selected)
            {
                Log(Debug::Verbose) << "[MeleeBlood] No posed surface on hit ray";
                return false;
            }
            // The very same normal, tangent, origin and dimensions are used on all meshes.
            tangent = osg::Vec3d(0,0,1) ^ contactNormal;
            if (tangent.normalize()<1e-8) tangent.set(1,0,0);
            auto& records = mPtr.getRefData().mMeleeBloodRecords;
            static thread_local std::mt19937 rng(std::random_device{}());
            constexpr const char* magicColors[] = {"magic_fire","magic_frost","magic_shock","magic_poison","magic_damage"};
            const unsigned firstStyle = kind == "blade" ? 35 : kind == "blunt" ? 45 : kind == "pierce" ? 55
                : kind == "unarmed" ? 60 : 35;
            const unsigned style = magical ? 20 + magicType*3 + std::uniform_int_distribution<unsigned>(0,2)(rng)
                : firstStyle + std::uniform_int_distribution<unsigned>(0,kind == "pierce" ? 4 : 9)(rng);
            const std::string color = magicType >= 0 ? magicColors[magicType] : mPtr.getRefData().mMeleeBloodTexture;
            if (color == "none" || color == "tx_blood_energy.dds" || color == "tx_blood_white.dds") return false;
            if (!getMeleeBloodTexture(mResourceSystem, style)) return false;
            const auto groupOf = [](const std::string& record) -> std::uint64_t {
                const auto pos = record.rfind(" @");
                if (pos == std::string::npos) return 0;
                std::uint64_t result = 0;
                const auto parsed = std::from_chars(record.data()+pos+2, record.data()+record.size(), result);
                return parsed.ec == std::errc{} && parsed.ptr == record.data()+record.size() ? result : 0;
            };
            std::uint64_t group = 1;
            for (const auto& record : records) group = std::max(group, groupOf(record)+1);
            const auto save = [&](const Surface& surface, const SceneUtil::DecalProjector::Result& projection) {
                if (projection.vertices.empty()) return;
                std::ostringstream saved;
                saved.imbue(std::locale::classic());
                saved << std::setprecision(std::numeric_limits<float>::max_digits10)
                    << surface.part << ' ' << surface.ordinal << ' ' << surface.fingerprint << ' '
                    << style << ' ' << std::quoted(color) << ' ' << projection.vertices.size();
                for (const auto& v : projection.vertices)
                    saved << ' ' << v.indices[0] << ' ' << v.indices[1] << ' ' << v.indices[2]
                        << ' ' << v.weights.x() << ' ' << v.weights.y() << ' ' << v.weights.z()
                        << ' ' << v.uv.x() << ' ' << v.uv.y();
                saved << " @" << group;
                records.push_back(saved.str());
            };
            unsigned fragments = 0;
            const auto projectSurface = [&](Surface* surface, const std::vector<osg::Vec3d>& world) {
                auto projection = SceneUtil::DecalProjector::project(world, surface->triangles,
                    contact, contactNormal, tangent, size, size, magical ? 7. : 5., size*.8, true);
                if (projection.vertices.empty()) return;
                save(*surface, projection);
                ++fragments;
            };
            for (const auto& [surface, world] : snapshots)
                if (surface != selected) projectSurface(surface, world);
            for (const auto& [surface, world] : snapshots)
                if (surface == selected) projectSurface(surface, world);
            if (!fragments) return false;
            Log(Debug::Verbose) << "[MeleeBlood] Shared projection fragments=" << fragments;
            const auto isMagic = [](const std::string& record) {
                std::istringstream stream(record);
                int part; unsigned ordinal, style; std::uint64_t fingerprint;
                return (stream >> part >> ordinal >> fingerprint >> style) && style >= 20 && style < 35;
            };
            const unsigned limit = magical ? 12 : std::clamp(static_cast<int>(Settings::modernPhysics().mBloodLimit), 1, 12);
            const auto countGroups = [&]() {
                std::set<std::uint64_t> ids;
                unsigned legacy = 0;
                for (const auto& record : records)
                    if (isMagic(record)==magical)
                    {
                        const auto id = groupOf(record);
                        if (id) ids.insert(id); else ++legacy;
                    }
                return ids.size()+legacy;
            };
            while (countGroups() > limit || records.size() > 256)
            {
                auto oldest = std::find_if(records.begin(), records.end(), [&](const auto& r){return isMagic(r)==magical;});
                if (oldest == records.end()) oldest=records.begin();
                const auto id = groupOf(*oldest);
                if (id) std::erase_if(records, [&](const auto& r){return groupOf(r)==id;});
                else records.erase(oldest);
            }
            mPtr.getRefData().setChanged(true);
            return restoreMeleeBlood();
        }
        catch (const std::exception& error)
        {
            Log(Debug::Warning) << "Melee blood projection rejected: " << error.what();
            return false;
        }
    }

    std::optional<Animation::StuckProjectilePlacement> Animation::findStuckProjectilePlacement(
        VFS::Path::NormalizedView model, const osg::Vec3f& hitPosition, const osg::Vec3f& direction,
        std::string_view preferredBone)
    {
        // Contact tracing adapted from incident201/brutal-morrowind, GPLv3,
        // itself based on sunspotdark/morrowind-modern-physics (eb50a40).
        osg::Vec3f flight = direction;
        if (!mInsert || flight.normalize() < 1e-4f)
            return std::nullopt;
        const auto paths = mInsert->getParentalNodePaths();
        if (paths.empty())
            return std::nullopt;
        auto parentPath = paths.front();
        parentPath.pop_back();
        const osg::Matrixf aboveToWorld = osg::computeLocalToWorld(parentPath);
        const osg::Matrixf worldToAbove = osg::Matrixf::inverse(aboveToWorld);
        osg::ref_ptr<osgUtil::LineSegmentIntersector> intersector = new osgUtil::LineSegmentIntersector(
            osgUtil::Intersector::MODEL, (hitPosition - flight * 40.f) * worldToAbove,
            (hitPosition + flight * 90.f) * worldToAbove);
        osgUtil::IntersectionVisitor visitor(intersector);
        visitor.setTraversalMask(~static_cast<unsigned int>(Mask_Effect));
        mInsert->accept(visitor);
        std::optional<osg::Vec3f> surface;
        float nearestSurface = std::numeric_limits<float>::max();
        for (const auto& intersection : intersector->getIntersections())
        {
            bool excluded = false;
            if (const auto* npc = dynamic_cast<const NpcAnimation*>(this))
                for (const auto part : { ESM::PRT_Weapon, ESM::PRT_Shield, ESM::PRT_Hair })
                    if (const auto* holder = npc->getPart(part))
                        if (std::find(intersection.nodePath.begin(), intersection.nodePath.end(),
                                holder->getNode().get()) != intersection.nodePath.end())
                            excluded = true;
            if (excluded)
                continue;
            const osg::Vec3f contact = intersection.getWorldIntersectPoint() * aboveToWorld;
            if (preferredBone.empty())
            {
                surface = contact;
                break;
            }
            // Redirected fatal shots use a surface close to the torso target, not the
            // first limb encountered along the ray through the ragdoll.
            const float distance = (contact - hitPosition).length2();
            if (distance < nearestSurface && distance <= 35.f * 35.f)
            {
                nearestSurface = distance;
                surface = contact;
            }
        }
        // Never show a floating projectile on a collision-only hit.
        if (!surface)
            return std::nullopt;
        const osg::Vec3f tipPosition = *surface + flight * 6.f;

        std::set<std::string> bodyBones;
        for (const SkinnedBone& skinned : getSkinnedBones())
            bodyBones.insert(skinned.mName);
        std::set<const osg::Node*> aboveBody;
        for (const osg::Node* up = mAccumRoot.get(); up != nullptr && up != mInsert.get();
             up = up->getNumParents() > 0 ? up->getParent(0) : nullptr)
            aboveBody.insert(up);

        osg::MatrixTransform* bone = nullptr;
        std::string boneName;
        osg::Matrixf boneToWorld;
        float closest = std::numeric_limits<float>::max();
        for (const auto& [name, node] : getNodeMap())
        {
            if ((!preferredBone.empty()
                    && Misc::StringUtils::lowerCase(name) != Misc::StringUtils::lowerCase(preferredBone))
                || aboveBody.count(node.get()) != 0 || name.find("weapon") != std::string::npos
                || name.find("shield") != std::string::npos || name.find("arrow") != std::string::npos
                || name.find("quiver") != std::string::npos || name.find("camera") != std::string::npos
                || (!bodyBones.empty() && bodyBones.count(Misc::StringUtils::lowerCase(name)) == 0))
                continue;
            const osg::NodePathList paths = node->getParentalNodePaths();
            if (paths.empty())
                continue;
            const osg::Matrixf toWorld = osg::computeLocalToWorld(paths.front());
            const osg::Vec3f bonePosition = toWorld.getTrans();
            const float distance = (bonePosition - tipPosition).length2();
            if (distance < closest)
            {
                closest = distance;
                bone = node.get();
                boneName = name;
                boneToWorld = toWorld;
            }
        }
        if (bone == nullptr)
            return std::nullopt;

        osg::ref_ptr<osg::Node> projectile = mResourceSystem->getSceneManager()->getInstance(model);
        // Its tip is the far end along its Y axis, the direction projectile models point.
        osg::ComputeBoundsVisitor computeBounds;
        projectile->accept(computeBounds);
        constexpr std::array<std::string_view, 6> backwardModels{ "meshes/w/w_knife_iron.nif",
            "meshes/w/w_knife_glass.nif", "meshes/w/w_dart_steel.nif", "meshes/w/w_dart_silver.nif",
            "meshes/w/w_dart_ebony.nif", "meshes/w/w_dart_daedric.nif" };
        const bool backward = std::find(backwardModels.begin(), backwardModels.end(), model.value()) != backwardModels.end();
        const auto& bounds = computeBounds.getBoundingBox();
        const float tip = bounds.valid() ? (backward ? bounds.yMin() : bounds.yMax()) : 0.f;
        const osg::Vec3f modelForward = backward ? -flight : flight;
        osg::Vec3f right = modelForward ^ osg::Z_AXIS;
        if (right.normalize() < 1e-4f)
            right = osg::X_AXIS;
        const osg::Vec3f up = right ^ modelForward;
        const osg::Matrixf rotation(right.x(), right.y(), right.z(), 0.f, modelForward.x(), modelForward.y(),
            modelForward.z(), 0.f, up.x(), up.y(), up.z(), 0.f, 0.f, 0.f, 0.f, 1.f);
        const osg::Vec3f origin = tipPosition - modelForward * tip;
        const osg::Matrixf projectileToWorld = rotation * osg::Matrixf::translate(origin);
        return StuckProjectilePlacement{ boneName, projectileToWorld * osg::Matrixf::inverse(boneToWorld) };
    }

    bool Animation::showStuckProjectile(
        VFS::Path::NormalizedView model, std::string_view boneName, const osg::Matrixf& onBone)
    {
        const NodeMap& nodes = getNodeMap();
        const auto found = nodes.find(std::string(boneName));
        if (found == nodes.end())
            return false;
        osg::ref_ptr<osg::MatrixTransform> attached = new osg::MatrixTransform(onBone);
        // Not part of the body (for where the next one goes in; see findStuckProjectilePlacement), though it shows.
        attached->setNodeMask(Mask_Effect);
        attached->addChild(mResourceSystem->getSceneManager()->getInstance(model));
        found->second->addChild(attached);
        mStuckProjectiles.emplace_back(found->second.get(), attached);
        return true;
    }

    void Animation::removeStuckProjectiles()
    {
        for (const auto& [parent, node] : mStuckProjectiles)
            if (osg::ref_ptr<osg::Group> group; parent.lock(group))
                group->removeChild(node);
        mStuckProjectiles.clear();
    }

    void Animation::attachStuckProjectile(
        VFS::Path::NormalizedView model, const osg::Vec3f& hitPosition, const osg::Vec3f& direction)
    {
        const std::optional<StuckProjectilePlacement> placement
            = findStuckProjectilePlacement(model, hitPosition, direction);
        if (placement)
            attachStuckProjectile(model, *placement);
    }

    void Animation::attachStuckProjectile(VFS::Path::NormalizedView model, const StuckProjectilePlacement& placement)
    {
        if (!showStuckProjectile(model, placement.mBone, placement.mOnBone))
            return;
        constexpr size_t maxStuckProjectiles = 8;
        while (mStuckProjectiles.size() > maxStuckProjectiles)
        {
            const auto& [parent, node] = mStuckProjectiles.front();
            if (osg::ref_ptr<osg::Group> group; parent.lock(group))
                group->removeChild(node);
            mStuckProjectiles.pop_front();
        }
    }

    const Animation::NodeMap& Animation::getNodeMap() const
    {
        if (!mNodeMapCreated && mObjectRoot)
        {
            // If the base of this animation is an osgAnimation, we should map the bones not matrix transforms
            if (mRequiresBoneMap)
            {
                SceneUtil::NodeMapVisitorBoneOnly visitor(mNodeMap);
                mObjectRoot->accept(visitor);
            }
            else
            {
                SceneUtil::NodeMapVisitor visitor(mNodeMap);
                mObjectRoot->accept(visitor);
            }
            mNodeMapCreated = true;
        }
        return mNodeMap;
    }

    template <typename ControllerType>
    inline osg::Callback* Animation::handleBlendTransform(const osg::ref_ptr<osg::Node>& node,
        osg::ref_ptr<SceneUtil::KeyframeController> keyframeController,
        std::map<osg::ref_ptr<osg::Node>, osg::ref_ptr<ControllerType>>& blendControllers,
        const AnimBlendStateData& stateData, const osg::ref_ptr<const SceneUtil::AnimBlendRules>& blendRules,
        const AnimState& active)
    {
        osg::ref_ptr<ControllerType> animController;
        if (blendControllers.contains(node))
        {
            animController = blendControllers.at(node);
            animController->setKeyframeTrack(keyframeController, stateData, blendRules);
        }
        else
        {
            animController = new ControllerType(keyframeController, stateData, blendRules);
            blendControllers.emplace(node, animController);

            if constexpr (std::is_same_v<ControllerType, BoneAnimBlendController>)
                assignBoneBlendCallbackRecursive(animController, node, true);
        }

        keyframeController->mTime = active.mTime;

        osg::Callback* asCallback = animController->getAsCallback();
        if constexpr (std::is_same_v<ControllerType, BoneAnimBlendController>)
        {
            // IMPORTANT: we must gather all transforms at point of change before next update
            // instead of at the root update callback because the root bone may require blending.
            if (animController->getBlendTrigger())
                animController->gatherRecursiveBoneTransforms(static_cast<osgAnimation::Bone*>(node.get()));

            // Register blend callback after the initial animation callback
            node->addUpdateCallback(asCallback);
            mActiveControllers.emplace_back(node, asCallback);

            return keyframeController->getAsCallback();
        }
        else
            return asCallback;
    }

    void Animation::resetActiveGroups()
    {
        // remove all previous external controllers from the scene graph
        for (auto it = mActiveControllers.begin(); it != mActiveControllers.end(); ++it)
        {
            osg::Node* node = it->first;
            node->removeUpdateCallback(it->second);

            // Should be no longer needed with OSG 3.4
            it->second->setNestedCallback(nullptr);
        }

        mActiveControllers.clear();

        mAccumCtrl = nullptr;

        for (size_t blendMask = 0; blendMask < sNumBlendMasks; blendMask++)
        {
            AnimStateMap::const_iterator active = mStates.end();

            AnimStateMap::const_iterator state = mStates.begin();
            for (; state != mStates.end(); ++state)
            {
                if (!state->second.blendMaskContains(blendMask))
                    continue;

                if (active == mStates.end()
                    || active->second.mPriority[(BoneGroup)blendMask] < state->second.mPriority[(BoneGroup)blendMask])
                    active = state;
            }

            mAnimationTimePtr[blendMask]->setTimePtr(
                active == mStates.end() ? std::shared_ptr<float>() : active->second.mTime);

            // add external controllers for the AnimSource active in this blend mask
            if (active != mStates.end())
            {
                std::shared_ptr<AnimSource> animsrc = active->second.mSource;
                const AnimBlendStateData stateData
                    = { .mGroupname = active->second.mGroupname, .mStartKey = active->second.mStartKey };

                for (AnimSource::ControllerMap::iterator it = animsrc->mControllerMap[blendMask].begin();
                     it != animsrc->mControllerMap[blendMask].end(); ++it)
                {
                    osg::ref_ptr<osg::Node> node = getNodeMap().at(
                        it->first); // this should not throw, we already checked for the node existing in addAnimSource

                    const bool useSmoothAnims = Settings::game().mSmoothAnimTransitions;

                    osg::Callback* callback = it->second->getAsCallback();
                    if (useSmoothAnims)
                    {
                        if (dynamic_cast<NifOsg::MatrixTransform*>(node.get()))
                        {
                            callback = handleBlendTransform<NifAnimBlendController>(node, it->second,
                                mAnimBlendControllers, stateData, animsrc->mAnimBlendRules, active->second);
                        }
                        else if (dynamic_cast<osgAnimation::Bone*>(node.get()))
                        {
                            callback = handleBlendTransform<BoneAnimBlendController>(node, it->second,
                                mBoneAnimBlendControllers, stateData, animsrc->mAnimBlendRules, active->second);
                        }
                    }

                    node->addUpdateCallback(callback);
                    mActiveControllers.emplace_back(node, callback);

                    if (blendMask == 0 && node == mAccumRoot)
                    {
                        mAccumCtrl = it->second;

                        // make sure reset is last in the chain of callbacks
                        if (!mResetAccumRootCallback)
                        {
                            mResetAccumRootCallback = new ResetAccumRootCallback;
                            mResetAccumRootCallback->setAccumulate(mAccumulate);
                        }
                        mAccumRoot->addUpdateCallback(mResetAccumRootCallback);
                        mActiveControllers.emplace_back(mAccumRoot, mResetAccumRootCallback);
                    }
                }
            }
        }

        addControllers();
    }

    void Animation::adjustSpeedMult(const std::string& groupname, float speedmult)
    {
        AnimStateMap::iterator state(mStates.find(groupname));
        if (state != mStates.end())
            state->second.mSpeedMult = speedmult;
    }

    bool Animation::isPlaying(std::string_view groupname) const
    {
        AnimStateMap::const_iterator state(mStates.find(groupname));
        if (state != mStates.end())
            return state->second.mPlaying;
        return false;
    }

    bool Animation::getInfo(std::string_view groupname, float* complete, float* speedmult, uint32_t* loopcount) const
    {
        AnimStateMap::const_iterator iter = mStates.find(groupname);
        if (iter == mStates.end())
        {
            if (complete)
                *complete = 0.0f;
            if (speedmult)
                *speedmult = 0.0f;
            if (loopcount)
                *loopcount = 0;
            return false;
        }

        if (complete)
        {
            *complete = iter->second.getCompletion();
        }
        if (speedmult)
            *speedmult = iter->second.mSpeedMult;

        if (loopcount)
            *loopcount = iter->second.mLoopCount;
        return true;
    }

    std::string_view Animation::getActiveGroup(BoneGroup boneGroup) const
    {
        if (auto timePtr = mAnimationTimePtr[boneGroup]->getTimePtr())
            for (auto& state : mStates)
                if (state.second.mTime == timePtr)
                    return state.first;
        return "";
    }

    float Animation::getCurrentTime(std::string_view groupname) const
    {
        AnimStateMap::const_iterator iter = mStates.find(groupname);
        if (iter == mStates.end())
            return -1.f;

        return iter->second.getTime();
    }

    void Animation::disable(std::string_view groupname)
    {
        AnimStateMap::iterator iter = mStates.find(groupname);
        if (iter != mStates.end())
        {
            animationEnded(iter->second);
            mStates.erase(iter);
        }
        resetActiveGroups();
    }

    float Animation::getVelocity(std::string_view groupname) const
    {
        if (!mAccumRoot)
            return 0.0f;

        std::map<std::string, float>::const_iterator found = mAnimVelocities.find(groupname);
        if (found != mAnimVelocities.end())
            return found->second;

        // Look in reverse; last-inserted source has priority.
        AnimSourceList::const_reverse_iterator animsrc(mAnimSources.rbegin());
        for (; animsrc != mAnimSources.rend(); ++animsrc)
        {
            const SceneUtil::TextKeyMap& keys = (*animsrc)->getTextKeys();
            if (keys.hasGroupStart(groupname))
                break;
        }
        if (animsrc == mAnimSources.rend())
            return 0.0f;

        float velocity = 0.0f;
        const SceneUtil::TextKeyMap& keys = (*animsrc)->getTextKeys();

        const AnimSource::ControllerMap& ctrls = (*animsrc)->mControllerMap[0];
        for (AnimSource::ControllerMap::const_iterator it = ctrls.begin(); it != ctrls.end(); ++it)
        {
            if (Misc::StringUtils::ciEqual(it->first, mAccumRoot->getName()))
            {
                velocity = calcAnimVelocity(keys, it->second, mAccumulate, groupname);
                break;
            }
        }

        // If there's no velocity, keep looking
        if (!(velocity > 1.0f))
        {
            AnimSourceList::const_reverse_iterator animiter = mAnimSources.rbegin();
            while (*animiter != *animsrc)
                ++animiter;

            while (!(velocity > 1.0f) && ++animiter != mAnimSources.rend())
            {
                const SceneUtil::TextKeyMap& keys2 = (*animiter)->getTextKeys();

                const AnimSource::ControllerMap& ctrls2 = (*animiter)->mControllerMap[0];
                for (AnimSource::ControllerMap::const_iterator it = ctrls2.begin(); it != ctrls2.end(); ++it)
                {
                    if (Misc::StringUtils::ciEqual(it->first, mAccumRoot->getName()))
                    {
                        velocity = calcAnimVelocity(keys2, it->second, mAccumulate, groupname);
                        break;
                    }
                }
            }
        }

        mAnimVelocities.emplace(groupname, velocity);

        return velocity;
    }

    void Animation::updatePosition(float oldtime, float newtime, osg::Vec3f& position)
    {
        // Get the difference from the last update, and move the position
        osg::Vec3f off = osg::componentMultiply(mAccumCtrl->getTranslation(newtime), mAccumulate);
        position += off - osg::componentMultiply(mAccumCtrl->getTranslation(oldtime), mAccumulate);
    }

    osg::Vec3f Animation::runAnimation(float duration)
    {
        if (!Settings::modernPhysics().mWeaponBlood && !mWeaponBloodMarks.empty()) clearWeaponBlood();
        if (!mMeleeBloodRestored && mObjectRoot)
        {
            prewarmMeleeBloodPrograms();
            restoreMeleeBlood();
        }
        osg::Vec3f movement(0.f, 0.f, 0.f);
        AnimStateMap::iterator stateiter = mStates.begin();
        while (stateiter != mStates.end())
        {
            AnimState& state = stateiter->second;
            if (mPlayScriptedOnly && !state.mPriority.contains(MWMechanics::Priority_Scripted))
            {
                ++stateiter;
                continue;
            }

            const SceneUtil::TextKeyMap& textkeys = state.mSource->getTextKeys();
            auto textkey = textkeys.upperBound(state.getTime());

            float timepassed = duration * state.mSpeedMult;
            while (state.mPlaying)
            {
                if (!state.shouldLoop())
                {
                    float targetTime = state.getTime() + timepassed;
                    if (textkey == textkeys.end() || textkey->first > targetTime)
                    {
                        if (mAccumCtrl && state.mTime == mAnimationTimePtr[0]->getTimePtr())
                            updatePosition(state.getTime(), targetTime, movement);
                        state.setTime(std::min(targetTime, state.mStopTime));
                    }
                    else
                    {
                        if (mAccumCtrl && state.mTime == mAnimationTimePtr[0]->getTimePtr())
                            updatePosition(state.getTime(), textkey->first, movement);
                        state.setTime(textkey->first);
                    }

                    state.mPlaying = (state.getTime() < state.mStopTime);
                    timepassed = targetTime - state.getTime();

                    while (textkey != textkeys.end() && textkey->first <= state.getTime())
                    {
                        handleTextKey(state, stateiter->first, textkey, textkeys);
                        ++textkey;
                    }
                }
                if (state.shouldLoop())
                {
                    state.mLoopCount--;
                    state.setTime(state.mLoopStartTime);
                    state.mPlaying = true;

                    textkey = textkeys.lowerBound(state.getTime());
                    while (textkey != textkeys.end() && textkey->first <= state.getTime())
                    {
                        handleTextKey(state, stateiter->first, textkey, textkeys);
                        ++textkey;
                    }

                    if (state.getTime() >= state.mLoopStopTime)
                        break;
                }

                if (timepassed <= 0.0f)
                    break;
            }

            if (!state.mPlaying && state.mAutoDisable)
            {
                animationEnded(stateiter->second);
                stateiter = mStates.erase(stateiter);

                resetActiveGroups();
            }
            else
                ++stateiter;
        }

        updateEffects();

        const float epsilon = 0.001f;
        float yawOffset = 0;
        if (mRootController)
        {
            bool enable = std::abs(mLegsYawRadians) > epsilon || std::abs(mBodyPitchRadians) > epsilon;
            mRootController->setEnabled(enable);
            if (enable)
            {
                osg::Quat legYaw = osg::Quat(mLegsYawRadians, osg::Vec3f(0, 0, 1));
                mRootController->setRotate(legYaw * osg::Quat(mBodyPitchRadians, osg::Vec3f(1, 0, 0)));
                yawOffset = mLegsYawRadians;
                // When yawing the root, also update the accumulated movement.
                movement = legYaw * movement;
            }
        }
        if (mSpineController)
        {
            float yaw = mUpperBodyYawRadians - yawOffset;
            bool enable = std::abs(yaw) > epsilon;
            mSpineController->setEnabled(enable);
            if (enable)
            {
                mSpineController->setRotate(osg::Quat(yaw, osg::Vec3f(0, 0, 1)));
                yawOffset = mUpperBodyYawRadians;
            }
        }
        if (mHeadController)
        {
            float yaw = mHeadYawRadians - yawOffset;
            bool enable = (std::abs(mHeadPitchRadians) > epsilon || std::abs(yaw) > epsilon);
            mHeadController->setEnabled(enable);
            if (enable)
                mHeadController->setRotate(
                    osg::Quat(mHeadPitchRadians, osg::Vec3f(1, 0, 0)) * osg::Quat(yaw, osg::Vec3f(0, 0, 1)));
        }

        return movement;
    }

    void Animation::setLoopingEnabled(std::string_view groupname, bool enabled)
    {
        AnimStateMap::iterator state(mStates.find(groupname));
        if (state != mStates.end())
            state->second.mLoopingEnabled = enabled;
    }

    void loadBonesFromFile(
        osg::ref_ptr<osg::Node>& baseNode, VFS::Path::NormalizedView model, Resource::ResourceSystem* resourceSystem)
    {
        const osg::Node* node = resourceSystem->getSceneManager()->getTemplate(model).get();
        osg::ref_ptr<osg::Node> sheathSkeleton(
            const_cast<osg::Node*>(node)); // const-trickery required because there is no const version of NodeVisitor

        GetExtendedBonesVisitor getBonesVisitor;
        sheathSkeleton->accept(getBonesVisitor);
        for (auto& nodePair : getBonesVisitor.mFoundBones)
        {
            SceneUtil::FindByNameVisitor findVisitor(nodePair.second->getName());
            baseNode->accept(findVisitor);

            osg::Group* sheathParent = findVisitor.mFoundNode;
            if (sheathParent)
            {
                osg::Node* copy = static_cast<osg::Node*>(nodePair.first->clone(osg::CopyOp::DEEP_COPY_NODES));
                sheathParent->addChild(copy);
            }
        }
    }

    void injectCustomBones(
        osg::ref_ptr<osg::Node>& node, const std::string& model, Resource::ResourceSystem* resourceSystem)
    {
        if (model.empty())
            return;

        std::string animationPath = model;
        if (animationPath.find("meshes") == 0)
        {
            animationPath.replace(0, 6, "animations");
        }
        animationPath.replace(animationPath.size() - 4, 4, "/");

        for (const VFS::Path::Normalized& name : resourceSystem->getVFS()->getRecursiveDirectoryIterator(animationPath))
        {
            if (Misc::getFileExtension(name) == "nif")
                loadBonesFromFile(node, name, resourceSystem);
        }
    }

    osg::ref_ptr<osg::Node> getModelInstance(Resource::ResourceSystem* resourceSystem, const std::string& model,
        bool baseonly, bool inject, const std::string& defaultSkeleton)
    {
        Resource::SceneManager* sceneMgr = resourceSystem->getSceneManager();
        if (baseonly)
        {
            typedef std::map<std::string, osg::ref_ptr<osg::Node>> Cache;
            static Cache cache;
            Cache::iterator found = cache.find(model);
            if (found == cache.end())
            {
                osg::ref_ptr<osg::Node> created = sceneMgr->getInstance(VFS::Path::toNormalized(model));

                if (inject)
                {
                    injectCustomBones(created, defaultSkeleton, resourceSystem);
                    injectCustomBones(created, model, resourceSystem);
                }

                SceneUtil::CleanObjectRootVisitor removeDrawableVisitor;
                created->accept(removeDrawableVisitor);
                removeDrawableVisitor.remove();

                cache.insert(std::make_pair(model, created));

                return sceneMgr->getInstance(created);
            }
            else
                return sceneMgr->getInstance(found->second);
        }
        else
        {
            osg::ref_ptr<osg::Node> created = sceneMgr->getInstance(VFS::Path::toNormalized(model));

            if (inject)
            {
                injectCustomBones(created, defaultSkeleton, resourceSystem);
                injectCustomBones(created, model, resourceSystem);
            }

            return created;
        }
    }

    void Animation::setObjectRoot(const std::string& model, bool forceskeleton, bool baseonly, bool isCreature)
    {
        osg::ref_ptr<osg::StateSet> previousStateset;
        if (mObjectRoot)
        {
            if (mLightListCallback)
                mObjectRoot->removeCullCallback(mLightListCallback);
            if (mTransparencyUpdater)
                mObjectRoot->removeCullCallback(mTransparencyUpdater);
            previousStateset = mObjectRoot->getStateSet();
            mObjectRoot->getParent(0)->removeChild(mObjectRoot);
        }
        mObjectRoot = nullptr;
        mMeleeBloodRestored = false;
        mMeleeBloodMaterials.clear();
        mSkeleton = nullptr;

        mNodeMap.clear();
        mNodeMapCreated = false;
        mAnimationCompatibility.reset();
        mActiveControllers.clear();
        mAccumRoot = nullptr;
        mAccumCtrl = nullptr;

        std::string defaultSkeleton;
        bool inject = false;

        if (Settings::game().mUseAdditionalAnimSources && mPtr.getClass().isActor())
        {
            if (isCreature)
            {
                MWWorld::LiveCellRef<ESM::Creature>* ref = mPtr.get<ESM::Creature>();
                if (ref->mBase->mFlags & ESM::Creature::Bipedal)
                {
                    defaultSkeleton = Settings::models().mXbaseanim.get().value();
                    inject = true;
                }
            }
            else
            {
                inject = true;
                MWWorld::LiveCellRef<ESM::NPC>* ref = mPtr.get<ESM::NPC>();
                if (!ref->mBase->mModel.empty())
                {
                    // If NPC has a custom animation model attached, we should inject bones from default skeleton for
                    // given race and gender as well Since it is a quite rare case, there should not be a noticable
                    // performance loss Note: consider that player and werewolves have no custom animation files
                    // attached for now
                    const MWWorld::ESMStore& store = *MWBase::Environment::get().getESMStore();
                    const ESM::Race* race = store.get<ESM::Race>().find(ref->mBase->mRace);

                    const bool firstPerson = false;
                    const bool isBeast = (race->mData.mFlags & ESM::Race::Beast) != 0;
                    const bool isFemale = !ref->mBase->isMale();
                    const bool werewolf = false;

                    defaultSkeleton = Misc::ResourceHelpers::correctActorModelPath(
                        VFS::Path::toNormalized(getActorSkeleton(firstPerson, isFemale, isBeast, werewolf)),
                        mResourceSystem->getVFS());
                }
            }
        }

        if (!forceskeleton)
        {
            osg::ref_ptr<osg::Node> created
                = getModelInstance(mResourceSystem, model, baseonly, inject, defaultSkeleton);
            mInsert->addChild(created);
            mObjectRoot = created->asGroup();
            if (!mObjectRoot)
            {
                mInsert->removeChild(created);
                mObjectRoot = new osg::Group;
                mObjectRoot->addChild(created);
                mInsert->addChild(mObjectRoot);
            }
            osg::ref_ptr<SceneUtil::Skeleton> skel = dynamic_cast<SceneUtil::Skeleton*>(mObjectRoot.get());
            if (skel)
                mSkeleton = skel.get();
        }
        else
        {
            osg::ref_ptr<osg::Node> created
                = getModelInstance(mResourceSystem, model, baseonly, inject, defaultSkeleton);
            osg::ref_ptr<SceneUtil::Skeleton> skel = dynamic_cast<SceneUtil::Skeleton*>(created.get());
            if (!skel)
            {
                skel = new SceneUtil::Skeleton;
                skel->addChild(created);
            }
            mSkeleton = skel.get();
            mObjectRoot = skel;
            mInsert->addChild(mObjectRoot);
        }

        // osgAnimation formats with skeletons should have their nodemap be bone instances
        // FIXME: better way to detect osgAnimation here instead of relying on extension?
        mRequiresBoneMap = mSkeleton != nullptr && !Misc::StringUtils::ciEndsWith(model, ".nif");

        if (previousStateset)
            mObjectRoot->setStateSet(previousStateset);

        if (isCreature)
        {
            SceneUtil::RemoveTriBipVisitor removeTriBipVisitor;
            mObjectRoot->accept(removeTriBipVisitor);
            removeTriBipVisitor.remove();
        }

        if (!mLightListCallback)
            mLightListCallback = new SceneUtil::LightListCallback;
        mObjectRoot->addCullCallback(mLightListCallback);
        if (mTransparencyUpdater)
            mObjectRoot->addCullCallback(mTransparencyUpdater);

        // A new body: the projectiles stuck in it go back in.
        if (!mPtr.isEmpty() && mPtr.getClass().isActor())
            MWMechanics::restoreStuckProjectiles(mPtr, *this);
    }

    osg::Group* Animation::getObjectRoot()
    {
        return mObjectRoot.get();
    }

    osg::Group* Animation::getOrCreateObjectRoot()
    {
        if (mObjectRoot)
            return mObjectRoot.get();

        mObjectRoot = new osg::Group;
        mInsert->addChild(mObjectRoot);
        return mObjectRoot.get();
    }

    void Animation::addSpellCastGlow(const osg::Vec4f& color, float glowDuration)
    {
        if (!mGlowUpdater || (mGlowUpdater->isDone() || (mGlowUpdater->isPermanentGlowUpdater() == true)))
        {
            if (mGlowUpdater && mGlowUpdater->isDone())
                mObjectRoot->removeUpdateCallback(mGlowUpdater);

            if (mGlowUpdater && mGlowUpdater->isPermanentGlowUpdater())
            {
                mGlowUpdater->setColor(color);
                mGlowUpdater->setDuration(glowDuration);
            }
            else if (mObjectRoot)
                mGlowUpdater = SceneUtil::addEnchantedGlow(mObjectRoot, mResourceSystem, color, glowDuration);
        }
    }

    void Animation::clearDeathSpellEffect()
    {
        if (mDeathSpellRemaining > 0.f || mDeathSpellLight)
            removeEffect("corpse_death_vfx");
        if (mDeathSpellLight)
        {
            while (mDeathSpellLight->getNumParents() > 0)
                mDeathSpellLight->getParent(0)->removeChild(mDeathSpellLight);
            mDeathSpellLight = nullptr;
        }
        mDeathSpellRemaining = 0.f;
    }

    void Animation::startDeathSpellEffect(const ESM::MagicEffect& effect, std::string_view model, float duration)
    {
        clearDeathSpellEffect();
        if (!mObjectRoot || duration <= 0.f)
            return;
        mDeathSpellDuration = mDeathSpellRemaining = duration;
        const bool fire = effect.mId == ESM::MagicEffect::FireDamage;
        const bool frost = effect.mId == ESM::MagicEffect::FrostDamage;
        const bool shock = effect.mId == ESM::MagicEffect::ShockDamage;
        mDeathSpellFlicker = fire || shock;
        osg::Vec4f color = effect.getColor();
        if (fire) color.set(1.f, 0.35f, 0.08f, 1.f);
        if (frost) color.set(0.35f, 0.7f, 1.f, 1.f);
        if (shock) color.set(0.55f, 0.7f, 1.f, 1.f);
        if (effect.mId == ESM::MagicEffect::Poison) color.set(0.2f, 0.8f, 0.15f, 1.f);
        if (effect.mId == ESM::MagicEffect::AbsorbHealth) color.set(0.9f, 0.12f, 0.15f, 1.f);
        // Frost damage is represented by local material wounds and particles, not a full-body glow.
        osg::Group* parent = mInsert.get();
        std::string_view bone;
        const auto& nodes = getNodeMap();
        const auto spine = nodes.find("bip01 spine1");
        if (spine != nodes.end())
        {
            parent = spine->second;
            bone = "bip01 spine1";
        }
        if (!frost)
        {
            osg::ref_ptr<SceneUtil::Light> light(new SceneUtil::Light);
            light->setDiffuse(color);
            light->setAmbient(osg::Vec4f(0, 0, 0, 1));
            light->setSpecular(color);
            const float radius = fire ? 180.f : 110.f;
            SceneUtil::configureLight(light, radius, mPtr.isInCell() && mPtr.getCell()->getCell()->isExterior());
            mDeathSpellLight = new SceneUtil::LightSource;
            mDeathSpellLight->setNodeMask(Mask_Lighting);
            mDeathSpellLight->setLight(light);
            mDeathSpellLight->setRadius(radius * 3.f);
            parent->addChild(mDeathSpellLight);
        }
        if (!model.empty())
            addEffect(model, "corpse_death_vfx", true, bone, effect.mParticle.getOriginal());
    }

    void Animation::updateDeathSpellEffect(float dt)
    {
        if (mDeathSpellRemaining <= 0.f)
            return;
        mDeathSpellRemaining -= std::max(0.f, dt);
        if (mDeathSpellRemaining <= 0.f)
        {
            clearDeathSpellEffect();
            return;
        }
        if (mDeathSpellLight)
        {
            const float fade = std::min(1.f, mDeathSpellRemaining / (mDeathSpellDuration * 0.4f));
            const float flicker = mDeathSpellFlicker ? 0.85f + 0.15f * std::sin(mDeathSpellRemaining * 37.f) : 1.f;
            mDeathSpellLight->setActorFade(fade * flicker * mActorFade);
        }
    }

    void Animation::addExtraLight(osg::ref_ptr<osg::Group> parent, const SceneUtil::LightCommon& esmLight)
    {
        bool exterior = mPtr.isInCell() && mPtr.getCell()->getCell()->isExterior();

        mExtraLightSource = SceneUtil::addLight(parent, esmLight, Mask_Lighting, exterior);
        mExtraLightSource->setActorFade(mActorFade);
    }

    void Animation::addEffect(std::string_view model, std::string_view effectId, bool loop, std::string_view bonename,
        std::string_view texture, bool useAmbientLight, bool autoTransform, const std::optional<osg::Matrix>& transform)
    {
        if (!mObjectRoot.get())
            return;

        // Early out if we already have this effect
        FindVfxCallbacksVisitor visitor(effectId);
        mInsert->accept(visitor);

        for (std::vector<UpdateVfxCallback*>::iterator it = visitor.mCallbacks.begin(); it != visitor.mCallbacks.end();
             ++it)
        {
            UpdateVfxCallback* callback = *it;

            if (loop && !callback->mFinished && callback->mParams.mLoop && callback->mParams.mBoneName == bonename)
                return;
        }

        EffectParams params;
        params.mModelName = model;
        osg::ref_ptr<osg::Group> parentNode;
        if (bonename.empty())
            parentNode = mInsert;
        else
        {
            NodeMap::const_iterator found = getNodeMap().find(bonename);
            if (found == getNodeMap().end())
                throw std::runtime_error("Can't find bone " + std::string{ bonename });

            parentNode = found->second;
        }

        osg::ref_ptr<osg::MatrixTransform> trans = new osg::MatrixTransform;

        osg::Matrix finalTransform;

        if (!mPtr.getClass().isNpc() && autoTransform)
        {
            osg::Vec3f bounds(MWBase::Environment::get().getWorld()->getHalfExtents(mPtr) * 2.f);
            float scale = std::max({ bounds.x(), bounds.y(), bounds.z() / 2.f }) / 64.f;
            if (scale > 1.f)
                finalTransform = osg::Matrix::scale(scale, scale, scale);
            float offset = 0.f;
            if (bounds.z() < 128.f)
                offset = bounds.z() - 128.f;
            else if (bounds.z() < bounds.x() + bounds.y())
                offset = 128.f - bounds.z();
            if (MWBase::Environment::get().getWorld()->isFlying(mPtr))
                offset /= 20.f;

            finalTransform.setTrans(osg::Vec3f(0.f, 0.f, offset * scale));
        }

        if (transform)
        {
            finalTransform *= (*transform);
        }

        trans->setMatrix(finalTransform);

        parentNode->addChild(trans);

        osg::ref_ptr<osg::Node> node
            = mResourceSystem->getSceneManager()->getInstance(VFS::Path::toNormalized(model), trans);

        if (useAmbientLight)
        {
            // Morrowind has a white ambient light attached to the root VFX node of the scenegraph
            SceneUtil::configureSunAmbientOverride(osg::Vec4f(1, 1, 1, 1), node->getOrCreateStateSet());
            node->getOrCreateStateSet()->addUniform(new osg::Uniform("alpha", 1.f), osg::StateAttribute::ON);
        }

        mResourceSystem->getSceneManager()->setUpNormalsRTForStateSet(node->getOrCreateStateSet(), false);

        SceneUtil::FindMaxControllerLengthVisitor findMaxLengthVisitor;
        node->accept(findMaxLengthVisitor);

        node->setNodeMask(Mask_Effect);

        params.mMaxControllerLength = findMaxLengthVisitor.getMaxLength();
        params.mLoop = loop;
        params.mEffectId = effectId;
        params.mBoneName = bonename;
        params.mAnimTime = std::make_shared<EffectAnimationTime>();
        trans->addUpdateCallback(new UpdateVfxCallback(params));

        SceneUtil::AssignControllerSourcesVisitor assignVisitor(
            std::shared_ptr<SceneUtil::ControllerSource>(params.mAnimTime));
        node->accept(assignVisitor);

        // Notify that this animation has attached magic effects
        mHasMagicEffects = true;

        overrideFirstRootTexture(VFS::Path::toNormalized(texture), mResourceSystem, *node);
    }

    void Animation::removeEffect(std::string_view effectId)
    {
        RemoveCallbackVisitor visitor(effectId);
        mInsert->accept(visitor);
        visitor.remove();
        mHasMagicEffects = visitor.mHasMagicEffects;
    }

    void Animation::removeEffects()
    {
        removeEffect("");
    }

    std::vector<std::string_view> Animation::getLoopingEffects() const
    {
        if (!mHasMagicEffects)
            return {};

        FindVfxCallbacksVisitor visitor;
        mInsert->accept(visitor);

        std::vector<std::string_view> out;

        for (std::vector<UpdateVfxCallback*>::iterator it = visitor.mCallbacks.begin(); it != visitor.mCallbacks.end();
             ++it)
        {
            UpdateVfxCallback* callback = *it;

            if (callback->mParams.mLoop && !callback->mFinished)
                out.push_back(callback->mParams.mEffectId);
        }
        return out;
    }

    void Animation::updateEffects()
    {
        // We do not need to visit scene every frame.
        // We can use a bool flag to check in spellcasting effect found.
        if (!mHasMagicEffects)
            return;

        // TODO: objects without animation still will have
        // transformation nodes with finished callbacks
        RemoveFinishedCallbackVisitor visitor;
        mInsert->accept(visitor);
        visitor.remove();
        mHasMagicEffects = visitor.mHasMagicEffects;
    }

    bool Animation::upperBodyReady() const
    {
        for (AnimStateMap::const_iterator stateiter = mStates.begin(); stateiter != mStates.end(); ++stateiter)
        {
            if (stateiter->second.mPriority.contains(int(MWMechanics::Priority_Hit))
                || stateiter->second.mPriority.contains(int(MWMechanics::Priority_Weapon))
                || stateiter->second.mPriority.contains(int(MWMechanics::Priority_Knockdown))
                || stateiter->second.mPriority.contains(int(MWMechanics::Priority_Death)))
                return false;
        }
        return true;
    }

    const osg::Node* Animation::getNode(std::string_view name) const
    {
        NodeMap::const_iterator found = getNodeMap().find(name);
        if (found == getNodeMap().end())
            return nullptr;
        else
            return found->second;
    }

    void Animation::setAlpha(float actorFade, float alpha)
    {
        if ((alpha == mAlpha && actorFade == mActorFade) || !mObjectRoot)
            return;
        mAlpha = alpha;
        mActorFade = actorFade;

        // TODO: we use it to fade actors away too, but it would be nice to have a dithering shader instead.
        if (mAlpha != 1.f || mActorFade != 1.f)
        {
            if (mTransparencyUpdater == nullptr)
            {
                mTransparencyUpdater = new TransparencyUpdater(actorFade, alpha);
                mObjectRoot->addCullCallback(mTransparencyUpdater);
            }
            else
                mTransparencyUpdater->setAlpha(actorFade, alpha);
        }
        else
        {
            mObjectRoot->removeCullCallback(mTransparencyUpdater);
            mTransparencyUpdater = nullptr;
        }
        if (mExtraLightSource)
            mExtraLightSource->setActorFade(actorFade);
    }

    void Animation::setLightEffect(float effect)
    {
        if (effect == 0)
        {
            if (mGlowLight)
            {
                mInsert->removeChild(mGlowLight);
                mGlowLight = nullptr;
            }
        }
        else
        {
            // 1 pt of Light magnitude corresponds to 1 foot of radius
            float radius = effect * std::ceil(Constants::UnitsPerFoot);
            // Arbitrary multiplier used to make the obvious cut-off less obvious
            float cutoffMult = 3;

            if (!mGlowLight || (radius * cutoffMult) != mGlowLight->getRadius())
            {
                if (mGlowLight)
                {
                    mInsert->removeChild(mGlowLight);
                    mGlowLight = nullptr;
                }

                osg::ref_ptr<SceneUtil::Light> light(new SceneUtil::Light);
                light->setDiffuse(osg::Vec4f(0, 0, 0, 0));
                light->setSpecular(osg::Vec4f(0, 0, 0, 0));
                light->setAmbient(osg::Vec4f(1.5f, 1.5f, 1.5f, 1.f));

                bool isExterior = mPtr.isInCell() && mPtr.getCell()->getCell()->isExterior();
                SceneUtil::configureLight(light, radius, isExterior);

                mGlowLight = new SceneUtil::LightSource;
                mGlowLight->setNodeMask(Mask_Lighting);
                mInsert->addChild(mGlowLight);
                mGlowLight->setLight(light);
            }

            mGlowLight->setRadius(radius * cutoffMult);
        }
    }

    void Animation::addControllers()
    {
        mHeadController = addRotateController("bip01 head");
        mSpineController = addRotateController("bip01 spine1");
        mRootController = addRotateController("bip01");
    }

    osg::ref_ptr<RotateController> Animation::addRotateController(std::string_view bone)
    {
        auto iter = getNodeMap().find(bone);
        if (iter == getNodeMap().end())
            return nullptr;
        osg::MatrixTransform* node = iter->second;

        bool foundKeyframeCtrl = false;
        osg::Callback* cb = node->getUpdateCallback();
        while (cb)
        {
            if (dynamic_cast<NifAnimBlendController*>(cb) || dynamic_cast<BoneAnimBlendController*>(cb)
                || dynamic_cast<SceneUtil::KeyframeController*>(cb))
            {
                foundKeyframeCtrl = true;
                break;
            }
            cb = cb->getNestedCallback();
        }
        // Note: AnimBlendController also does the reset so if one is present - we should add the rotation node
        // Without KeyframeController the orientation will not be reseted each frame, so
        // RotateController shouldn't be used for such nodes.
        if (!foundKeyframeCtrl)
            return nullptr;

        osg::ref_ptr<RotateController> controller(new RotateController(mObjectRoot.get()));
        node->addUpdateCallback(controller);
        mActiveControllers.emplace_back(node, controller);
        return controller;
    }

    void Animation::setHeadPitch(float pitchRadians)
    {
        mHeadPitchRadians = pitchRadians;
    }

    void Animation::setHeadYaw(float yawRadians)
    {
        mHeadYawRadians = yawRadians;
    }

    float Animation::getHeadPitch() const
    {
        return mHeadPitchRadians;
    }

    float Animation::getHeadYaw() const
    {
        return mHeadYawRadians;
    }

    void Animation::removeFromScene()
    {
        removeFromSceneImpl();
    }

    void Animation::removeFromSceneImpl()
    {
        clearDeathSpellEffect();
        if (mGlowLight != nullptr)
            mInsert->removeChild(mGlowLight);

        if (mObjectRoot != nullptr)
            mInsert->removeChild(mObjectRoot);
    }

    void Animation::animationEnded(AnimState& state) const
    {
        MWBase::Environment::get().getLuaManager()->animationEnded(
            mPtr, state.mGroupname, state.getTime(), state.getCompletion(), state.mStartKey, state.mStopKey);
    }

    MWWorld::MovementDirectionFlags Animation::getSupportedMovementDirections(
        std::span<const std::string_view> prefixes) const
    {
        MWWorld::MovementDirectionFlags result = 0;
        for (const std::string_view prefix : prefixes)
        {
            auto it = std::find_if(mSupportedDirections.begin(), mSupportedDirections.end(),
                [prefix](const auto& direction) { return direction.first == prefix; });
            if (it == mSupportedDirections.end())
            {
                mSupportedDirections.emplace_back(prefix, 0);
                it = mSupportedDirections.end() - 1;
                for (const std::string_view animation : mSupportedAnimations)
                {
                    if (!animation.starts_with(prefix))
                        continue;
                    if (animation.ends_with("forward"))
                        it->second |= MWWorld::MovementDirectionFlag_Forward;
                    else if (animation.ends_with("back"))
                        it->second |= MWWorld::MovementDirectionFlag_Back;
                    else if (animation.ends_with("left"))
                        it->second |= MWWorld::MovementDirectionFlag_Left;
                    else if (animation.ends_with("right"))
                        it->second |= MWWorld::MovementDirectionFlag_Right;
                }
            }
            result |= it->second;
        }
        return result;
    }

    // ------------------------------------------------------

    float Animation::AnimationTime::getValue(osg::NodeVisitor*)
    {
        if (mTimePtr)
            return *mTimePtr;
        return 0.f;
    }

    float EffectAnimationTime::getValue(osg::NodeVisitor*)
    {
        return mTime;
    }

    void EffectAnimationTime::addTime(float duration)
    {
        mTime += duration;
    }

    void EffectAnimationTime::resetTime(float time)
    {
        mTime = time;
    }

    float EffectAnimationTime::getTime() const
    {
        return mTime;
    }

    // --------------------------------------------------------------------------------

    ObjectAnimation::ObjectAnimation(const MWWorld::Ptr& ptr, const std::string& model,
        Resource::ResourceSystem* resourceSystem, bool animated, bool allowLight)
        : Animation(ptr, osg::ref_ptr<osg::Group>(ptr.getRefData().getBaseNode()), resourceSystem)
    {
        if (!model.empty())
        {
            setObjectRoot(model, false, false, false);
            if (animated)
                addAnimSource(model, model);

            if (!ptr.getClass().getEnchantment(ptr).empty())
                mGlowUpdater = SceneUtil::addEnchantedGlow(
                    mObjectRoot, mResourceSystem, ptr.getClass().getEnchantmentColor(ptr));
        }
        if (ptr.getType() == ESM::Light::sRecordId && allowLight)
            addExtraLight(getOrCreateObjectRoot(), SceneUtil::LightCommon(*ptr.get<ESM::Light>()->mBase));
        if (ptr.getType() == ESM4::Light::sRecordId && allowLight)
            addExtraLight(getOrCreateObjectRoot(), SceneUtil::LightCommon(*ptr.get<ESM4::Light>()->mBase));

        if (!allowLight && mObjectRoot)
        {
            RemoveParticlesVisitor visitor;
            mObjectRoot->accept(visitor);
            visitor.remove();
        }

        if (Settings::game().mDayNightSwitches && SceneUtil::hasUserDescription(mObjectRoot, Constants::NightDayLabel))
        {
            AddSwitchCallbacksVisitor visitor;
            mObjectRoot->accept(visitor);
        }

        if (Settings::game().mGraphicHerbalism && ptr.getRefData().getCustomData() != nullptr
            && ObjectAnimation::canBeHarvested())
        {
            harvest(ptr);
        }
    }

    void ObjectAnimation::harvest(const MWWorld::Ptr& ptr)
    {
        const MWWorld::ContainerStore& store = ptr.getClass().getContainerStore(ptr);
        if (!store.hasVisibleItems())
        {
            HarvestVisitor visitor;
            mObjectRoot->accept(visitor);
        }
    }

    bool ObjectAnimation::canBeHarvested() const
    {
        if (mPtr.getType() != ESM::Container::sRecordId)
            return false;

        const MWWorld::LiveCellRef<ESM::Container>* ref = mPtr.get<ESM::Container>();
        if (!(ref->mBase->mFlags & ESM::Container::Organic))
            return false;

        return SceneUtil::hasUserDescription(mObjectRoot, Constants::HerbalismLabel);
    }

    // ------------------------------

    PartHolder::PartHolder(osg::ref_ptr<osg::Node> node, VFS::Path::NormalizedView model)
        : mNode(std::move(node))
        , mModel(model)
    {
    }

    PartHolder::~PartHolder()
    {
        if (mNode.get() && !mNode->getNumParents())
            Log(Debug::Verbose) << "Part \"" << mNode->getName() << "\" has no parents";

        if (mNode.get() && mNode->getNumParents())
        {
            if (mNode->getNumParents() > 1)
                Log(Debug::Verbose) << "Part \"" << mNode->getName() << "\" has multiple (" << mNode->getNumParents()
                                    << ") parents";
            mNode->getParent(0)->removeChild(mNode);
        }
    }

    float Animation::AnimState::getCompletion() const
    {
        if (mStopTime > mStartTime)
            return (getTime() - mStartTime) / (mStopTime - mStartTime);
        else
            return mPlaying ? 0.0f : 1.0f;
    }
}
