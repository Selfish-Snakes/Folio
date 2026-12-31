#pragma once

#include "CoreMinimal.h"
#include "FieldNotificationDeclaration.h"
#include "FieldNotificationDelegate.h"
#include "INotifyFieldValueChanged.h"
#include "UObject/Object.h"

#include "FolioTestViewModel.generated.h"

#if WITH_EDITORONLY_DATA

/**
 * A view model that reports its own changes, for the tests to bind against.
 *
 * Written out by hand rather than derived from `UMVVMViewModelBase`, because that lives in the
 * ModelViewViewModel plugin and the whole claim being tested is that Folio needs only the engine's
 * `FieldNotification` interface. Deriving from MVVM would test MVVM.
 *
 * It is also the smallest complete example of what a C++ view model has to provide, which is worth
 * having somewhere readable.
 */
UCLASS(NotBlueprintable, Hidden)
class UFolioTestViewModel : public UObject, public INotifyFieldValueChanged
{
	GENERATED_BODY()

public:
	UPROPERTY(BlueprintReadWrite, Category = "Folio")
	int32 Score = 0;

	UPROPERTY(BlueprintReadWrite, Category = "Folio")
	FString PlayerName;

	/** Writes and announces, which is the whole contract of a view model. */
	void SetScore(int32 NewScore);
	void SetPlayerName(const FString& NewName);

	/** Writes without announcing, so a test can tell notification apart from polling. */
	void SetScoreSilently(const int32 NewScore) { Score = NewScore; }

	UFUNCTION(BlueprintCallable, Category = "Folio")
	void Confirm();

	int32 Confirmations = 0;
	bool bConfirmedDuringDispatch = false;
	int32 ListenerCount() const { return Notifications.GetView().Num(); }

	UE_FIELD_NOTIFICATION_DECLARE_CLASS_DESCRIPTOR_BASE_BEGIN()
		UE_FIELD_NOTIFICATION_DECLARE_ENUM_FIELD_BEGIN(Score)
		UE_FIELD_NOTIFICATION_DECLARE_ENUM_FIELD(PlayerName)
		UE_FIELD_NOTIFICATION_DECLARE_ENUM_FIELD_END()
		UE_FIELD_NOTIFICATION_DECLARE_FIELD(Score, )
		UE_FIELD_NOTIFICATION_DECLARE_FIELD(PlayerName, )
	UE_FIELD_NOTIFICATION_DECLARE_CLASS_DESCRIPTOR_BASE_END()

	//~ Begin INotifyFieldValueChanged
	virtual FDelegateHandle AddFieldValueChangedDelegate(UE::FieldNotification::FFieldId InFieldId,
		FFieldValueChangedDelegate InNewDelegate) override;
	virtual bool RemoveFieldValueChangedDelegate(UE::FieldNotification::FFieldId InFieldId,
		FDelegateHandle InHandle) override;
	virtual int32 RemoveAllFieldValueChangedDelegates(FDelegateUserObjectConst InUserObject) override;
	virtual int32 RemoveAllFieldValueChangedDelegates(UE::FieldNotification::FFieldId InFieldId,
		FDelegateUserObjectConst InUserObject) override;
	virtual void BroadcastFieldValueChanged(UE::FieldNotification::FFieldId InFieldId) override;
	//~ End INotifyFieldValueChanged

private:
	UE::FieldNotification::FFieldMulticastDelegate Notifications;
};

UCLASS(NotBlueprintable, Hidden)
class UFolioRowTestModel : public UFolioTestViewModel
{
	GENERATED_BODY()

public:
	UPROPERTY(BlueprintReadOnly, FieldNotify, Category = "Folio")
	bool Ready = false;

	void SetReady(const bool bValue)
	{
		Ready = bValue;
		BroadcastFieldValueChanged(FFieldNotificationClassDescriptor::Ready);
	}

	int32 Joins = 0;
	FSimpleDelegate OnJoin;

	UFUNCTION(BlueprintCallable, Category = "Folio")
	void RequestSelect() { ++Joins; }

	UFUNCTION(BlueprintCallable, Category = "Folio")
	void RequestJoin()
	{
		++Joins;
		OnJoin.ExecuteIfBound();
	}

	int32 Subscriptions = 0;
	virtual FDelegateHandle AddFieldValueChangedDelegate(UE::FieldNotification::FFieldId Field,
		FFieldValueChangedDelegate Delegate) override
	{
		++Subscriptions;
		return Super::AddFieldValueChangedDelegate(Field, MoveTemp(Delegate));
	}
};

UCLASS(NotBlueprintable, Hidden)
class UFolioListTestModel : public UFolioTestViewModel
{
	GENERATED_BODY()

public:
	UPROPERTY(BlueprintReadOnly, FieldNotify, Category = "Folio")
	TArray<TObjectPtr<UFolioRowTestModel>> Rows;

	UPROPERTY(BlueprintReadOnly, FieldNotify, Category = "Folio")
	TArray<TObjectPtr<UFolioRowTestModel>> MoreRows;

	UFUNCTION(BlueprintCallable, Category = "Folio")
	void RequestSelect(int32 Value) { Score = Value; }

	void SetRows(TArray<TObjectPtr<UFolioRowTestModel>> Values)
	{
		Rows = MoveTemp(Values);
		BroadcastFieldValueChanged(FFieldNotificationClassDescriptor::Rows);
	}

	void SetMoreRows(TArray<TObjectPtr<UFolioRowTestModel>> Values)
	{
		MoreRows = MoveTemp(Values);
		BroadcastFieldValueChanged(FFieldNotificationClassDescriptor::MoreRows);
	}
};

/** A control asks for an edit. The owner decides if the published value changes. */
UCLASS(NotBlueprintable, Hidden)
class UFolioRangeTestModel : public UFolioTestViewModel
{
	GENERATED_BODY()

public:
	UPROPERTY(BlueprintReadOnly, Category = "Folio")
	float FineLevel = 0.9f;

	TArray<float> Requests;
	TFunction<void(float)> OnRequest;

	UFUNCTION(BlueprintCallable, Category = "Folio")
	void RequestLevel(float Proposed)
	{
		Requests.Add(Proposed);
		if (OnRequest)
		{
			OnRequest(Proposed);
		}
	}
};

UCLASS(NotBlueprintable, Hidden)
class UFolioUnregisteredRangeTestModel : public UFolioRangeTestModel
{
	GENERATED_BODY()
};

/** A struct inside a row, for the test that reaches into one. */
USTRUCT(BlueprintType)
struct FFolioTestGlyph
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Folio")
	FString Cap;
};

/** A row of a bound array, for the tests that iterate one. */
USTRUCT(BlueprintType)
struct FFolioTestRow
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Folio")
	FString Name;

	UPROPERTY(EditAnywhere, Category = "Folio")
	float Health = 0.0f;

	UPROPERTY(EditAnywhere, Category = "Folio")
	FFolioTestGlyph Glyph;

	/** A list inside the row, for the test that iterates one inside another. */
	UPROPERTY(EditAnywhere, Category = "Folio")
	TArray<FFolioTestGlyph> Slots;

	UPROPERTY(EditAnywhere, Category = "Folio")
	TArray<FString> Tags;
};

/**
 * The same two fields on an object that announces nothing.
 *
 * Any UObject is bindable, and most of what a game already has - a game state, a settings object -
 * is this rather than a view model. Polling is the only way its changes are seen.
 */
UCLASS(NotBlueprintable, Hidden)
class UFolioTestPlainModel : public UObject
{
	GENERATED_BODY()

public:
	UPROPERTY(BlueprintReadWrite, Category = "Folio")
	int32 Score = 0;

	UPROPERTY(BlueprintReadWrite, Category = "Folio")
	FString PlayerName;

	UPROPERTY(BlueprintReadWrite, Category = "Folio")
	TArray<FFolioTestRow> Party;

	UPROPERTY(BlueprintReadWrite, Category = "Folio")
	TArray<FString> Tags;

	/** A localised string, which is what most of a game's user-visible text actually is. */
	UPROPERTY(BlueprintReadWrite, Category = "Folio")
	FText Title;

	/** Nothing can bind a map, and the mount is expected to say so rather than fail. */
	UPROPERTY(BlueprintReadWrite, Category = "Folio")
	TMap<FString, int32> Unbindable;
};

#endif
