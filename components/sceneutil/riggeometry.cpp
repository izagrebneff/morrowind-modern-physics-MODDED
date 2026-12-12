#include "riggeometry.hpp"

#include <algorithm>
#include <cmath>
#include <osg/TriangleIndexFunctor>

#include <osg/MatrixTransform>

#include <osgUtil/CullVisitor>

#include <components/debug/debuglog.hpp>
#include <components/misc/strings/algorithm.hpp>

#include "skeleton.hpp"
#include "util.hpp"

namespace SceneUtil
{

    RigGeometry::RigGeometry()
    {
        setNumChildrenRequiringUpdateTraversal(1);
        // update done in accept(NodeVisitor&)
    }

    RigGeometry::RigGeometry(const RigGeometry& copy, const osg::CopyOp& copyop)
        : Drawable(copy, copyop)
        , mData(copy.mData)
    {
        setSourceGeometry(copy.mSourceGeometry);
        setNumChildrenRequiringUpdateTraversal(1);
    }

    void RigGeometry::setSourceGeometry(osg::ref_ptr<osg::Geometry> sourceGeometry)
    {
        if (mSurfaceDecals && mSourceGeometry != sourceGeometry)
            mSurfaceDecals->clear();
        for (auto& pose : mBloodSkinPoses) pose.reset();
        for (unsigned int i = 0; i < 2; ++i)
            mGeometry[i] = nullptr;

        mUndamagedPositions = nullptr;
        mSourceGeometry = sourceGeometry;

        for (unsigned int i = 0; i < 2; ++i)
        {
            const osg::Geometry& from = *sourceGeometry;

            // DO NOT COPY AND PASTE THIS CODE. Cloning osg::Geometry without also cloning its contained Arrays is
            // generally unsafe. In this specific case the operation is safe under the following two assumptions:
            // - When Arrays are removed or replaced in the cloned geometry, the original Arrays in their place must
            // outlive the cloned geometry regardless. (ensured by mSourceGeometry)
            // - Arrays that we add or replace in the cloned geometry must be explicitely forbidden from reusing
            // BufferObjects of the original geometry. (ensured by vbo below)
            mGeometry[i] = new osg::Geometry(from, osg::CopyOp::SHALLOW_COPY);
            mGeometry[i]->getOrCreateUserDataContainer()->addUserObject(mSourceGeometry.get());

            osg::Geometry& to = *mGeometry[i];
            to.setSupportsDisplayList(false);
            to.setUseVertexBufferObjects(true);
            to.setCullingActive(false); // make sure to disable culling since that's handled by this class
            to.setComputeBoundingBoxCallback(new CopyBoundingBoxCallback());
            to.setComputeBoundingSphereCallback(new CopyBoundingSphereCallback());

            // vertices and normals are modified every frame, so we need to deep copy them.
            // assign a dedicated VBO to make sure that modifications don't interfere with source geometry's VBO.
            osg::ref_ptr<osg::VertexBufferObject> vbo(new osg::VertexBufferObject);
            vbo->setUsage(GL_DYNAMIC_DRAW_ARB);

            osg::ref_ptr<osg::Array> vertexArray
                = static_cast<osg::Array*>(from.getVertexArray()->clone(osg::CopyOp::DEEP_COPY_ALL));
            if (vertexArray)
            {
                vertexArray->setVertexBufferObject(vbo);
                to.setVertexArray(vertexArray);
            }

            if (const osg::Array* normals = from.getNormalArray())
            {
                osg::ref_ptr<osg::Array> normalArray
                    = static_cast<osg::Array*>(normals->clone(osg::CopyOp::DEEP_COPY_ALL));
                if (normalArray)
                {
                    normalArray->setVertexBufferObject(vbo);
                    to.setNormalArray(normalArray, osg::Array::BIND_PER_VERTEX);
                }
            }

            if (const osg::Vec4Array* tangents = dynamic_cast<const osg::Vec4Array*>(from.getTexCoordArray(7)))
            {
                mSourceTangents = tangents;
                osg::ref_ptr<osg::Array> tangentArray
                    = static_cast<osg::Array*>(tangents->clone(osg::CopyOp::DEEP_COPY_ALL));
                tangentArray->setVertexBufferObject(vbo);
                to.setTexCoordArray(7, tangentArray, osg::Array::BIND_PER_VERTEX);
            }
            else
                mSourceTangents = nullptr;
        }
    }

    void RigGeometry::setSharedTexCoordArray(unsigned int unit, osg::ref_ptr<osg::Array> array)
    {
        if (!mSourceGeometry || !array || unit == 7)
            return;
        // A shallow copy of the source: the source is a template shared by
        // every instance of the mesh, and must not change under them.
        osg::ref_ptr<osg::Geometry> source = new osg::Geometry(*mSourceGeometry, osg::CopyOp::SHALLOW_COPY);
        source->setTexCoordArray(unit, array, osg::Array::BIND_PER_VERTEX);
        mSourceGeometry = source;
        // New skinned copies sharing the current (already skinned) arrays.
        // The draw thread may still hold last frame's copy; it stays as is.
        for (unsigned int i = 0; i < 2; ++i)
        {
            if (!mGeometry[i])
                continue;
            osg::ref_ptr<osg::Geometry> geometry = new osg::Geometry(*mGeometry[i], osg::CopyOp::SHALLOW_COPY);
            geometry->setTexCoordArray(unit, array, osg::Array::BIND_PER_VERTEX);
            // The copy does not keep what setSourceGeometry set on the skinned
            // copies: updateBounds writes through these callbacks (a null one
            // crashed in duels, riggeometry.cpp updateBounds, 10-08).
            geometry->setSupportsDisplayList(false);
            geometry->setUseVertexBufferObjects(true);
            geometry->setCullingActive(false);
            auto* box = new CopyBoundingBoxCallback();
            box->boundingBox = _boundingBox;
            geometry->setComputeBoundingBoxCallback(box);
            auto* sphere = new CopyBoundingSphereCallback();
            sphere->boundingSphere = _boundingSphere;
            geometry->setComputeBoundingSphereCallback(sphere);
            geometry->dirtyBound();
            mGeometry[i] = geometry;
        }
    }

    const osg::Vec3Array* RigGeometry::getUndamagedPositions() const
    {
        return mUndamagedPositions ? mUndamagedPositions.get()
            : (mSourceGeometry ? dynamic_cast<const osg::Vec3Array*>(mSourceGeometry->getVertexArray()) : nullptr);
    }

    bool RigGeometry::applyInwardDent(const osg::Vec3Array& worldPositions, const osg::Vec3f& contact,
        float radius, float depth)
    {
        if (!mSourceGeometry || !(radius > 0.f) || !(depth > 0.f))
            return false;
        const auto* vertices = dynamic_cast<const osg::Vec3Array*>(mSourceGeometry->getVertexArray());
        const auto* normals = dynamic_cast<const osg::Vec3Array*>(mSourceGeometry->getNormalArray());
        const auto* original = getUndamagedPositions();
        if (!vertices || !normals || !original || vertices->size() != worldPositions.size()
            || normals->size() != vertices->size() || original->size() != vertices->size())
            return false;
        osg::ref_ptr<osg::Vec3Array> changed = new osg::Vec3Array(*vertices);
        std::vector<bool> affected(vertices->size(), false);
        bool any = false;
        for (std::size_t i = 0; i < changed->size(); ++i)
        {
            const float d2 = (worldPositions[i] - contact).length2();
            if (!std::isfinite(d2) || d2 >= radius * radius)
                continue;
            auto normal = (*normals)[i];
            if (!(normal.normalize() > 1e-4f))
                continue;
            const float weight = 1.f - d2 / (radius * radius);
            auto offset = (*vertices)[i] - (*original)[i] - normal * (depth * weight * weight);
            const float length = offset.length();
            if (!std::isfinite(length))
                continue;
            if (length > 5.f)
                offset *= 5.f / length;
            (*changed)[i] = (*original)[i] + offset;
            affected[i] = true;
            any = true;
        }
        if (!any)
            return false;
        if (!mUndamagedPositions)
            mUndamagedPositions = original;
        changed->setVertexBufferObject(new osg::VertexBufferObject);
        changed->dirty();
        // The draw buffers remain valid; only the immutable skinning input is replaced.
        osg::ref_ptr<osg::Geometry> source = new osg::Geometry(*mSourceGeometry, osg::CopyOp::SHALLOW_COPY);
        source->setVertexArray(changed);
        struct FaceChanges
        {
            const osg::Vec3Array* before = nullptr;
            const osg::Vec3Array* after = nullptr;
            const std::vector<bool>* affected = nullptr;
            std::vector<osg::Vec3f> delta;
            std::vector<unsigned> counts;
            void operator()(unsigned i, unsigned j, unsigned k)
            {
                if (i >= before->size() || j >= before->size() || k >= before->size()
                    || (!(*affected)[i] && !(*affected)[j] && !(*affected)[k])) return;
                auto n0 = ((*before)[j] - (*before)[i]) ^ ((*before)[k] - (*before)[i]);
                auto n1 = ((*after)[j] - (*after)[i]) ^ ((*after)[k] - (*after)[i]);
                if (!(n0.normalize() > 1e-6f) || !(n1.normalize() > 1e-6f)) return;
                for (auto index : {i, j, k})
                {
                    delta[index] += n1 - n0;
                    ++counts[index];
                }
            }
        };
        osg::TriangleIndexFunctor<FaceChanges> faces;
        faces.before = vertices;
        faces.after = changed.get();
        faces.affected = &affected;
        faces.delta.resize(vertices->size());
        faces.counts.resize(vertices->size(), 0);
        mSourceGeometry->accept(faces);
        osg::ref_ptr<osg::Vec3Array> adjusted = new osg::Vec3Array(*normals);
        for (std::size_t i = 0; i < faces.counts.size(); ++i)
            if (faces.counts[i])
            {
                auto n = (*normals)[i] + faces.delta[i] / static_cast<float>(faces.counts[i]);
                if (n.normalize() > 1e-4f) (*adjusted)[i] = n;
            }
        adjusted->setVertexBufferObject(new osg::VertexBufferObject);
        adjusted->dirty();
        source->setNormalArray(adjusted, osg::Array::BIND_PER_VERTEX);
        mSourceGeometry = source;
        for (auto& pose : mBloodSkinPoses)
            pose.reset();
        mLastFrameNumber = 0;
        return true;
    }

    osg::ref_ptr<osg::Geometry> RigGeometry::getSourceGeometry() const
    {
        return mSourceGeometry;
    }

    SurfaceDecals* RigGeometry::getOrCreateSurfaceDecals()
    {
        if (!mSurfaceDecals)
            mSurfaceDecals = new SurfaceDecals;
        return mSurfaceDecals.get();
    }

    osg::ref_ptr<osg::Geometry> RigGeometry::snapshotWorldGeometry(const osg::NodePath& path,
        const std::function<std::optional<osg::Matrixf>(std::string_view)>& boneWorld, bool positionsOnly,
        bool dynamicArraysOnly, const std::optional<osg::Vec3d>& referenceOrigin)
    {
        if (!mData || !mSourceGeometry || path.size() < 2) return {};
        auto skel = std::find_if(path.begin(), path.end(), [](osg::Node* n) {
            return dynamic_cast<Skeleton*>(n) != nullptr;
        });
        if (skel == path.end() || skel + 1 == path.end()) return {};
        // The same compensation as cull(), calculated locally so preparation cannot mutate rendering state.
        auto skinRoot = path.end();
        if (!mData->mRootBone.empty())
            skinRoot = std::find_if(skel + 1, path.end(), [&](osg::Node* n) {
                return Misc::StringUtils::ciEqual(n->getName(), mData->mRootBone);
            });
        if (skinRoot == path.end())
        {
            skinRoot = path.end() - 2;
            if ((*skinRoot)->getName() != getName()) ++skinRoot;
        }
        else ++skinRoot;
        osg::Matrix compensation;
        for (auto it = skel + 1; it != skinRoot; ++it)
            if (const auto* transform = (*it)->asTransform())
                transform->computeWorldToLocalMatrix(compensation, nullptr);
        osg::Matrixf skeletonInverse, drawableWorld;
        if (referenceOrigin)
        {
            auto skeletonWorld = osg::computeLocalToWorld(osg::NodePath(path.begin(), skel + 1));
            auto localDrawableWorld = osg::computeLocalToWorld(path);
            skeletonWorld.setTrans(skeletonWorld.getTrans() - *referenceOrigin);
            localDrawableWorld.setTrans(localDrawableWorld.getTrans() - *referenceOrigin);
            skeletonInverse = osg::Matrixf::inverse(skeletonWorld);
            drawableWorld = localDrawableWorld;
        }
        else
        {
            // Head and bisection snapshots evaluate the full skeleton path.
            skeletonInverse = osg::Matrixf::inverse(
                osg::computeLocalToWorld(osg::NodePath(path.begin(), skel + 1)));
            drawableWorld = osg::computeLocalToWorld(path);
        }
        const osg::Matrixf suffix = osg::Matrixf(compensation) * mData->mTransform * drawableWorld;
        std::vector<osg::Matrixf> matrices;
        for (const auto& info : mData->mBones)
        {
            auto world = boneWorld(info.mName);
            if (!world) return {};
            matrices.push_back(info.mInvBindMatrix * *world * skeletonInverse);
        }
        osg::ref_ptr<osg::Geometry> out;
        if (positionsOnly || dynamicArraysOnly)
        {
            const auto* source = dynamic_cast<const osg::Vec3Array*>(mSourceGeometry->getVertexArray());
            if (!source) return {};
            out = new osg::Geometry;
            out->setVertexArray(new osg::Vec3Array(*source));
            if (dynamicArraysOnly && !positionsOnly)
            {
                // Actor-owned transient skinning output. Do not clone materials,
                // textures, topology, or cached model state on every frame.
                if (const auto* normals = dynamic_cast<const osg::Vec3Array*>(mSourceGeometry->getNormalArray()))
                    out->setNormalArray(new osg::Vec3Array(*normals), static_cast<osg::Array::Binding>(normals->getBinding()));
                if (const auto* tangents = dynamic_cast<const osg::Vec4Array*>(mSourceGeometry->getTexCoordArray(7)))
                    out->setTexCoordArray(7, new osg::Vec4Array(*tangents));
            }
        }
        else
            out = new osg::Geometry(*mSourceGeometry, osg::CopyOp::DEEP_COPY_ALL);
        auto* positions = dynamic_cast<osg::Vec3Array*>(out->getVertexArray());
        auto* normals = dynamic_cast<osg::Vec3Array*>(out->getNormalArray());
        if (!positions) return {};
        const auto* sourcePositions=static_cast<const osg::Vec3Array*>(mSourceGeometry->getVertexArray());
        const auto* sourceNormals=dynamic_cast<const osg::Vec3Array*>(mSourceGeometry->getNormalArray());
        const auto* sourceTangents=dynamic_cast<const osg::Vec4Array*>(mSourceGeometry->getTexCoordArray(7));
        auto* tangents=dynamic_cast<osg::Vec4Array*>(out->getTexCoordArray(7));
        // Match cull's unchanged bind-space fallback for vertices with no influences.
        for(auto& p:*positions) p=p*drawableWorld;
        if(normals)for(auto& n:*normals)n=osg::Matrixf::transform3x3(n,drawableWorld);
        if(tangents)for(auto& t:*tangents)t=osg::Vec4f(osg::Matrixf::transform3x3(osg::Vec3f(t.x(),t.y(),t.z()),drawableWorld),t.w());
        for (const auto& [influences, vertices] : mData->mInfluences)
        {
            osg::Matrixf matrix(0,0,0,0, 0,0,0,0, 0,0,0,0, 0,0,0,1);
            for (const auto& [index, weight] : influences)
                for (int i=0; i<16; ++i)
                    if (i%4 != 3) matrix.ptr()[i] += matrices[index].ptr()[i] * weight;
            matrix *= suffix;
            for (auto vertex : vertices)
            {
                (*positions)[vertex] = (*sourcePositions)[vertex] * matrix;
                if (normals && normals->size() == positions->size())
                    (*normals)[vertex] = osg::Matrixf::transform3x3((*sourceNormals)[vertex], matrix);
                if(tangents && tangents->size()==positions->size())
                {
                    const auto& t=(*sourceTangents)[vertex];
                    (*tangents)[vertex]=osg::Vec4f(osg::Matrixf::transform3x3(osg::Vec3f(t.x(),t.y(),t.z()),matrix),t.w());
                }
            }
        }
        return out;
    }

    bool RigGeometry::initFromParentSkeleton(osg::NodeVisitor* nv)
    {
        const osg::NodePath& path = nv->getNodePath();
        for (osg::NodePath::const_reverse_iterator it = path.rbegin() + 1; it != path.rend(); ++it)
        {
            osg::Node* node = *it;
            if (node->asTransform())
                continue;
            if (Skeleton* skel = dynamic_cast<Skeleton*>(node))
            {
                mSkeleton = skel;
                break;
            }
        }

        if (!mSkeleton)
        {
            Log(Debug::Error) << "Error: A RigGeometry did not find its parent skeleton";
            return false;
        }

        if (!mData)
        {
            Log(Debug::Error) << "Error: No influence data set on RigGeometry";
            return false;
        }

        mNodes.clear();
        for (const BoneInfo& info : mData->mBones)
        {
            mNodes.push_back(mSkeleton->getBone(info.mName));
            if (!mNodes.back())
                Log(Debug::Error) << "Error: RigGeometry did not find bone " << info.mName;
        }

        return true;
    }

    void RigGeometry::cull(osg::NodeVisitor* nv)
    {
        if (!mSkeleton)
        {
            Log(Debug::Error)
                << "Error: RigGeometry rendering with no skeleton, should have been initialized by UpdateVisitor";
            // try to recover anyway, though rendering is likely to be incorrect.
            if (!initFromParentSkeleton(nv))
                return;
        }

        unsigned int traversalNumber = nv->getTraversalNumber();
        if (mLastFrameNumber == traversalNumber || (mLastFrameNumber != 0 && !mSkeleton->getActive()))
        {
            osg::Geometry& geom = *getGeometry(mLastFrameNumber);
            nv->pushOntoNodePath(&geom);
            nv->apply(geom);
            nv->popFromNodePath();
            if (mSurfaceDecals)
                mSurfaceDecals->cull(geom, *static_cast<osgUtil::CullVisitor*>(nv));
            return;
        }
        mLastFrameNumber = traversalNumber;
        osg::Geometry& geom = *getGeometry(mLastFrameNumber);

        mSkeleton->updateBoneMatrices(traversalNumber);

        // skinning
        const osg::Vec3Array* positionSrc = static_cast<osg::Vec3Array*>(mSourceGeometry->getVertexArray());
        const osg::Vec3Array* normalSrc = static_cast<osg::Vec3Array*>(mSourceGeometry->getNormalArray());
        const osg::Vec4Array* tangentSrc = mSourceTangents;

        osg::Vec3Array* positionDst = static_cast<osg::Vec3Array*>(geom.getVertexArray());
        osg::Vec3Array* normalDst = static_cast<osg::Vec3Array*>(geom.getNormalArray());
        osg::Vec4Array* tangentDst = static_cast<osg::Vec4Array*>(geom.getTexCoordArray(7));

        std::vector<osg::Matrixf> boneMatrices(mNodes.size());
        std::vector<Bone*>::const_iterator bone = mNodes.begin();
        std::vector<BoneInfo>::const_iterator boneInfo = mData->mBones.begin();
        for (osg::Matrixf& boneMat : boneMatrices)
        {
            if (*bone != nullptr)
                boneMat = boneInfo->mInvBindMatrix * (*bone)->mMatrixInSkeletonSpace;
            ++bone;
            ++boneInfo;
        }

        osg::Matrixf transform;
        if (mSkinToSkelMatrix)
            transform = (*mSkinToSkelMatrix) * mData->mTransform;
        else
            transform = mData->mTransform;

        auto& previousBloodPose = mBloodSkinPoses[traversalNumber % 2];
        if (mSurfaceDecals && mSurfaceDecals->patchCount())
        {
            const unsigned int sourceVersion = positionSrc->getModifiedCount();
            const unsigned int normalVersion = normalSrc ? normalSrc->getModifiedCount() : 0;
            const unsigned int tangentVersion = tangentSrc ? tangentSrc->getModifiedCount() : 0;
            if (previousBloodPose && previousBloodPose->bones == boneMatrices
                && previousBloodPose->transform == transform && previousBloodPose->sourceVersion == sourceVersion
                && previousBloodPose->normalVersion == normalVersion && previousBloodPose->tangentVersion == tangentVersion)
            {
                nv->pushOntoNodePath(&geom);
                nv->apply(geom);
                nv->popFromNodePath();
                mSurfaceDecals->cull(geom, *static_cast<osgUtil::CullVisitor*>(nv));
                return;
            }
            previousBloodPose = BloodSkinPose{boneMatrices, transform, sourceVersion, normalVersion, tangentVersion};
        }
        else
            previousBloodPose.reset();

        for (const auto& [influences, vertices] : mData->mInfluences)
        {
            osg::Matrixf resultMat(0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1);

            for (const auto& [index, weight] : influences)
            {
                if (mNodes[index] == nullptr)
                    continue;
                const float* boneMatPtr = boneMatrices[index].ptr();
                float* resultMatPtr = resultMat.ptr();
                for (int i = 0; i < 16; ++i, ++resultMatPtr, ++boneMatPtr)
                    if (i % 4 != 3)
                        *resultMatPtr += *boneMatPtr * weight;
            }

            resultMat *= transform;

            for (unsigned short vertex : vertices)
            {
                (*positionDst)[vertex] = resultMat.preMult((*positionSrc)[vertex]);
                if (normalDst)
                    (*normalDst)[vertex] = osg::Matrixf::transform3x3((*normalSrc)[vertex], resultMat);

                if (tangentDst)
                {
                    const osg::Vec4f& srcTangent = (*tangentSrc)[vertex];
                    osg::Vec3f transformedTangent = osg::Matrixf::transform3x3(
                        osg::Vec3f(srcTangent.x(), srcTangent.y(), srcTangent.z()), resultMat);
                    (*tangentDst)[vertex] = osg::Vec4f(transformedTangent, srcTangent.w());
                }
            }
        }

        positionDst->dirty();
        if (normalDst)
            normalDst->dirty();
        if (tangentDst)
            tangentDst->dirty();

        geom.osg::Drawable::dirtyGLObjects();

        nv->pushOntoNodePath(&geom);
        nv->apply(geom);
        nv->popFromNodePath();
        if (mSurfaceDecals)
            mSurfaceDecals->cull(geom, *static_cast<osgUtil::CullVisitor*>(nv));
    }

    void RigGeometry::updateBounds(osg::NodeVisitor* nv)
    {
        if (!mSkeleton)
        {
            if (!initFromParentSkeleton(nv))
                return;
        }

        if (!mSkeleton->getActive() && !mBoundsFirstFrame)
            return;
        mBoundsFirstFrame = false;

        mSkeleton->updateBoneMatrices(nv->getTraversalNumber());

        updateSkinToSkelMatrix(nv->getNodePath());

        osg::BoundingBox box;
        osg::Matrixf transform;
        if (mSkinToSkelMatrix)
            transform = (*mSkinToSkelMatrix) * mData->mTransform;
        else
            transform = mData->mTransform;

        size_t index = 0;
        for (const BoneInfo& info : mData->mBones)
        {
            const Bone* bone = mNodes[index++];
            if (bone == nullptr)
                continue;

            osg::BoundingSpheref bs = info.mBoundSphere;
            transformBoundingSphere(bone->mMatrixInSkeletonSpace * transform, bs);
            box.expandBy(bs);
        }

        if (box != _boundingBox)
        {
            _boundingBox = box;
            _boundingSphere = osg::BoundingSphere(_boundingBox);
            _boundingSphereComputed = true;
            for (unsigned int i = 0; i < getNumParents(); ++i)
                getParent(i)->dirtyBound();

            for (unsigned int i = 0; i < 2; ++i)
            {
                osg::Geometry& geom = *mGeometry[i];
                static_cast<CopyBoundingBoxCallback*>(geom.getComputeBoundingBoxCallback())->boundingBox = _boundingBox;
                static_cast<CopyBoundingSphereCallback*>(geom.getComputeBoundingSphereCallback())->boundingSphere
                    = _boundingSphere;
                geom.dirtyBound();
            }
        }
    }

    void RigGeometry::updateSkinToSkelMatrix(const osg::NodePath& nodePath)
    {
        if (mSkinToSkelMatrix)
            mSkinToSkelMatrix->makeIdentity();
        auto skeletonRoot = std::find(nodePath.begin(), nodePath.end(), mSkeleton);
        if (skeletonRoot == nodePath.end())
            return;
        skeletonRoot++;
        auto skinRoot = nodePath.end();
        if (!mData->mRootBone.empty())
            skinRoot = std::find_if(skeletonRoot, nodePath.end(),
                [&](const osg::Node* node) { return Misc::StringUtils::ciEqual(node->getName(), mData->mRootBone); });
        if (skinRoot == nodePath.end())
        {
            // Failed to find skin root, cancel out everything up till the trishape.
            // Our parent node is the trishape's transform
            skinRoot = nodePath.end() - 2;
            if ((*skinRoot)->getName() != getName()) // but maybe it can get optimized out
                skinRoot++;
        }
        else
            skinRoot++;
        for (auto it = skeletonRoot; it != skinRoot; ++it)
        {
            const osg::Node* node = *it;
            if (const osg::Transform* trans = node->asTransform())
            {
                const osg::MatrixTransform* matrixTrans = trans->asMatrixTransform();
                if (matrixTrans && matrixTrans->getMatrix().isIdentity())
                    continue;
                if (!mSkinToSkelMatrix)
                    mSkinToSkelMatrix = new osg::RefMatrix;
                trans->computeWorldToLocalMatrix(*mSkinToSkelMatrix, nullptr);
            }
        }
    }

    void RigGeometry::setBoneInfo(std::vector<BoneInfo>&& bones)
    {
        if (!mData)
            mData = new InfluenceData;

        mData->mBones = std::move(bones);
    }

    const std::vector<RigGeometry::BoneInfo>& RigGeometry::getBoneInfo() const
    {
        static const std::vector<BoneInfo> none;
        return mData != nullptr ? mData->mBones : none;
    }

    void RigGeometry::setInfluences(const std::vector<BoneWeights>& influences)
    {
        if (!mData)
            mData = new InfluenceData;

        std::map<BoneWeights, VertexList> influencesToVertices;
        for (size_t i = 0; i < influences.size(); i++)
            influencesToVertices[influences[i]].emplace_back(static_cast<VertexList::value_type>(i));
        influencesToVertices.erase(BoneWeights());

        mData->mInfluences.reserve(influencesToVertices.size());
        mData->mInfluences.assign(influencesToVertices.begin(), influencesToVertices.end());
    }

    void RigGeometry::setTransform(osg::Matrixf&& transform)
    {
        if (!mData)
            mData = new InfluenceData;
        mData->mTransform = transform;
    }

    void RigGeometry::setRootBone(std::string_view name)
    {
        if (!mData)
            mData = new InfluenceData;
        mData->mRootBone = name;
    }

    void RigGeometry::accept(osg::NodeVisitor& nv)
    {
        if (!nv.validNodeMask(*this))
            return;

        nv.pushOntoNodePath(this);

        if (nv.getVisitorType() == osg::NodeVisitor::CULL_VISITOR)
        {
            // The cull visitor won't be applied to the node itself,
            // but we want to use its state to render the child geometry.
            osg::StateSet* stateset = getStateSet();
            osgUtil::CullVisitor* cv = static_cast<osgUtil::CullVisitor*>(&nv);
            if (stateset)
                cv->pushStateSet(stateset);

            cull(&nv);
            if (stateset)
                cv->popStateSet();
        }
        else if (nv.getVisitorType() == osg::NodeVisitor::UPDATE_VISITOR)
            updateBounds(&nv);
        else
            nv.apply(*this);

        nv.popFromNodePath();
    }

    void RigGeometry::accept(osg::PrimitiveFunctor& func) const
    {
        getGeometry(mLastFrameNumber)->accept(func);
    }

    osg::Geometry* RigGeometry::getGeometry(unsigned int frame) const
    {
        return mGeometry[frame % 2].get();
    }

}
