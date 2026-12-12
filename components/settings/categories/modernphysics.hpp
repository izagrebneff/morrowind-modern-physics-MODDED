#ifndef OPENMW_COMPONENTS_SETTINGS_CATEGORIES_MODERNPHYSICS_H
#define OPENMW_COMPONENTS_SETTINGS_CATEGORIES_MODERNPHYSICS_H

#include <components/settings/settingvalue.hpp>

namespace Settings
{
    /// Switches for the "Morrowind - Modern Physics" fork's features.
    struct ModernPhysicsCategory : WithIndex
    {
        using WithIndex::WithIndex;

        SettingValue<bool> mDirectionalCombat{ mIndex, "Modern Physics", "directional combat" };
        SettingValue<bool> mDirectionalLock{ mIndex, "Modern Physics", "directional lock camera" };
        SettingValue<bool> mDirectionalInvert{ mIndex, "Modern Physics", "directional invert y" };
        SettingValue<bool> mDirectionalInvertHorizontal{ mIndex, "Modern Physics", "directional invert x" };
        SettingValue<bool> mDirectionalNotify{ mIndex, "Modern Physics", "directional notifications" };
        SettingValue<int> mDirectionalThreshold{ mIndex, "Modern Physics", "directional threshold" };
        SettingValue<int> mDirectionalTimeout{ mIndex, "Modern Physics", "directional timeout" };

        SettingValue<bool> mDynamicDamage{ mIndex, "Modern Physics", "dynamic damage" };
        SettingValue<bool> mArmorDents{ mIndex, "Modern Physics", "armor dents" };
        SettingValue<int> mArmorDentIntensity{ mIndex, "Modern Physics", "armor dent intensity" };
        SettingValue<bool> mBodyDents{ mIndex, "Modern Physics", "body dents" };
        SettingValue<bool> mCreatureDents{ mIndex, "Modern Physics", "creature dents" };
        SettingValue<int> mBodyDentIntensity{ mIndex, "Modern Physics", "body dent intensity" };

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
        SettingValue<bool> mWeaponBlood{ mIndex, "Modern Physics", "weapon blood" };
        SettingValue<int> mWeaponBloodChance{ mIndex, "Modern Physics", "weapon blood chance" };
        SettingValue<int> mWeaponBloodIntensity{ mIndex, "Modern Physics", "weapon blood intensity" };
        SettingValue<int> mWeaponBloodLimit{ mIndex, "Modern Physics", "weapon blood limit" };
        SettingValue<int> mWeaponBloodBrightnessRed{ mIndex, "Modern Physics", "weapon blood brightness red" };
        SettingValue<int> mWeaponBloodBrightnessGreen{ mIndex, "Modern Physics", "weapon blood brightness green" };
        SettingValue<int> mWeaponBloodBrightnessBlue{ mIndex, "Modern Physics", "weapon blood brightness blue" };
        SettingValue<int> mWeaponBloodBrightnessGold{ mIndex, "Modern Physics", "weapon blood brightness gold" };
        SettingValue<int> mWeaponBloodBrightnessOrange{ mIndex, "Modern Physics", "weapon blood brightness orange" };
        SettingValue<int> mWeaponBloodBrightnessDark{ mIndex, "Modern Physics", "weapon blood brightness dark" };
        SettingValue<int> mBloodBrightnessRed{ mIndex, "Modern Physics", "blood brightness red" };
        SettingValue<int> mBloodSaturationRed{ mIndex, "Modern Physics", "blood saturation red" };
        SettingValue<int> mBloodSaturationGreen{ mIndex, "Modern Physics", "blood saturation green" };
        SettingValue<int> mBloodSaturationBlue{ mIndex, "Modern Physics", "blood saturation blue" };
        SettingValue<int> mBloodSaturationGold{ mIndex, "Modern Physics", "blood saturation gold" };
        SettingValue<int> mBloodSaturationOrange{ mIndex, "Modern Physics", "blood saturation orange" };
        SettingValue<int> mBloodSaturationDark{ mIndex, "Modern Physics", "blood saturation dark" };
        SettingValue<int> mWeaponBloodSaturationRed{ mIndex, "Modern Physics", "weapon blood saturation red" };
        SettingValue<int> mWeaponBloodSaturationGreen{ mIndex, "Modern Physics", "weapon blood saturation green" };
        SettingValue<int> mWeaponBloodSaturationBlue{ mIndex, "Modern Physics", "weapon blood saturation blue" };
        SettingValue<int> mWeaponBloodSaturationGold{ mIndex, "Modern Physics", "weapon blood saturation gold" };
        SettingValue<int> mWeaponBloodSaturationOrange{ mIndex, "Modern Physics", "weapon blood saturation orange" };
        SettingValue<int> mWeaponBloodSaturationDark{ mIndex, "Modern Physics", "weapon blood saturation dark" };
        SettingValue<int> mBloodBrightnessGreen{ mIndex, "Modern Physics", "blood brightness green" };
        SettingValue<int> mBloodBrightnessBlue{ mIndex, "Modern Physics", "blood brightness blue" };
        SettingValue<int> mBloodBrightnessGold{ mIndex, "Modern Physics", "blood brightness gold" };
        SettingValue<int> mBloodBrightnessOrange{ mIndex, "Modern Physics", "blood brightness orange" };
        SettingValue<int> mBloodBrightnessDark{ mIndex, "Modern Physics", "blood brightness dark" };
        SettingValue<int> mBloodTextureQuality{ mIndex, "Modern Physics", "blood texture quality" };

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
