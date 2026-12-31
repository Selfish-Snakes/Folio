#pragma once

#include "CoreMinimal.h"

#include "FolioViewModelBindings.generated.h"

class FFolioDocumentHost;

/** The owning UObject retains only the current source for each name, including between mounts. */
USTRUCT()
struct FFolioViewModelBinding
{
	GENERATED_BODY()

	UPROPERTY()
	FString ModelName;

	UPROPERTY()
	TObjectPtr<UObject> Source = nullptr;

	bool bPollEveryFrame = true;
	bool bControlled = false;
	bool bFailed = false;
};

/** A cleared name stays reserved so a later rebuild cannot silently substitute preview data. */
USTRUCT()
struct FFolioViewModelBindings
{
	GENERATED_BODY()

	bool Bind(FFolioDocumentHost* Host, const FString& Name, UObject* Source, bool bPollEveryFrame, bool bControlled = false);
	bool Unbind(FFolioDocumentHost* Host, const FString& Name);
	void Clear(FFolioDocumentHost* Host);
	void Attach(FFolioDocumentHost& Host, UObject* Owner);
	void SetActive(FFolioDocumentHost* Host, bool bNewActive);
	FOLIO_API bool HasError(const FString& Name) const;

private:
	UPROPERTY()
	TArray<FFolioViewModelBinding> Entries;
	bool bActive = true;
};
