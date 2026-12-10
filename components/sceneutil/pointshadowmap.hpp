#ifndef OPENMW_COMPONENTS_SCENEUTIL_POINTSHADOWMAP_H
#define OPENMW_COMPONENTS_SCENEUTIL_POINTSHADOWMAP_H

#include <array>
#include <osg/Camera>
#include <osg/TextureCubeMap>
#include <osg/Vec3f>

namespace SceneUtil
{
    // One depth cubemap and six independent pre-render cameras for a local light.
    // The owner must schedule these cameras outside the scene being rendered,
    // supply a depth-only caster state and synchronize changes with draw traversal.
    class PointShadowMap
    {
    public:
        explicit PointShadowMap(int resolution);
        bool configure(const osg::Vec3f& position, float radius);
        void setEnabled(bool enabled);
        osg::TextureCubeMap* getTexture() const { return mTexture.get(); }
        osg::Camera* getCamera(unsigned int face) const { return mCameras.at(face).get(); }
        int getResolution() const { return mResolution; }
        float getNearPlane() const { return mNear; }
        float getFarPlane() const { return mFar; }

    private:
        int mResolution;
        float mNear = 0.f;
        float mFar = 0.f;
        bool mValid = false;
        osg::ref_ptr<osg::TextureCubeMap> mTexture;
        std::array<osg::ref_ptr<osg::Camera>, 6> mCameras;
    };
}

#endif
