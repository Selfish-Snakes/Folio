#pragma once

#include "FieldNotificationDeclaration.h"
#include "FieldNotificationDelegate.h"
#include "INotifyFieldValueChanged.h"
#include "UObject/Object.h"

#include "FolioHostTestSource.generated.h"

UCLASS(NotBlueprintable, Hidden)
class UFolioPolledTestSource : public UObject
{
	GENERATED_BODY()

public:
	UPROPERTY(BlueprintReadOnly, Category = "Folio")
	int32 Score = 0;

	int32 Clicks = 0;
	int32 Drags = 0;
	FSimpleDelegate OnAction;

	UFUNCTION(BlueprintCallable, Category = "Folio")
	void RequestAction()
	{
		++Clicks;
		OnAction.ExecuteIfBound();
	}

	UFUNCTION(BlueprintCallable, Category = "Folio")
	void RequestDrag() { ++Drags; }
};

/** Notifying UObject so a host can be tested without the ModelViewViewModel plugin. */
UCLASS(NotBlueprintable, Hidden)
class UFolioHostTestSource : public UFolioPolledTestSource, public INotifyFieldValueChanged
{
	GENERATED_BODY()

public:
	int32 TotalSubscriptions = 0;
	int32 ListenerCount() const { return Notifications.GetView().Num(); }

	void SetScore(const int32 Value)
	{
		Score = Value;
		BroadcastFieldValueChanged(FFieldNotificationClassDescriptor::Score);
	}

	UE_FIELD_NOTIFICATION_DECLARE_CLASS_DESCRIPTOR_BASE_BEGIN()
		UE_FIELD_NOTIFICATION_DECLARE_ENUM_FIELD_BEGIN(Score)
		UE_FIELD_NOTIFICATION_DECLARE_ENUM_FIELD_END()
		UE_FIELD_NOTIFICATION_DECLARE_FIELD(Score, )
	UE_FIELD_NOTIFICATION_DECLARE_CLASS_DESCRIPTOR_BASE_END()

	virtual FDelegateHandle AddFieldValueChangedDelegate(const UE::FieldNotification::FFieldId Field,
		FFieldValueChangedDelegate Delegate) override
	{
		++TotalSubscriptions;
		return Notifications.Add(this, Field, MoveTemp(Delegate));
	}

	virtual bool RemoveFieldValueChangedDelegate(const UE::FieldNotification::FFieldId Field, const FDelegateHandle Handle) override
	{
		return Notifications.RemoveFrom(this, Field, Handle).bRemoved;
	}

	virtual int32 RemoveAllFieldValueChangedDelegates(const FDelegateUserObjectConst User) override
	{
		return Notifications.RemoveAll(this, User).RemoveCount;
	}

	virtual int32 RemoveAllFieldValueChangedDelegates(const UE::FieldNotification::FFieldId Field,
		const FDelegateUserObjectConst User) override
	{
		return Notifications.RemoveAll(this, Field, User).RemoveCount;
	}

	virtual void BroadcastFieldValueChanged(const UE::FieldNotification::FFieldId Field) override
	{
		Notifications.Broadcast(this, Field);
	}

private:
	UE::FieldNotification::FFieldMulticastDelegate Notifications;
};

UCLASS(NotBlueprintable, Hidden)
class UFolioGetterTestSource : public UFolioHostTestSource
{
	GENERATED_BODY()

public:
	mutable int32 GetterCalls = 0;

	UFUNCTION(BlueprintPure, Category = "Folio")
	int32 GetScore() const
	{
		++GetterCalls;
		return Score;
	}
};
