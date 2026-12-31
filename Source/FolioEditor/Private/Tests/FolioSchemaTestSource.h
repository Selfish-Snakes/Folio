#pragma once

#include "Math/Vector2D.h"
#include "UObject/Object.h"

#include "FolioSchemaTestSource.generated.h"

/** Export reads property flags. The public host test exercises notification delivery. */
UCLASS(Abstract, NotBlueprintable, Hidden)
class UFolioSchemaTestBase : public UObject
{
	GENERATED_BODY()

public:
	UPROPERTY(BlueprintReadOnly, Category = "Folio")
	bool bShowBar = false;

	UPROPERTY(BlueprintReadOnly, Category = "Folio")
	float Fraction = 0.f;

	UPROPERTY(BlueprintReadOnly, Category = "Folio")
	FText Label;

	UFUNCTION(BlueprintPure, Category = "Folio")
	float GetFraction() const { return Fraction; }
};

UENUM(BlueprintType)
enum class EFolioSchemaTestOrder : uint8
{
	None = 0,
	First = 2,
	Last = 5
};

UCLASS(NotBlueprintable, Hidden)
class UFolioSchemaTestSource : public UFolioSchemaTestBase
{
	GENERATED_BODY()

public:
	UPROPERTY(BlueprintReadWrite, Category = "Folio")
	int32 Page = 0;

	UFUNCTION(BlueprintCallable, Category = "Folio")
	void SetPage(int32 NewPage) { Page = NewPage; }

	UFUNCTION(BlueprintCallable, Category = "Folio")
	void Choose() { ++Page; }

	UFUNCTION(BlueprintCallable, Category = "Folio")
	void ResetPage() { Page = 0; }

	UPROPERTY()
	int32 PrivateValue = 0;

	UFUNCTION(BlueprintCallable, Category = "Folio")
	void Sort(EFolioSchemaTestOrder Order, bool bAscending) { Page = bAscending ? 0 : static_cast<int32>(Order); }
};

UCLASS(NotBlueprintable, Hidden)
class UFolioSchemaTestChild : public UFolioSchemaTestSource
{
	GENERATED_BODY()
};

UCLASS(NotBlueprintable, Hidden)
class UFolioSchemaTestCollection : public UObject
{
	GENERATED_BODY()

public:
	UPROPERTY(BlueprintReadOnly, Category = "Folio")
	TArray<TObjectPtr<UFolioSchemaTestSource>> Entries;

	UPROPERTY(BlueprintReadOnly, Category = "Folio")
	TArray<TObjectPtr<UFolioSchemaTestChild>> OtherEntries;

	UPROPERTY(BlueprintReadOnly, Category = "Folio")
	TArray<int32> Counts;

	UPROPERTY(BlueprintReadOnly, Category = "Folio")
	TArray<FVector2D> Positions;

	UFUNCTION(BlueprintCallable, Category = "Folio")
	void Choose() {}
};
