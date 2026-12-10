#include "pointshadowmap.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <osg/Matrix>
#include <osg/ClipControl>
#include <osg/Depth>
#include <osg/ColorMask>
#include <osg/Viewport>

namespace SceneUtil
{
    PointShadowMap::PointShadowMap(int resolution)
        : mResolution(resolution)
        , mTexture(new osg::TextureCubeMap)
    {
        if (resolution != 1024 && resolution != 2048 && resolution != 4096)
            throw std::invalid_argument("Unsupported point shadow map resolution");

        mTexture->setTextureSize(resolution, resolution);
        mTexture->setInternalFormat(GL_DEPTH_COMPONENT32F);
        mTexture->setSourceFormat(GL_DEPTH_COMPONENT);
        mTexture->setSourceType(GL_FLOAT);
        mTexture->setFilter(osg::Texture::MIN_FILTER, osg::Texture::NEAREST);
        mTexture->setFilter(osg::Texture::MAG_FILTER, osg::Texture::NEAREST);
        mTexture->setWrap(osg::Texture::WRAP_S, osg::Texture::CLAMP_TO_EDGE);
        mTexture->setWrap(osg::Texture::WRAP_T, osg::Texture::CLAMP_TO_EDGE);
        mTexture->setWrap(osg::Texture::WRAP_R, osg::Texture::CLAMP_TO_EDGE);
        mTexture->setShadowComparison(false);

        for (unsigned int face = 0; face < mCameras.size(); ++face)
        {
            auto camera = osg::ref_ptr<osg::Camera>(new osg::Camera);
            camera->setName("Point shadow cube face");
            camera->setReferenceFrame(osg::Transform::ABSOLUTE_RF);
            camera->setRenderOrder(osg::Camera::PRE_RENDER, static_cast<int>(face));
            camera->setRenderTargetImplementation(osg::Camera::FRAME_BUFFER_OBJECT);
            camera->setViewport(0, 0, resolution, resolution);
            camera->setClearMask(GL_DEPTH_BUFFER_BIT);
            camera->setClearDepth(1.0);
            auto* state = camera->getOrCreateStateSet();
            const auto flags = osg::StateAttribute::ON | osg::StateAttribute::OVERRIDE;
            state->setAttributeAndModes(new osg::Depth(osg::Depth::LESS, 0.0, 1.0, true), flags);
            state->setAttribute(new osg::ClipControl(osg::ClipControl::LOWER_LEFT,
                osg::ClipControl::NEGATIVE_ONE_TO_ONE), flags);
            state->setAttribute(new osg::ColorMask(false, false, false, false), flags);
            state->setMode(GL_CULL_FACE, osg::StateAttribute::OFF | osg::StateAttribute::OVERRIDE);
            state->setMode(GL_BLEND, osg::StateAttribute::OFF | osg::StateAttribute::OVERRIDE);
            camera->setDrawBuffer(GL_NONE);
            camera->setReadBuffer(GL_NONE);
            camera->setComputeNearFarMode(osg::CullSettings::DO_NOT_COMPUTE_NEAR_FAR);
            camera->attach(osg::Camera::DEPTH_BUFFER, mTexture.get(), 0, face);
            camera->setNodeMask(0u);
            mCameras[face] = camera;
        }
    }

    bool PointShadowMap::configure(const osg::Vec3f& position, float radius)
    {
        mValid = std::isfinite(radius) && radius > 0.01f
            && std::isfinite(position.x()) && std::isfinite(position.y()) && std::isfinite(position.z());
        if (!mValid)
        {
            setEnabled(false);
            return false;
        }

        mFar = radius;
        mNear = std::clamp(radius * 0.001f, 0.005f, 1.f);
        // OpenGL cube face order: +X, -X, +Y, -Y, +Z, -Z.
        const std::array<osg::Vec3f, 6> directions = {
            osg::Vec3f(1, 0, 0), osg::Vec3f(-1, 0, 0), osg::Vec3f(0, 1, 0),
            osg::Vec3f(0, -1, 0), osg::Vec3f(0, 0, 1), osg::Vec3f(0, 0, -1)
        };
        const std::array<osg::Vec3f, 6> up = {
            osg::Vec3f(0, -1, 0), osg::Vec3f(0, -1, 0), osg::Vec3f(0, 0, 1),
            osg::Vec3f(0, 0, -1), osg::Vec3f(0, -1, 0), osg::Vec3f(0, -1, 0)
        };
        for (unsigned int face = 0; face < mCameras.size(); ++face)
        {
            mCameras[face]->setProjectionMatrixAsPerspective(90.0, 1.0, mNear, mFar);
            mCameras[face]->setViewMatrixAsLookAt(position, position + directions[face], up[face]);
        }
        return true;
    }

    void PointShadowMap::setEnabled(bool enabled)
    {
        for (auto& camera : mCameras)
            camera->setNodeMask(enabled && mValid ? ~0u : 0u);
    }
}
