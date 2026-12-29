#include "../../pch.h"
#include "../Public/FortCheatManager.h"
#include "../Public/FortInventory.h"
#include "../Public/FortPlayerPawnAthena.h"
#include "../Public/FortPlayerStateAthena.h"
#include "../Public/FortQuestManager.h"
#include "../Public/FortVolume.h"
#include "GameplayTagContainer.h"

class UAthenaPickaxeItemDefinition : public UFortItemDefinition
{
public:
    UCLASS_COMMON_MEMBERS(UAthenaPickaxeItemDefinition);

    DEFINE_PROP(WeaponDefinition, UFortItemDefinition*);
};

class UCustomCharacterPart : public UObject
{
public:
    UCLASS_COMMON_MEMBERS(UCustomCharacterPart);

    DEFINE_PROP(CharacterPartType, uint8);
};

class UAthenaCharacterPartItemDefinition : public UFortItemDefinition
{
public:
    UCLASS_COMMON_MEMBERS(UAthenaCharacterPartItemDefinition);

    DEFINE_PROP(CharacterParts, TArray<UCustomCharacterPart*>);
};

class UFortHeroSpecialization : UObject
{
public:
    UCLASS_COMMON_MEMBERS(UFortHeroSpecialization);

    DEFINE_PROP(CharacterParts, TArray<TSoftObjectPtr<UCustomCharacterPart>>);
};

class UFortHeroType : public UObject
{
public:
    UCLASS_COMMON_MEMBERS(UFortHeroType);

    DEFINE_PROP(Specializations, TArray<TSoftObjectPtr<UFortHeroSpecialization>>);
};

class UAthenaCharacterItemDefinition : public UFortItemDefinition
{
