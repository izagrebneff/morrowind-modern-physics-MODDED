#ifndef OPENMW_COMPONENTS_SETTINGS_CATEGORIES_MODERNPHYSICS_H
#define OPENMW_COMPONENTS_SETTINGS_CATEGORIES_MODERNPHYSICS_H

#include <components/settings/settingvalue.hpp>

namespace Settings
{
    /// Switches for the "Morrowind - Modern Physics" fork's features.
    struct ModernPhysicsCategory : WithIndex
    {
        using WithIndex::WithIndex;

        SettingValue<bool> mRagdollEnabled{ mIndex, "Modern Physics", "ragdoll enabled" };
        SettingValue<int> mDeathKnockback{ mIndex, "Modern Physics", "death knockback" };
        SettingValue<int> mMagicKnockback{ mIndex, "Modern Physics", "magic knockback" };
        SettingValue<int> mCorpseKnockback{ mIndex, "Modern Physics", "corpse knockback" };
        SettingValue<bool> mRagdollAutoFreeze{ mIndex, "Modern Physics", "ragdoll auto freeze" };
        SettingValue<int> mRagdollFreezeTime{ mIndex, "Modern Physics", "ragdoll freeze time" };
        SettingValue<int> mDismemberWeaponWeight{ mIndex, "Modern Physics", "dismember weapon weight" };
        SettingValue<int> mDismemberSeparation{ mIndex, "Modern Physics", "dismember separation" };

        SettingValue<bool> mBloodDecals{ mIndex, "Modern Physics", "blood decals" };
        SettingValue<bool> mBloodNpcs{ mIndex, "Modern Physics", "blood npcs" };
        SettingValue<bool> mBloodCreatures{ mIndex, "Modern Physics", "blood creatures" };
        SettingValue<bool> mBloodRanged{ mIndex, "Modern Physics", "blood ranged" };
        SettingValue<bool> mBloodUnarmed{ mIndex, "Modern Physics", "blood unarmed" };
        SettingValue<int> mBloodChanceHealthy{ mIndex, "Modern Physics", "blood chance healthy" };
        SettingValue<int> mBloodChanceDying{ mIndex, "Modern Physics", "blood chance dying" };
        SettingValue<int> mBloodSize{ mIndex, "Modern Physics", "blood size" };
        SettingValue<int> mBloodLimit{ mIndex, "Modern Physics", "blood limit" };
        SettingValue<int> mBloodBrightness{ mIndex, "Modern Physics", "blood brightness" };
        SettingValue<int> mBloodTextureQuality{ mIndex, "Modern Physics", "blood texture quality" };
        SettingValue<bool> mDismemberment{ mIndex, "Modern Physics", "dismemberment" };
        SettingValue<int> mDismemberHead{ mIndex, "Modern Physics", "dismember head" };
        SettingValue<int> mDismemberArms{ mIndex, "Modern Physics", "dismember arms" };
        SettingValue<int> mDismemberLegs{ mIndex, "Modern Physics", "dismember legs" };
        SettingValue<int> mDismemberTorso{ mIndex, "Modern Physics", "dismember torso" };

        SettingValue<bool> mRecoverableStuckProjectiles{ mIndex, "Modern Physics",
            "recoverable stuck projectiles" };
        // Impact sounds (sounds and their tuning: resources/vfs/modernphysics/impactsounds.yaml).
        SettingValue<bool> mImpactSounds{ mIndex, "Modern Physics", "impact sounds" };
        SettingValue<bool> mProjectileImpactSounds{ mIndex, "Modern Physics", "projectile impact sounds" };
        SettingValue<bool> mObjectImpactSounds{ mIndex, "Modern Physics", "object impact sounds" };
        SettingValue<bool> mMeleeWorldImpactSounds{ mIndex, "Modern Physics", "melee world impact sounds" };
        SettingValue<bool> mExtendedWaterSplashes{ mIndex, "Modern Physics", "extended water splashes" };
        SettingValue<bool> mImpactSoundDebug{ mIndex, "Modern Physics", "impact sound debug" };
    };
}

#endif
