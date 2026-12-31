#pragma once

#include "CoreMinimal.h"
#include "FolioCommandTestSource.generated.h"

#if WITH_EDITORONLY_DATA

UENUM(BlueprintType)
enum class EFolioTestDirection : uint8
{
	None = 0,
	East = 3,
	West = 7
};

UCLASS(Hidden)
class UFolioCommandTestSource : public UObject
{
	GENERATED_BODY()

public:
	UFUNCTION(BlueprintCallable, Category = "Folio")
	void Accept(bool bEnabled, int32 Count, float Scale, const FString& Label, FName Id, EFolioTestDirection Direction)
	{
		++Calls;
		bLastEnabled = bEnabled;
		LastCount = Count;
		LastScale = Scale;
		LastLabel = Label;
		LastId = Id;
		LastDirection = Direction;
	}

	UFUNCTION(BlueprintCallable, Category = "Folio")
	void SetFlag() { ++Calls; }

	UFUNCTION(BlueprintPure, Category = "Folio")
	int32 Read() const { return Calls; }

	int32 Calls = 0;
	bool bLastEnabled = false;
	int32 LastCount = 0;
	float LastScale = 0;
	FString LastLabel;
	FName LastId;
	EFolioTestDirection LastDirection = EFolioTestDirection::East;
};

UCLASS(Hidden)
class UFolioCommandTestChild : public UFolioCommandTestSource
{
	GENERATED_BODY()
};

#endif
