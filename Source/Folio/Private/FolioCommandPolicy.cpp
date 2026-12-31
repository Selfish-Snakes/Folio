#include "FolioCommandPolicy.h"

#include "FolioControlledInvocation.h"
#include "UObject/ObjectKey.h"
#include "UObject/StructOnScope.h"
#include "UObject/UnrealType.h"

namespace
{
	// The module owns descriptions, never classes or instances. A reinstanced Blueprint cannot
	// inherit a grant through a recycled address.
	struct FRegisteredClass
	{
		TArray<FFolioCommand> Commands;
		FFolioCommandPolicy::FRowIdentity RowIdentity;
	};
	using FClassCommands = TMap<TObjectKey<const UClass>, FRegisteredClass>;

	FClassCommands& CommandsByClass()
	{
		static FClassCommands Commands;
		return Commands;
	}

	const UEnum* ParameterEnum(const FProperty& Property)
	{
		if (const auto* Enum = CastField<FEnumProperty>(&Property))
		{
			return Enum->GetEnum();
		}
		if (const auto* Byte = CastField<FByteProperty>(&Property))
		{
			return Byte->Enum;
		}
		return nullptr;
	}

	bool DescribeCommand(const UClass& Class, const FFolioCommandDeclaration& Declaration, FFolioCommand& Out)
	{
		const UFunction* Function = Class.FindFunctionByName(Declaration.Method);
		if (!Function || !Function->HasAnyFunctionFlags(FUNC_BlueprintCallable)
			|| Function->HasAnyFunctionFlags(FUNC_Static | FUNC_Delegate | FUNC_Net) || Function->GetReturnProperty())
		{
			return false;
		}

		Out.Method = Function->GetFName();
		int32 EnumCount = 0;
		for (TFieldIterator<FProperty> It(Function); It && It->HasAnyPropertyFlags(CPF_Parm); ++It)
		{
			if (It->HasAnyPropertyFlags(CPF_OutParm | CPF_ReferenceParm) && !It->HasAnyPropertyFlags(CPF_ConstParm))
			{
				return false;
			}
			auto& Parameter = Out.Parameters.AddDefaulted_GetRef();
			Parameter.Name = It->GetFName();
			if (const UEnum* Enum = ParameterEnum(**It))
			{
				const auto* Symbols = Declaration.EnumSymbols.Find(Parameter.Name);
				if (!Symbols || Symbols->IsEmpty())
				{
					return false;
				}
				for (const auto& [Token, Ordinal] : *Symbols)
				{
					if (Token.IsEmpty() || Token.IsNumeric() || !Enum->IsValidEnumValue(Ordinal))
					{
						return false;
					}
				}
				++EnumCount;
				Parameter.Symbols = *Symbols;
				Parameter.Type = TEXT("enum");
			}
			else if (It->IsA<FBoolProperty>()) { Parameter.Type = TEXT("bool"); }
			else if (It->IsA<FIntProperty>()) { Parameter.Type = TEXT("int"); }
			else if (It->IsA<FFloatProperty>()) { Parameter.Type = TEXT("float"); }
			else if (It->IsA<FStrProperty>()) { Parameter.Type = TEXT("string"); }
			else if (It->IsA<FNameProperty>()) { Parameter.Type = TEXT("name"); }
			else { return false; }
		}
		return EnumCount == Declaration.EnumSymbols.Num();
	}

	bool ReadNumber(const Rml::Variant& Value, double& Result)
	{
		using V = Rml::Variant;
		switch (Value.GetType())
		{
		case V::BYTE:
		case V::FLOAT:
		case V::DOUBLE:
		case V::INT:
		case V::UINT:
		case V::INT64:
			return Value.GetInto(Result) && FMath::IsFinite(Result);
		case V::UINT64: // Reserved for a repeated object's occurrence. Never pass it to a parent command.
			return false;
		default:
			return false;
		}
	}

	// RmlUi's Get<T>() performs permissive conversions. Check the original type before
	// assigning any slot. A partially filled frame is discarded without invoking user code.
	bool SetArgument(const FProperty& Property, void* Frame, const FFolioCommandParameter& Parameter,
		const Rml::Variant& Value)
	{
		using V = Rml::Variant;
		void* Slot = Property.ContainerPtrToValuePtr<void>(Frame);
		if (const auto* Bool = CastField<FBoolProperty>(&Property))
		{
			if (Value.GetType() != V::BOOL) { return false; }
			Bool->SetPropertyValue(Slot, Value.GetReference<bool>());
			return true;
		}
		if (const auto* Integer = CastField<FIntProperty>(&Property))
		{
			double Number;
			if (!ReadNumber(Value, Number) || Number < MIN_int32 || Number > MAX_int32
				|| FMath::TruncToDouble(Number) != Number)
			{
				return false;
			}
			Integer->SetPropertyValue(Slot, static_cast<int32>(Number));
			return true;
		}
		if (const auto* Float = CastField<FFloatProperty>(&Property))
		{
			double Number;
			if (!ReadNumber(Value, Number) || FMath::Abs(Number) > MAX_flt)
			{
				return false;
			}
			const float Converted = static_cast<float>(Number);
			if (Number != 0.0 && Converted == 0.f) { return false; }
			Float->SetPropertyValue(Slot, Converted);
			return true;
		}
		if (Value.GetType() != V::STRING) { return false; }
		const auto& Bytes = Value.GetReference<Rml::String>();
		if (Bytes.find('\0') != Rml::String::npos) { return false; }
		const FString Text = Folio::ToFString(Bytes);
		if (const auto* String = CastField<FStrProperty>(&Property))
		{
			String->SetPropertyValue(Slot, Text);
			return true;
		}
		if (const auto* Name = CastField<FNameProperty>(&Property))
		{
			if (Text.Len() >= NAME_SIZE) { return false; }
			Name->SetPropertyValue(Slot, FName(*Text));
			return true;
		}
		for (const auto& [Token, Ordinal] : Parameter.Symbols)
		{
			if (Token.Equals(Text, ESearchCase::CaseSensitive))
			{
				if (const auto* Enum = CastField<FEnumProperty>(&Property))
				{
					Enum->GetUnderlyingProperty()->SetIntPropertyValue(Slot, static_cast<uint64>(Ordinal));
					return true;
				}
				if (const auto* Byte = CastField<FByteProperty>(&Property))
				{
					Byte->SetPropertyValue(Slot, static_cast<uint8>(Ordinal));
					return true;
				}
			}
		}
		return false;
	}
}

bool FFolioCommandPolicy::Register(UClass* Class, TArray<FFolioCommandDeclaration> Declarations, FRowIdentity RowIdentity)
{
	check(IsInGameThread());
	if (!Class) { return false; }
	auto& Registration = CommandsByClass().FindOrAdd(Class);
	Registration.RowIdentity = MoveTemp(RowIdentity);
	auto& Commands = Registration.Commands;
	Commands.Reset(Declarations.Num());
	for (const auto& Declaration : Declarations)
	{
		if (Find(Class, Declaration.Method) || !DescribeCommand(*Class, Declaration, Commands.AddDefaulted_GetRef()))
		{
			Commands.Reset();
			return false;
		}
	}
	return true;
}

TOptional<FString> FFolioCommandPolicy::GetRowIdentity(const UObject& Row)
{
	check(IsInGameThread());
	const auto* Entry = CommandsByClass().Find(Row.GetClass());
	if (!Entry) { return {}; }
	if (!Entry->RowIdentity) { return FString(); }
	FString Key = Entry->RowIdentity(Row);
	if (Key.IsEmpty()) { return {}; }
	return Key;
}

void FFolioCommandPolicy::Unregister(UClass* Class)
{
	check(IsInGameThread());
	CommandsByClass().Remove(Class);
}

bool FFolioCommandPolicy::IsControlled(const UClass* Class)
{
	for (const UClass* Current = Class; Current; Current = Current->GetSuperClass())
	{
		if (CommandsByClass().Contains(Current)) { return true; }
	}
	return false;
}

const TArray<FFolioCommand>& FFolioCommandPolicy::GetCommands(const UClass* Class)
{
	static const TArray<FFolioCommand> Empty;
	const auto* Commands = CommandsByClass().Find(Class);
	return Commands ? Commands->Commands : Empty;
}

const FFolioCommand* FFolioCommandPolicy::Find(const UClass* Class, const FName Method)
{
	return GetCommands(Class).FindByPredicate([Method](const auto& Command) { return Command.Method == Method; });
}

bool Folio::InvokeControlled(UObject* Object, UFunction* Function, const Rml::VariantList& Arguments)
{
	check(IsInGameThread());
	if (!IsValid(Object) || !IsValid(Function) || Object->FindFunction(Function->GetFName()) != Function)
	{
		return false;
	}

	const FFolioCommand* Command = FFolioCommandPolicy::Find(Object->GetClass(), Function->GetFName());
	if (!Command || Arguments.size() != static_cast<size_t>(Command->Parameters.Num())
		|| Function->NumParms != Command->Parameters.Num())
	{
		return false;
	}

	FStructOnScope Frame(Function);
	int32 Index = 0;
	for (TFieldIterator<FProperty> It(Function); It && It->HasAnyPropertyFlags(CPF_Parm); ++It, ++Index)
	{
		if (!SetArgument(**It, Frame.GetStructMemory(), Command->Parameters[Index], Arguments[Index]))
		{
			return false;
		}
	}
	Object->ProcessEvent(Function, Frame.GetStructMemory());
	return true;
}
