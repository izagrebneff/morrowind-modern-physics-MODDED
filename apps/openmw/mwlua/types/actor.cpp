#include "types.hpp"

#include <array>
#include <algorithm>
#include <random>
#include <components/esm3/loadweap.hpp>
#include "apps/openmw/mwrender/animation.hpp"
#include "apps/openmw/mwworld/esmstore.hpp"
#include <cmath>
#include <limits>
#include <components/misc/mathutil.hpp>

#include <components/detournavigator/agentbounds.hpp>
#include <components/lua/luastate.hpp>
#include <components/misc/finitevalues.hpp>
#include <components/settings/values.hpp>

#include "apps/openmw/mwbase/environment.hpp"
#include "apps/openmw/mwbase/mechanicsmanager.hpp"
#include "apps/openmw/mwbase/windowmanager.hpp"
#include "apps/openmw/mwbase/world.hpp"
#include "apps/openmw/mwmechanics/actorutil.hpp"
#include "apps/openmw/mwmechanics/creaturestats.hpp"
#include "apps/openmw/mwmechanics/drawstate.hpp"
#include "apps/openmw/mwworld/class.hpp"
#include "apps/openmw/mwworld/player.hpp"
#include "apps/openmw/mwworld/inventorystore.hpp"
#include "apps/openmw/mwworld/worldmodel.hpp"
#include "apps/openmw/mwworld/datetimemanager.hpp"
#include "apps/openmw/mwrender/actoranimation.hpp"
#include "apps/openmw/mwrender/npcanimation.hpp"

#include "../localscripts.hpp"
#include "../luamanagerimp.hpp"
#include "../magicbindings.hpp"
#include "../stats.hpp"

namespace MWLua
{
    // Physical blood only; preserve the exclusion rules for Diverse Blood.
    static bool allowsMeleeBloodDecal(const MWWorld::Ptr& victim)
    {
        if (victim.isEmpty() || !victim.getClass().isActor())
            return false;
        auto& texture = victim.getRefData().mMeleeBloodTexture;
        // The Diverse Blood bridge can be absent or arrive after activation.
        // Match the known yethbug family only when no explicit color was supplied.
        if (texture.empty() && !victim.getClass().isNpc())
        {
            std::string model(victim.getClass().getModel(victim).value());
            std::string id = victim.getCellRef().getRefId().serializeText();
            for (auto* value : { &model, &id })
                for (char& c : *value)
                    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            if (model.find("yethbug") != std::string::npos || id.find("yethbug") != std::string::npos)
                texture = "tx_blood_orange.dds";
        }
        if (texture == "none" || texture == "tx_blood_energy.dds" || texture == "tx_blood_white.dds")
            return false;
        std::string model(victim.getClass().getModel(victim).value());
        std::string id = victim.getClass().isNpc() ? "" : victim.getCellRef().getRefId().serializeText();
        const auto lower = [](std::string& value) {
            for (char& c : value)
                if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        };
        lower(model);
        lower(id);
        const auto slash = model.find_last_of("/\\");
        if (slash != std::string::npos) model.erase(0, slash + 1);
        for (const char* token : { "skeleton", "skel_", "skel-", "ghost", "specter", "spectre",
                 "wraith", "apparition", "spirit", "atronach", "centurion", "automaton", "robot",
                 "golem", "dwspecter", "dwe_", "dwemer", "atro_", "monarch_frost",
                 "monarch_flame", "storm_tyrant", "ancestor_greater", "auroran", "morphoid" })
            if (model.find(token) != std::string::npos || id.find(token) != std::string::npos)
                return false;
        return true;
    }

    static void applyPhysicalBlood(const MWWorld::Ptr& victim, const MWWorld::Ptr& attacker,
        const ESM::RefId& weaponId, MWMechanics::DamageSourceType sourceType, const osg::Vec3f& hit,
        float healthBefore, float fatigueBefore)
    {
        const auto& cfg = Settings::modernPhysics();
        if ((!cfg.mBloodDecals && !cfg.mWeaponBlood) || !allowsMeleeBloodDecal(victim) || attacker.isEmpty()
            || victim == MWMechanics::getPlayer())
            return;
        const bool bodyBlood = cfg.mBloodDecals && (victim.getClass().isNpc() ? static_cast<bool>(cfg.mBloodNpcs) : static_cast<bool>(cfg.mBloodCreatures));
        std::string_view kind = "unarmed";
        if (sourceType == MWMechanics::DamageSourceType::Ranged)
        {
            if (!cfg.mBloodRanged) return;
            kind = "pierce";
        }
        else if (!weaponId.empty())
        {
            const auto* weapon = MWBase::Environment::get().getWorld()->getStore().get<ESM::Weapon>().search(weaponId);
            if (!weapon) return;
            const auto& type = weapon->mData.mType;
            if (type == ESM::WeaponType::ShortBladeOneHand || type == ESM::WeaponType::LongBladeOneHand
                || type == ESM::WeaponType::LongBladeTwoHand || type == ESM::WeaponType::AxeOneHand
                || type == ESM::WeaponType::AxeTwoHand)
                kind = "blade";
            else if (type == ESM::WeaponType::BluntOneHand || type == ESM::WeaponType::BluntTwoClose
                || type == ESM::WeaponType::BluntTwoWide)
                kind = "blunt";
            else if (type == ESM::WeaponType::SpearTwoWide)
                kind = "pierce";
            else return;
        }
        if (kind == "unarmed" && !cfg.mBloodUnarmed) return;
        const auto& stats = victim.getClass().getCreatureStats(victim);
        if (stats.getHealth().getCurrent() >= healthBefore
            && (kind != "unarmed" || stats.getFatigue().getCurrent() >= fatigueBefore))
            return;
        if (cfg.mWeaponBlood && attacker == MWMechanics::getPlayer()
            && sourceType == MWMechanics::DamageSourceType::Melee && kind != "unarmed"
            && stats.getHealth().getCurrent() < healthBefore)
            if (auto* animation = MWBase::Environment::get().getWorld()->getAnimation(attacker))
                animation->addWeaponBlood(victim.getRefData().mMeleeBloodTexture);
        if (!bodyBlood) return;
        const float fraction = std::clamp(stats.getHealth().getCurrent()
            / std::max(1.f, stats.getHealth().getBase()), 0.f, 1.f);
        const float low = std::clamp(static_cast<int>(cfg.mBloodChanceHealthy), 0, 100);
        const float high = std::max(low, static_cast<float>(std::clamp(static_cast<int>(cfg.mBloodChanceDying), 0, 100)));
        static thread_local std::mt19937 rng(std::random_device{}());
        if (std::uniform_real_distribution<float>(0.f, 100.f)(rng) >= low + (high-low)*(1.f-fraction))
            return;
        auto world = MWBase::Environment::get().getWorld();
        osg::Vec3f eye = attacker.getRefData().getPosition().asVec3();
        eye.z() += world->getHalfExtents(attacker, true).z() * 1.7f;
        osg::Vec3f outward = eye - hit;
        if (outward.normalize() < 1e-4f) return;
        if (auto* animation = world->getAnimation(victim))
            animation->addMeleeBlood(hit, outward, kind, false);
    }

    // Attach the actual Lua Hit position to the damage entry generated by the same action.
    // A bone-local coordinate follows the actor's animation instead of remaining in world space.
    static void localizeVisualImpact(const MWWorld::Ptr& victim, MWMechanics::VisualImpact& impact,
        const osg::Vec3f& hit, int attackType)
    {
        if (!std::isfinite(hit.x()) || !std::isfinite(hit.y()) || !std::isfinite(hit.z()))
            return;
        impact.mWorldPoint = hit;
        impact.mAttackType = attackType;
        if (impact.mKind == MWMechanics::VisualImpactKind::Cutting && attackType == ESM::Weapon::AT_Thrust)
            impact.mKind = MWMechanics::VisualImpactKind::Piercing;

        auto* animation = MWBase::Environment::get().getWorld()->getAnimation(victim);
        if (!animation)
            return;
        float best = std::numeric_limits<float>::max();
        const auto consider = [&](const std::string& name, const osg::Matrixf& world, const osg::Vec3f& center) {
            if (name.empty() || name.find("weapon") != std::string::npos || name.find("shield") != std::string::npos
                || name.find("arrow") != std::string::npos || name.find("camera") != std::string::npos)
                return;
            const float score = (center * world - hit).length2();
            if (!std::isfinite(score) || score >= best)
                return;
            osg::Matrixf inverse;
            if (!inverse.invert(world))
                return;
            const osg::Vec3f local = hit * inverse;
            if (!std::isfinite(local.x()) || !std::isfinite(local.y()) || !std::isfinite(local.z()))
                return;
            best = score;
            impact.mBone = name;
            impact.mBonePoint = local;
        };
        for (const auto& bone : animation->getSkinnedBones())
            consider(bone.mName, bone.mWorld, bone.mCenter);
        if (impact.mBone.empty())
            for (const auto& piece : animation->getRigidPieces())
                consider(piece.mName, piece.mWorld, piece.mBounds.center());
    }

    using EquipmentItem = std::variant<std::string, ObjectId>;
    using Equipment = std::map<int, EquipmentItem>;
    static constexpr int sAnySlot = -1;

    static std::pair<MWWorld::ContainerStoreIterator, bool> findInInventory(
        MWWorld::ContainerStore& store, const EquipmentItem& item, int slot, bool isInventoryStore)
    {
        auto oldIt = slot != sAnySlot && isInventoryStore ? static_cast<MWWorld::InventoryStore&>(store).getSlot(slot)
                                                          : store.end();
        MWWorld::Ptr itemPtr;

        if (std::holds_alternative<ObjectId>(item))
        {
            itemPtr = MWBase::Environment::get().getWorldModel()->getPtr(std::get<ObjectId>(item));
            if (oldIt != store.end() && *oldIt == itemPtr)
                return { oldIt, true }; // already equipped
            if (itemPtr.isEmpty() || itemPtr.getCellRef().getCount() == 0 || itemPtr.getContainerStore() != &store)
            {
                Log(Debug::Warning) << "Object" << std::get<ObjectId>(item).toString() << " is not in inventory";
                return { store.end(), false };
            }
        }
        else
        {
            const auto& stringId = std::get<std::string>(item);
            ESM::RefId recordId = ESM::RefId::deserializeText(stringId);
            if (oldIt != store.end() && oldIt->getCellRef().getRefId() == recordId)
                return { oldIt, true }; // already equipped
            itemPtr = store.search(recordId);
            if (itemPtr.isEmpty() || itemPtr.getCellRef().getCount() == 0)
            {
                Log(Debug::Warning) << "There is no object with recordId='" << stringId << "' in inventory";
                return { store.end(), false };
            }
        }

        // TODO: Refactor InventoryStore to accept Ptr and get rid of this linear search.
        MWWorld::ContainerStoreIterator it = std::find(store.begin(), store.end(), itemPtr);
        if (it == store.end()) // should never happen
            throw std::logic_error("Item not found in container");

        return { it, false };
    }

    static void setEquipment(const MWWorld::Ptr& actor, const Equipment& equipment)
    {
        bool isPlayer = actor == MWBase::Environment::get().getWorld()->getPlayerPtr();
        MWWorld::InventoryStore& store = actor.getClass().getInventoryStore(actor);
        // Capture hands and helmet before any inventory callback rebuilds the worn model.
        if (!isPlayer && actor.getClass().getCreatureStats(actor).isDead())
        {
            auto world = MWBase::Environment::get().getWorld();
            if (auto* animation = dynamic_cast<MWRender::ActorAnimation*>(world->getAnimation(actor)))
            {
                for (const int slot : { MWWorld::InventoryStore::Slot_CarriedRight,
                         MWWorld::InventoryStore::Slot_CarriedLeft, MWWorld::InventoryStore::Slot_Helmet })
                {
                    auto it = store.getSlot(slot);
                    if (it == store.end() || equipment.find(slot) != equipment.end())
                        continue;
                    std::optional<osg::Matrixf> matrix;
                    if (slot == MWWorld::InventoryStore::Slot_Helmet)
                    {
                        if (const auto* npc = dynamic_cast<const MWRender::NpcAnimation*>(animation))
                            matrix = npc->getHelmetWorldMatrix();
                    }
                    else
                        matrix = animation->getCarriedItemWorldMatrix(slot == MWWorld::InventoryStore::Slot_CarriedLeft);
                    if (!matrix)
                        continue;
                    osg::Vec3f pos, scale;
                    osg::Quat rotation, scaleOrientation;
                    matrix->decompose(pos, rotation, scale, scaleOrientation);
                    const osg::Vec3f rot = Misc::toEulerAnglesZYX(rotation);
                    if (!std::isfinite(pos.x()) || !std::isfinite(pos.y()) || !std::isfinite(pos.z())
                        || !std::isfinite(rot.x()) || !std::isfinite(rot.y()) || !std::isfinite(rot.z()))
                        continue;
                    ESM::Position release{};
                    for (int i = 0; i < 3; ++i)
                    {
                        release.pos[i] = pos[i];
                        release.rot[i] = rot[i];
                    }
                    (*it).getRefData().mCorpseGearPose = MWWorld::RefData::CorpseGearPose{
                        release, world->getTimeManager()->getSimulationTime() };
                    Log(Debug::Verbose) << "[CorpseGear] captured slot " << slot << " at "
                        << pos.x() << ", " << pos.y() << ", " << pos.z();
                }
            }
        }
        std::array<bool, MWWorld::InventoryStore::Slots> usedSlots;
        std::fill(usedSlots.begin(), usedSlots.end(), false);

        auto tryEquipToSlot = [&store, &usedSlots, isPlayer](int slot, const EquipmentItem& item) -> bool {
            auto [it, alreadyEquipped] = findInInventory(store, item, slot, true);
            if (alreadyEquipped)
                return true;
            if (it == store.end())
                return false;
            MWWorld::Ptr itemPtr = *it;

            auto [allowedSlots, _] = itemPtr.getClass().getEquipmentSlots(itemPtr);
            bool requestedSlotIsAllowed
                = std::find(allowedSlots.begin(), allowedSlots.end(), slot) != allowedSlots.end();
            if (!requestedSlotIsAllowed)
            {
                auto firstAllowed
                    = std::find_if(allowedSlots.begin(), allowedSlots.end(), [&](int s) { return !usedSlots[s]; });
                if (firstAllowed == allowedSlots.end())
                {
                    Log(Debug::Warning) << "No suitable slot for " << itemPtr.toString();
                    return false;
                }
                slot = *firstAllowed;
            }

            bool skipEquip = false;

            if (isPlayer)
            {
                const ESM::RefId& script = itemPtr.getClass().getScript(itemPtr);
                if (!script.empty())
                {
                    MWScript::Locals& locals = itemPtr.getRefData().getLocals();
                    locals.setVarByInt(script, "onpcequip", 1);
                    skipEquip = locals.getIntVar(script, "pcskipequip") == 1;
                }
            }

            if (!skipEquip)
                store.equip(slot, it);

            return requestedSlotIsAllowed; // return true if equipped to requested slot and false if slot was changed
        };

        for (int slot = 0; slot < MWWorld::InventoryStore::Slots; ++slot)
        {
            auto oldIt = store.getSlot(slot);
            auto newIt = equipment.find(slot);
            if (newIt == equipment.end())
            {
                if (oldIt != store.end())
                    store.unequipSlot(slot);
                continue;
            }
            if (tryEquipToSlot(slot, newIt->second))
                usedSlots[slot] = true;
        }
        for (const auto& [slot, item] : equipment)
            if (slot >= MWWorld::InventoryStore::Slots)
                tryEquipToSlot(sAnySlot, item);
    }

    static void setSelectedEnchantedItem(const MWWorld::Ptr& actor, const EquipmentItem& item)
    {
        MWWorld::ContainerStore& contStore = actor.getClass().getContainerStore(actor);
        // We're not passing in a specific slot, so ignore the already equipped return value
        auto [it, _] = findInInventory(contStore, item, sAnySlot, actor.getClass().hasInventoryStore(actor));
        if (it == contStore.end())
            return;
        if (!actor.getClass().hasInventoryStore(actor))
        {
            contStore.setSelectedEnchantItem(it);
            return;
        }

        MWWorld::InventoryStore& store = actor.getClass().getInventoryStore(actor);
        MWWorld::Ptr itemPtr = *it;

        // Equip the item if applicable
        auto slots = itemPtr.getClass().getEquipmentSlots(itemPtr);
        if (!slots.first.empty())
        {
            bool alreadyEquipped = false;
            for (auto slot : slots.first)
            {
                if (store.getSlot(slot) == it)
                    alreadyEquipped = true;
            }

            if (!alreadyEquipped)
            {
                MWBase::Environment::get().getWindowManager()->useItem(itemPtr);
                // make sure that item was successfully equipped
                if (!store.isEquipped(itemPtr))
                    return;
            }
        }
        store.setSelectedEnchantItem(it);
        // to reset WindowManager::mSelectedSpell immediately
        MWBase::Environment::get().getWindowManager()->setSelectedEnchantItem(*it);
    }

    void addActorBindings(sol::table actor, const Context& context)
    {
        sol::state_view lua = context.sol();
        actor["STANCE"]
            = LuaUtil::makeStrictReadOnly(LuaUtil::tableFromPairs<std::string_view, MWMechanics::DrawState>(lua,
                {
                    { "Nothing", MWMechanics::DrawState::Nothing },
                    { "Weapon", MWMechanics::DrawState::Weapon },
                    { "Spell", MWMechanics::DrawState::Spell },
                }));
        actor["EQUIPMENT_SLOT"] = LuaUtil::makeStrictReadOnly(LuaUtil::tableFromPairs<std::string_view, int>(lua,
            { { "Helmet", MWWorld::InventoryStore::Slot_Helmet }, { "Cuirass", MWWorld::InventoryStore::Slot_Cuirass },
                { "Greaves", MWWorld::InventoryStore::Slot_Greaves },
                { "LeftPauldron", MWWorld::InventoryStore::Slot_LeftPauldron },
                { "RightPauldron", MWWorld::InventoryStore::Slot_RightPauldron },
                { "LeftGauntlet", MWWorld::InventoryStore::Slot_LeftGauntlet },
                { "RightGauntlet", MWWorld::InventoryStore::Slot_RightGauntlet },
                { "Boots", MWWorld::InventoryStore::Slot_Boots }, { "Shirt", MWWorld::InventoryStore::Slot_Shirt },
                { "Pants", MWWorld::InventoryStore::Slot_Pants }, { "Skirt", MWWorld::InventoryStore::Slot_Skirt },
                { "Robe", MWWorld::InventoryStore::Slot_Robe }, { "LeftRing", MWWorld::InventoryStore::Slot_LeftRing },
                { "RightRing", MWWorld::InventoryStore::Slot_RightRing },
                { "Amulet", MWWorld::InventoryStore::Slot_Amulet }, { "Belt", MWWorld::InventoryStore::Slot_Belt },
                { "CarriedRight", MWWorld::InventoryStore::Slot_CarriedRight },
                { "CarriedLeft", MWWorld::InventoryStore::Slot_CarriedLeft },
                { "Ammunition", MWWorld::InventoryStore::Slot_Ammunition } }));

        actor["getStance"] = [](const Object& o) {
            const MWWorld::Class& cls = o.ptr().getClass();
            if (cls.isActor())
                return cls.getCreatureStats(o.ptr()).getDrawState();
            else
                throw std::runtime_error("Actor expected");
        };
        actor["stance"] = actor["getStance"]; // for compatibility; should be removed later
        actor["setStance"] = [](const SelfObject& self, int stance) {
            const MWWorld::Class& cls = self.ptr().getClass();
            if (!cls.isActor())
                throw std::runtime_error("Actor expected");
            auto& stats = cls.getCreatureStats(self.ptr());
            if (stance != static_cast<int>(MWMechanics::DrawState::Nothing)
                && stance != static_cast<int>(MWMechanics::DrawState::Weapon)
                && stance != static_cast<int>(MWMechanics::DrawState::Spell))
            {
                throw std::runtime_error("Incorrect stance");
            }
            MWMechanics::DrawState newDrawState = static_cast<MWMechanics::DrawState>(stance);
            if (stats.getDrawState() == newDrawState)
                return;
            if (newDrawState == MWMechanics::DrawState::Spell)
            {
                bool hasSelectedSpell;
                if (self.ptr() == MWBase::Environment::get().getWorld()->getPlayerPtr())
                    // For the player selecting spell in UI doesn't change selected spell in CreatureStats (was
                    // implemented this way to prevent changing spell during casting, probably should be refactored), so
                    // we have to handle the player separately.
                    hasSelectedSpell = !MWBase::Environment::get().getWindowManager()->getSelectedSpell().empty();
                else
                    hasSelectedSpell = !stats.getSpells().getSelectedSpell().empty();
                if (!hasSelectedSpell)
                {
                    const MWWorld::ContainerStore& store = cls.getContainerStore(self.ptr());
                    if (store.getSelectedEnchantItem() == store.end())
                        return; // No selected spell and no selected enchanted item; can't use magic stance.
                }
            }
            MWBase::MechanicsManager* mechanics = MWBase::Environment::get().getMechanicsManager();
            // We want to interrupt animation only if attack is preparing, but still is not triggered.
            // Otherwise we will get a "speedshooting" exploit, when player can skip reload animation by hitting "Toggle
            // Weapon" key twice.
            if (mechanics->isAttackPreparing(self.ptr()))
                stats.setAttackingOrSpell(false); // interrupt attack
            else if (mechanics->isAttackingOrSpell(self.ptr()))
                return; // can't be interrupted; ignore setStance
            stats.setDrawState(newDrawState);
        };

        // Player-local request. The controller consumes it before the release/hit transition.
        actor["cancelDirectionalAttack"] = [](const SelfObject& self) {
            if (self.ptr() != MWMechanics::getPlayer())
                return false;
            auto& env = MWBase::Environment::get();
            auto& player = env.getWorld()->getPlayer();
            if (!Settings::modernPhysics().mDirectionalCombat || !player.directionalHeld()
                || player.getDrawState() != MWMechanics::DrawState::Weapon)
                return false;
            const auto mechanics = env.getMechanicsManager();
            if (mechanics->isAttackingOrSpell(self.ptr()) && !mechanics->isAttackPreparing(self.ptr()))
                return false;
            player.requestDirectionalCancel();
            return true;
        };
        actor["directionalAttackCancelPending"] = [](const SelfObject& self) {
            return self.ptr() == MWMechanics::getPlayer()
                && MWBase::Environment::get().getWorld()->getPlayer().directionalCancelPending();
        };

        actor["getSelectedEnchantedItem"] = [](sol::this_state thisState, const Object& o) -> sol::object {
            const MWWorld::Ptr& ptr = o.ptr();
            if (!ptr.getClass().isActor())
                return sol::nil;
            MWWorld::ContainerStore& store = ptr.getClass().getContainerStore(ptr);
            auto it = store.getSelectedEnchantItem();
            if (it == store.end())
                return sol::nil;
            MWBase::Environment::get().getWorldModel()->registerPtr(*it);
            if (o.isGObject())
                return sol::make_object(thisState, GObject(*it));
            else
                return sol::make_object(thisState, LObject(*it));
        };
        actor["setSelectedEnchantedItem"] = [context](const SelfObject& obj, const sol::object& item) {
            const MWWorld::Ptr& ptr = obj.ptr();
            if (!ptr.getClass().isActor())
                return;

            EquipmentItem ei;
            if (item.is<Object>())
            {
                ei = LuaUtil::cast<Object>(item).id();
            }
            else
            {
                ei = LuaUtil::cast<std::string>(item);
            }
            context.mLuaManager->addAction(
                [obj = Object(ptr), ei = std::move(ei)] { setSelectedEnchantedItem(obj.ptr(), ei); },
                "setSelectedEnchantedItemAction");
        };

        actor["canMove"] = [](const Object& o) {
            const MWWorld::Class& cls = o.ptr().getClass();
            return cls.getMaxSpeed(o.ptr()) > 0;
        };
        actor["getRunSpeed"] = [](const Object& o) {
            const MWWorld::Class& cls = o.ptr().getClass();
            return cls.getRunSpeed(o.ptr());
        };
        actor["getWalkSpeed"] = [](const Object& o) {
            const MWWorld::Class& cls = o.ptr().getClass();
            return cls.getWalkSpeed(o.ptr());
        };
        actor["getCurrentSpeed"] = [](const Object& o) {
            const MWWorld::Class& cls = o.ptr().getClass();
            return cls.getCurrentSpeed(o.ptr());
        };

        // for compatibility; should be removed later
        actor["runSpeed"] = actor["getRunSpeed"];
        actor["walkSpeed"] = actor["getWalkSpeed"];
        actor["currentSpeed"] = actor["getCurrentSpeed"];

        actor["isOnGround"]
            = [](const LObject& o) { return MWBase::Environment::get().getWorld()->isOnGround(o.ptr()); };
        actor["isSwimming"]
            = [](const LObject& o) { return MWBase::Environment::get().getWorld()->isSwimming(o.ptr()); };

        actor["inventory"] = sol::overload([](const LObject& o) { return Inventory<LObject>{ o }; },
            [](const GObject& o) { return Inventory<GObject>{ o }; });
        auto getAllEquipment = [](sol::this_state thisState, const Object& o) {
            const MWWorld::Ptr& ptr = o.ptr();
            sol::table equipment(thisState, sol::create);
            if (!ptr.getClass().hasInventoryStore(ptr))
                return equipment;

            MWWorld::InventoryStore& store = ptr.getClass().getInventoryStore(ptr);
            for (int slot = 0; slot < MWWorld::InventoryStore::Slots; ++slot)
            {
                auto it = store.getSlot(slot);
                if (it == store.end())
                    continue;
                MWBase::Environment::get().getWorldModel()->registerPtr(*it);
                if (o.isGObject())
                    equipment[slot] = sol::make_object(thisState, GObject(*it));
                else
                    equipment[slot] = sol::make_object(thisState, LObject(*it));
            }
            return equipment;
        };
        auto getEquipmentFromSlot = [](sol::this_state thisState, const Object& o, int slot) -> sol::object {
            const MWWorld::Ptr& ptr = o.ptr();
            if (!ptr.getClass().hasInventoryStore(ptr))
                return sol::nil;
            MWWorld::InventoryStore& store = ptr.getClass().getInventoryStore(ptr);
            auto it = store.getSlot(slot);
            if (it == store.end())
                return sol::nil;
            MWBase::Environment::get().getWorldModel()->registerPtr(*it);
            if (o.isGObject())
                return sol::make_object(thisState, GObject(*it));
            else
                return sol::make_object(thisState, LObject(*it));
        };
        actor["getEquipment"] = sol::overload(getAllEquipment, getEquipmentFromSlot);
        actor["equipment"] = actor["getEquipment"]; // for compatibility; should be removed later
        actor["hasEquipped"] = [](const Object& o, const Object& item) {
            const MWWorld::Ptr& ptr = o.ptr();
            if (!ptr.getClass().hasInventoryStore(ptr))
                return false;
            MWWorld::InventoryStore& store = ptr.getClass().getInventoryStore(ptr);
            return store.isEquipped(item.ptr());
        };
        actor["setEquipment"] = [context](const SelfObject& obj, const sol::table& equipment) {
            const MWWorld::Ptr& ptr = obj.ptr();
            if (!ptr.getClass().hasInventoryStore(ptr))
            {
                if (!equipment.empty())
                    throw std::runtime_error(obj.toString() + " has no equipment slots");
                return;
            }
            Equipment eqp;
            for (auto& [key, value] : equipment)
            {
                int slot = LuaUtil::cast<int>(key);
                if (value.is<Object>())
                    eqp[slot] = LuaUtil::cast<Object>(value).id();
                else
                    eqp[slot] = LuaUtil::cast<std::string>(value);
            }
            context.mLuaManager->addAction(
                [obj = Object(ptr), eqp = std::move(eqp)] { setEquipment(obj.ptr(), eqp); }, "SetEquipmentAction");
        };
        actor["getPathfindingAgentBounds"] = [](sol::this_state thisState, const LObject& o) {
            const DetourNavigator::AgentBounds agentBounds
                = MWBase::Environment::get().getWorld()->getPathfindingAgentBounds(o.ptr());
            sol::table result(thisState, sol::create);
            result["shapeType"] = agentBounds.mShapeType;
            result["halfExtents"] = agentBounds.mHalfExtents;
            return result;
        };
        actor["isInActorsProcessingRange"] = [](const Object& o) {
            const MWWorld::Ptr player = MWMechanics::getPlayer();
            const auto& target = o.ptr();
            if (target == player)
                return true;

            if (!target.getClass().isActor())
                throw std::runtime_error("Actor expected");

            if (target.getCell()->getCell()->getWorldSpace() != player.getCell()->getCell()->getWorldSpace())
                return false;

            const int actorsProcessingRange = Settings::game().mActorsProcessingRange;
            const osg::Vec3f playerPos = player.getRefData().getPosition().asVec3();

            const float dist = (playerPos - target.getRefData().getPosition().asVec3()).length2();
            return dist <= (actorsProcessingRange * actorsProcessingRange);
        };

        actor["isDead"] = [](const Object& o) {
            const auto& target = o.ptr();
            return target.getClass().getCreatureStats(target).isDead();
        };

        actor["isDeathFinished"] = [](const Object& o) {
            const auto& target = o.ptr();
            return target.getClass().getCreatureStats(target).isDeathAnimationFinished();
        };

        actor["getEncumbrance"] = [](const Object& object) -> float {
            const MWWorld::Ptr ptr = object.ptr();
            return ptr.getClass().getEncumbrance(ptr);
        };

        actor["getCapacity"] = [](const Object& object) -> float {
            const MWWorld::Ptr ptr = object.ptr();
            return ptr.getClass().getCapacity(ptr);
        };

        actor["getBarterGold"] = [](const Object& object) -> int {
            const MWWorld::Ptr ptr = object.ptr();
            return ptr.getClass().getCreatureStats(ptr).getGoldPool();
        };

        actor["setBarterGold"] = [context](const Object& object, int gold) {
            if (gold < 0)
                throw std::runtime_error("Barter gold must be positive");
            if (!object.isGObject() && !object.isSelfObject())
                throw std::runtime_error("Can only be used in global scripts or in local scripts on self.");
            context.mLuaManager->addAction(
                [obj = Object(object), gold] {
                    const MWWorld::Ptr ptr = obj.ptr();
                    ptr.getClass().getCreatureStats(ptr).setGoldPool(gold);
                },
                "SetBarterGoldAction");
        };

        actor["_onHit"] = [context](const SelfObject& self, const sol::table& options) {
            sol::optional<sol::table> damageLua = options.get<sol::optional<sol::table>>("damage");
            std::map<std::string, float> damageCpp;
            if (damageLua)
            {
                for (auto& [key, value] : damageLua.value())
                {
                    damageCpp[key.as<std::string>()] = value.as<Misc::FiniteFloat>();
                }
            }
            std::string sourceTypeStr = options.get_or<std::string>("sourceType", "unspecified");
            MWMechanics::DamageSourceType sourceType = MWMechanics::DamageSourceType::Unspecified;
            if (sourceTypeStr == "melee")
                sourceType = MWMechanics::DamageSourceType::Melee;
            else if (sourceTypeStr == "ranged")
                sourceType = MWMechanics::DamageSourceType::Ranged;
            else if (sourceTypeStr == "magic")
                sourceType = MWMechanics::DamageSourceType::Magical;
            std::string_view ammoId = options.get_or<std::string_view>("ammo", {});
            ESM::RefId weaponId = ESM::RefId::deserializeText(ammoId);
            if (weaponId.empty())
            {
                if (sol::optional<Object> weapon = options.get<sol::optional<Object>>("weapon"))
                {
                    MWWorld::Ptr weaponPtr = weapon->ptrOrEmpty();
                    if (!weaponPtr.isEmpty())
                        weaponId = weaponPtr.getCellRef().getRefId();
                }
            }

            context.mLuaManager->addAction(
                [self = Object(self), damages = std::move(damageCpp),
                    attacker = options.get<sol::optional<Object>>("attacker"), weaponId,
                    successful = options.get<bool>("successful"), sourceType = sourceType,
                    hitPosition = options.get<sol::optional<osg::Vec3f>>("hitPos"),
                    attackType = options.get<sol::optional<int>>("type").value_or(-1),
                    ammo = ESM::RefId::deserializeText(ammoId)] {
                    MWWorld::Ptr attackerPtr;
                    MWWorld::Ptr weaponPtr;
                    if (attacker)
                        attackerPtr = attacker->ptr();
                    const auto victim = self.ptr();
                    const auto& before = victim.getClass().getCreatureStats(victim);
                    const bool wasDead = before.isDead();
                    const float healthBefore = before.getHealth().getCurrent();
                    const float fatigueBefore = before.getFatigue().getCurrent();
                    const auto impactRevision = before.getVisualImpactRevision();
                    victim.getClass().onHit(victim, damages, weaponId, attackerPtr, successful, sourceType);
                    if (!wasDead && successful && hitPosition
                        && (sourceType == MWMechanics::DamageSourceType::Melee
                            || sourceType == MWMechanics::DamageSourceType::Ranged))
                    {
                        auto& after = victim.getClass().getCreatureStats(victim);
                        if (auto* impact = after.getNewVisualImpact(impactRevision))
                        {
                            localizeVisualImpact(victim, *impact, *hitPosition, attackType);
                            if (Settings::modernPhysics().mDynamicDamage && Settings::modernPhysics().mArmorDents
                                && static_cast<int>(Settings::modernPhysics().mArmorDentIntensity) > 0
                                && impact->mKind == MWMechanics::VisualImpactKind::Blunt && !attackerPtr.isEmpty()
                                && !impact->mWeapon.empty() && impact->mWorldPoint)
                            {
                                auto world = MWBase::Environment::get().getWorld();
                                osg::Vec3f eye = attackerPtr.getRefData().getPosition().asVec3();
                                eye.z() += world->getHalfExtents(attackerPtr, true).z() * 1.7f;
                                if (auto* animation = world->getAnimation(victim))
                                    animation->addArmorDent(*hitPosition, eye - *hitPosition, impact->mDamage);
                            }
                        }
                    }
                    if (!wasDead && successful && hitPosition
                        && (sourceType == MWMechanics::DamageSourceType::Melee || sourceType == MWMechanics::DamageSourceType::Ranged))
                        applyPhysicalBlood(victim, attackerPtr, weaponId, sourceType, *hitPosition, healthBefore, fatigueBefore);
                    if (sourceType == MWMechanics::DamageSourceType::Ranged && successful && hitPosition && !ammo.empty())
                        MWMechanics::finishProjectileHit(victim, ammo, *hitPosition,
                            !wasDead && victim.getClass().getCreatureStats(victim).isDead());
                },
                "HitAction");
        };

        actor["setMeleeBloodTexture"] = [context](const Object& object, std::string texture) {
            if (!object.isGObject() && !object.isSelfObject())
                throw std::runtime_error("Global script or self required");
            if (texture != "" && texture != "none" && texture != "tx_blood_energy.dds"
                && texture != "tx_blood_white.dds" && texture != "tx_blood_dark.dds"
                && texture != "tx_blood_gold.dds" && texture != "tx_blood_blue.dds"
                && texture != "tx_blood_green.dds" && texture != "tx_blood_orange.dds")
                throw std::runtime_error("Unknown blood texture category");
            context.mLuaManager->addAction([obj = Object(object), texture] {
                const auto ptr = obj.ptr();
                if (ptr.getClass().isActor())
                    ptr.getRefData().mMeleeBloodTexture = texture;
            }, "SetMeleeBloodTextureAction");
        };

        actor["setKnockedDown"] = [context](const Object& object, bool value) {
            if (!object.isGObject() && !object.isSelfObject())
                throw std::runtime_error("Can only be used in global scripts or in local scripts on self.");
            context.mLuaManager->addAction(
                [obj = Object(object), value] {
                    const MWWorld::Ptr ptr = obj.ptr();
                    ptr.getClass().getCreatureStats(ptr).setKnockedDown(value);
                },
                "SetKnockedDownAction");
        };

        actor["getKnockedDown"] = [](const Object& object) {
            const MWWorld::Ptr ptr = object.ptr();
            return ptr.getClass().getCreatureStats(ptr).getKnockedDown();
        };

        actor["setHitRecovery"] = [context](const Object& object, bool value) {
            if (!object.isGObject() && !object.isSelfObject())
                throw std::runtime_error("Can only be used in global scripts or in local scripts on self.");
            context.mLuaManager->addAction(
                [obj = Object(object), value] {
                    const MWWorld::Ptr ptr = obj.ptr();
                    ptr.getClass().getCreatureStats(ptr).setHitRecovery(value);
                },
                "SetHitRecoveryAction");
        };

        actor["getHitRecovery"] = [](const Object& object) {
            const MWWorld::Ptr ptr = object.ptr();
            return ptr.getClass().getCreatureStats(ptr).getHitRecovery();
        };

        addActorStatsBindings(actor, context);
        addActorMagicBindings(actor, context);
    }
}
