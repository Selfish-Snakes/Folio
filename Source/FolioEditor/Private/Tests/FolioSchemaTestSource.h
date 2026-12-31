#pragma once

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

UCLASS(Abstract, NotBlueprintable, Hidden)
class UFolioSchemaTestSource : public UFolioSchemaTestBase
{
	GENERATED_BODY()
};
