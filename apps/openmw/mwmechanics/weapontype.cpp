#include "weapontype.hpp"

#include "creaturestats.hpp"
#include "drawstate.hpp"

#include "../mwbase/environment.hpp"
#include "../mwworld/class.hpp"
#include "../mwworld/esmstore.hpp"
#include "../mwworld/inventorystore.hpp"

#include <components/esm3/loadweap.hpp>

#include <set>

namespace MWMechanics
{
    MWWorld::ContainerStoreIterator getActiveWeapon(const MWWorld::Ptr& actor, ESM::RefId* weaponTypeId)
    {
        MWWorld::InventoryStore& inv = actor.getClass().getInventoryStore(actor);
        CreatureStats& stats = actor.getClass().getCreatureStats(actor);
        if (stats.getDrawState() == MWMechanics::DrawState::Spell)
        {
            *weaponTypeId = ESM::WeaponType::Spell;
            return inv.end();
        }

        if (stats.getDrawState() == MWMechanics::DrawState::Weapon)
        {
            MWWorld::ContainerStoreIterator weapon = inv.getSlot(MWWorld::InventoryStore::Slot_CarriedRight);
            if (weapon == inv.end())
                *weaponTypeId = ESM::WeaponType::HandToHand;
            else
            {
                auto type = weapon->getType();
                if (type == ESM::Weapon::sRecordId)
                {
                    const MWWorld::LiveCellRef<ESM::Weapon>* ref = weapon->get<ESM::Weapon>();
                    *weaponTypeId = ref->mBase->mData.mType;
                }
                else if (type == ESM::Lockpick::sRecordId || type == ESM::Probe::sRecordId)
                    *weaponTypeId = ESM::WeaponType::PickProbe;
            }

            return weapon;
        }

        return inv.getSlot(MWWorld::InventoryStore::Slot_CarriedRight);
    }

    const ESM::WeaponType* getWeaponType(ESM::RefId weaponTypeId)
    {
        const auto& weaponTypes = MWBase::Environment::get().getESMStore()->get<ESM::WeaponType>();
        if (const ESM::WeaponType* result = weaponTypes.search(weaponTypeId))
            return result;
        return weaponTypes.find(ESM::WeaponType::ShortBladeOneHand);
    }

    VisualImpactKind classifyVisualImpact(const ESM::RefId& weapon, VisualImpactSource source)
    {
        if (source == VisualImpactSource::Ranged)
            return VisualImpactKind::Projectile;
        if (source != VisualImpactSource::Melee)
            return VisualImpactKind::Unknown;
        if (weapon.empty())
            return VisualImpactKind::Blunt;

        const auto* store = MWBase::Environment::get().getESMStore();
        if (!store)
            return VisualImpactKind::Unknown;
        const auto* record = store->get<ESM::Weapon>().search(weapon);
        if (!record)
            return VisualImpactKind::Unknown;
        const auto& type = record->mData.mType;
        using WT = ESM::WeaponType;
        if (type == WT::BluntOneHand || type == WT::BluntTwoClose
            || type == WT::BluntTwoWide || type == WT::HandToHand)
            return VisualImpactKind::Blunt;
        if (type == WT::SpearTwoWide)
            return VisualImpactKind::Piercing;
        if (type == WT::ShortBladeOneHand || type == WT::LongBladeOneHand
            || type == WT::LongBladeTwoHand || type == WT::AxeOneHand || type == WT::AxeTwoHand)
            return VisualImpactKind::Cutting;
        const auto* custom = store->get<ESM::WeaponType>().search(type);
        if (custom && custom->mWeaponClass != WT::Melee)
            return VisualImpactKind::Projectile;
        return VisualImpactKind::Unknown;
    }

    bool isWeaponType(ESM::RefId weaponTypeId)
    {
        return !weaponTypeId.empty() && weaponTypeId != ESM::WeaponType::PickProbe
            && weaponTypeId != ESM::WeaponType::HandToHand && weaponTypeId != ESM::WeaponType::Spell;
    }

    bool isWeaponOrToolType(ESM::RefId weaponTypeId)
    {
        return isWeaponType(weaponTypeId) || weaponTypeId == ESM::WeaponType::PickProbe;
    }

    std::vector<std::string_view> getAllWeaponTypeShortGroups()
    {
        // Go via a set to eliminate duplicates.
        std::set<std::string_view> shortGroupSet;
        for (const ESM::WeaponType& type : MWBase::Environment::get().getESMStore()->get<ESM::WeaponType>())
        {
            std::string_view shortGroup = type.mShortGroup;
            if (!shortGroup.empty())
                shortGroupSet.insert(shortGroup);
        }

        return std::vector<std::string_view>(shortGroupSet.begin(), shortGroupSet.end());
    }
}
