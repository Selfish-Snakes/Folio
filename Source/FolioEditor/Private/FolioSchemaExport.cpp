#include "FolioSchemaExport.h"

#include "FolioCommandPolicy.h"
#include "FolioDocumentPath.h"
#include "FolioModule.h"

#include "Dom/JsonObject.h"
#include "Framework/Notifications/NotificationManager.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "Logging/MessageLog.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Policies/PrettyJsonPrintPolicy.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "UObject/EnumProperty.h"
#include "UObject/TextProperty.h"
#include "UObject/UnrealType.h"
#include "Widgets/Notifications/SNotificationList.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "Tests/FolioSchemaTestSource.h"
#endif

#define LOCTEXT_NAMESPACE "Folio"

namespace
{
	/** The enum behind a property, whether it is declared as an enum class or as a byte. */
	const UEnum* EnumOf(const FProperty& Property)
	{
		if (const FEnumProperty* Enum = CastField<FEnumProperty>(&Property))
		{
			return Enum->GetEnum();
		}
		if (const FByteProperty* Byte = CastField<FByteProperty>(&Property))
		{
			return Byte->Enum;
		}
		return nullptr;
	}

	/** A schema's name for a scalar property's type, or empty for one that is not a scalar. */
	FString ScalarType(const FProperty& Property)
	{
		if (Property.IsA<FBoolProperty>())
		{
			return TEXT("bool");
		}
		if (EnumOf(Property))
		{
			return TEXT("enum");
		}
		if (const FNumericProperty* Numeric = CastField<FNumericProperty>(&Property))
		{
			return Numeric->IsFloatingPoint() ? TEXT("float") : TEXT("int");
		}
		if (Property.IsA<FTextProperty>())
		{
			return TEXT("text");
		}
		if (Property.IsA<FNameProperty>())
		{
			return TEXT("name");
		}
		if (Property.IsA<FStrProperty>())
		{
			return TEXT("string");
		}
		return FString();
	}

	/** Describes one scalar property. Anything Folio would bind as its exported text is a string. */
	TSharedRef<FJsonObject> DescribeScalar(const FProperty& Property)
	{
		TSharedRef<FJsonObject> Field = MakeShared<FJsonObject>();

		const FString Type = ScalarType(Property);
		Field->SetStringField(TEXT("type"), Type.IsEmpty() ? TEXT("string") : Type);

		if (const UEnum* Enum = EnumOf(Property))
		{
			Field->SetStringField(TEXT("enum"), Enum->CppType.IsEmpty() ? Enum->GetName() : Enum->CppType);
		}

		const FString Tooltip = Property.GetMetaData(TEXT("ToolTip"));
		if (!Tooltip.IsEmpty())
		{
			Field->SetStringField(TEXT("doc"), Tooltip.Replace(TEXT("\n"), TEXT(" ")));
		}

		return Field;
	}

	/** The same test Folio applies when it mounts an object: what a view model marks as published. */
	bool IsPublished(const FProperty& Property)
	{
		return Property.HasAnyPropertyFlags(CPF_BlueprintVisible | CPF_Edit)
			&& !Property.IsA<FMapProperty>() && !Property.IsA<FSetProperty>();
	}

	struct FSchemaRows
	{
		TSharedRef<FJsonObject> Structs = MakeShared<FJsonObject>();
		TSharedRef<FJsonObject> Objects = MakeShared<FJsonObject>();

		TSharedRef<FJsonObject> DescribeArray(const FArrayProperty& Array, const UClass* ControlledRoot = nullptr)
		{
			TSharedRef<FJsonObject> Field = MakeShared<FJsonObject>();
			Field->SetStringField(TEXT("type"), TEXT("array"));

			if (const FStructProperty* Inner = CastField<FStructProperty>(Array.Inner))
			{
				const FString Name = Inner->Struct->GetStructCPPName();
				Field->SetStringField(TEXT("of"), Name);
				DescribeMembers(*Inner->Struct, Name, *Structs);
			}
			else if (const FObjectProperty* Object = CastField<FObjectProperty>(Array.Inner))
			{
				const UClass& Class = *Object->PropertyClass;
				const FString Name = Class.GetPrefixCPP() + Class.GetName();
				Field->SetStringField(TEXT("of"), Name);
				DescribeMembers(Class, Name, *Objects);
				if (ControlledRoot)
				{
					DescribeRowCommands(*ControlledRoot, Class, *Objects->GetObjectField(Name));
				}
			}
			else
			{
				const FString Type = ScalarType(*Array.Inner);
				Field->SetStringField(TEXT("of"), Type.IsEmpty() ? TEXT("string") : Type);
			}
			return Field;
		}

		void DescribeMembers(const UStruct& Type, const FString& Name, FJsonObject& Types)
		{
			if (Types.HasField(Name))
			{
				return;
			}
			// Register first because a row may itself contain a list of the same type.
			TSharedRef<FJsonObject> Row = MakeShared<FJsonObject>();
			Types.SetObjectField(Name, Row);
			TSharedRef<FJsonObject> Fields = MakeShared<FJsonObject>();
			const bool bObject = Type.IsA<UClass>();
			for (TFieldIterator<FProperty> It(&Type); It; ++It)
			{
				if (bObject && !IsPublished(**It))
				{
					continue;
				}
				if (const FArrayProperty* Array = CastField<FArrayProperty>(*It))
				{
					if (Array->Inner && !Array->Inner->IsA<FArrayProperty>() && !Array->Inner->IsA<FMapProperty>()
						&& !Array->Inner->IsA<FSetProperty>())
					{
						Fields->SetObjectField(It->GetName(), DescribeArray(*Array));
					}
				}
				else if (!It->IsA<FMapProperty>() && !It->IsA<FSetProperty>())
				{
					Fields->SetObjectField(It->GetName(), DescribeScalar(**It));
				}
			}
			Row->SetObjectField(TEXT("fields"), Fields);
		}

		static void DescribeRowCommands(const UClass& Root, const UClass& Class, FJsonObject& Row)
		{
			TArray<FName> Methods;
			for (const FFolioCommand& Command : FFolioCommandPolicy::GetCommands(&Class))
			{
				if (Command.Parameters.IsEmpty() && !FFolioCommandPolicy::Find(&Root, Command.Method))
				{
					Methods.Add(Command.Method);
				}
			}
			if (Methods.IsEmpty())
			{
				return;
			}
			Methods.Sort(FNameLexicalLess());
			TSharedRef<FJsonObject> Commands = MakeShared<FJsonObject>();
			for (FName Method : Methods)
			{
				Commands->SetArrayField(Method.ToString(), TArray<TSharedPtr<FJsonValue>>{});
			}
			Row.SetObjectField(TEXT("commands"), Commands);
		}
	};

	/** A command's parameter as the schema writes it, or empty when a document could not pass it. */
	FString DescribeParameter(const FProperty& Property)
	{
		if (Property.HasAnyPropertyFlags(CPF_OutParm) && !Property.HasAnyPropertyFlags(CPF_ConstParm))
		{
			return FString();
		}

		FString Type;
		if (Property.IsA<FBoolProperty>())
		{
			Type = TEXT("bool");
		}
		else if (const FNumericProperty* Numeric = CastField<FNumericProperty>(&Property))
		{
			Type = Numeric->IsFloatingPoint() ? TEXT("float") : TEXT("int");
		}
		else if (Property.IsA<FStrProperty>())
		{
			Type = TEXT("string");
		}
		else if (Property.IsA<FNameProperty>())
		{
			Type = TEXT("name");
		}

		return Type.IsEmpty() ? FString() : Type + TEXT(" ") + Property.GetName();
	}

	TSharedPtr<FJsonObject> LoadJson(const FString& Path)
	{
		FString Text;
		TSharedPtr<FJsonObject> Parsed;
		if (FFileHelper::LoadFileToString(Text, *Path))
		{
			FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Parsed);
		}
		return Parsed;
	}

	/** Studio uses the JSON value as-is. Reuse a sample only if its kind matches the field. */
	bool IsCompatibleSample(const TSharedPtr<FJsonValue>& Sample, const FString& Type)
	{
		if (!Sample.IsValid())
		{
			return false;
		}
		if (Type == TEXT("bool"))
		{
			return Sample->Type == EJson::Boolean;
		}
		if (Type == TEXT("float"))
		{
			return Sample->Type == EJson::Number;
		}
		if (Type == TEXT("int") || Type == TEXT("enum"))
		{
			return Sample->Type == EJson::Number && FMath::TruncToDouble(Sample->AsNumber()) == Sample->AsNumber();
		}
		return Type == TEXT("array") ? Sample->Type == EJson::Array : Sample->Type == EJson::String;
	}

	void DescribeOrdinaryCommands(const UClass& Class, FJsonObject& Commands)
	{
		for (TFieldIterator<UFunction> It(&Class); It; ++It)
		{
			const UFunction* Function = *It;
			// What Folio binds as a command: callable, returning nothing, taking only what a document can pass.
			if (!Function->HasAnyFunctionFlags(FUNC_BlueprintCallable) || Function->GetReturnProperty()
				|| Function->GetOwnerClass() == UObject::StaticClass())
			{
				continue;
			}

			TArray<TSharedPtr<FJsonValue>> Parameters;
			bool bCallable = true;
			for (TFieldIterator<FProperty> Parameter(Function); Parameter && Parameter->HasAnyPropertyFlags(CPF_Parm); ++Parameter)
			{
				const FString Described = DescribeParameter(**Parameter);
				if (Described.IsEmpty())
				{
					bCallable = false;
					break;
				}
				Parameters.Add(MakeShared<FJsonValueString>(Described));
			}

			if (bCallable)
			{
				Commands.SetArrayField(Function->GetName(), Parameters);
			}
		}
	}

	void DescribeControlledCommands(const UClass& Class, FJsonObject& Commands, FJsonObject& Schema)
	{
		Schema.SetBoolField(TEXT("restricted"), true);
		TSharedRef<FJsonObject> Tokens = MakeShared<FJsonObject>();
		TArray<const FFolioCommand*> Registered;
		for (const FFolioCommand& Command : FFolioCommandPolicy::GetCommands(&Class))
		{
			Registered.Add(&Command);
		}
		Registered.Sort([](const FFolioCommand& A, const FFolioCommand& B) { return A.Method.LexicalLess(B.Method); });

		for (const FFolioCommand* Command : Registered)
		{
			const FString Method = Command->Method.ToString();
			TArray<TSharedPtr<FJsonValue>> Parameters;
			TSharedRef<FJsonObject> EnumParameters = MakeShared<FJsonObject>();
			for (const FFolioCommandParameter& Parameter : Command->Parameters)
			{
				const FString Name = Parameter.Name.ToString();
				Parameters.Add(MakeShared<FJsonValueString>(Parameter.Type + TEXT(" ") + Name));
				if (!Parameter.Symbols.IsEmpty())
				{
					TArray<FString> Names;
					Parameter.Symbols.GenerateKeyArray(Names);
					Names.Sort();
					TArray<TSharedPtr<FJsonValue>> Values;
					for (const FString& Symbol : Names)
					{
						Values.Add(MakeShared<FJsonValueString>(Symbol));
					}
					EnumParameters->SetArrayField(Name, Values);
				}
			}
			Commands.SetArrayField(Method, Parameters);
			if (!EnumParameters->Values.IsEmpty())
			{
				Tokens->SetObjectField(Method, EnumParameters);
			}
		}
		if (!Tokens->Values.IsEmpty())
		{
			Schema.SetObjectField(TEXT("enumTokens"), Tokens);
		}
	}

	TSharedRef<FJsonObject> DescribeClass(const FString& ModelName, const UClass& Class, const FString& UiRoot,
		const TSharedPtr<FJsonObject>& Previous, const bool bControlledBinding = false)
	{
		const bool bControlled = bControlledBinding || FFolioCommandPolicy::IsControlled(&Class);
		TSharedRef<FJsonObject> Schema = MakeShared<FJsonObject>();
		Schema->SetStringField(TEXT("model"), ModelName);
		Schema->SetStringField(TEXT("class"), Class.GetPrefixCPP() + Class.GetName());
		Schema->SetStringField(TEXT("source"), TEXT("reflected"));

		// The documents a schema is checked against are Studio's to record, so they are carried over.
		const TArray<TSharedPtr<FJsonValue>>* Documents = nullptr;
		if (Previous.IsValid() && Previous->TryGetArrayField(TEXT("documents"), Documents))
		{
			Schema->SetArrayField(TEXT("documents"), *Documents);
		}

		// A sample is the one thing the class cannot say. One already chosen is kept, and failing that
		// the value the model's mock has been previewing with.
		const TSharedPtr<FJsonObject>* PreviousFields = nullptr;
		if (Previous.IsValid())
		{
			Previous->TryGetObjectField(TEXT("fields"), PreviousFields);
		}
		const TSharedPtr<FJsonObject> Mock = LoadJson(UiRoot / TEXT("mock") / (ModelName + TEXT(".json")));

		FSchemaRows Rows;
		TSharedRef<FJsonObject> Fields = MakeShared<FJsonObject>();

		for (const FProperty* Property = Class.PropertyLink; Property; Property = Property->PropertyLinkNext)
		{
			if (!IsPublished(*Property))
			{
				continue;
			}

			TSharedPtr<FJsonObject> Field;
			if (const FArrayProperty* Array = CastField<FArrayProperty>(Property))
			{
				Field = Rows.DescribeArray(*Array, bControlled ? &Class : nullptr);
			}
			else
			{
				Field = DescribeScalar(*Property);
			}

			if (!bControlled && !Property->HasAnyPropertyFlags(CPF_BlueprintReadOnly | CPF_EditConst))
			{
				Field->SetBoolField(TEXT("writable"), true);
			}

			const TSharedPtr<FJsonObject>* PreviousField = nullptr;
			TSharedPtr<FJsonValue> Sample;
			if (PreviousFields && (*PreviousFields)->TryGetObjectField(Property->GetName(), PreviousField))
			{
				Sample = (*PreviousField)->TryGetField(TEXT("sample"));
			}
			const FString Type = Field->GetStringField(TEXT("type"));
			if (!IsCompatibleSample(Sample, Type) && Mock.IsValid())
			{
				Sample = Mock->TryGetField(Property->GetName());
			}
			if (IsCompatibleSample(Sample, Type))
			{
				Field->SetField(TEXT("sample"), Sample);
			}

			Fields->SetObjectField(Property->GetName(), Field);
		}

		TSharedRef<FJsonObject> Commands = MakeShared<FJsonObject>();
		if (bControlled)
		{
			DescribeControlledCommands(Class, *Commands, *Schema);
		}
		else
		{
			DescribeOrdinaryCommands(Class, *Commands);
		}

		if (!Rows.Structs->Values.IsEmpty())
		{
			Schema->SetObjectField(TEXT("structs"), Rows.Structs);
		}
		if (!Rows.Objects->Values.IsEmpty())
		{
			Schema->SetObjectField(TEXT("objects"), Rows.Objects);
		}
		Schema->SetObjectField(TEXT("fields"), Fields);
		if (Commands->Values.Num() > 0)
		{
			Schema->SetObjectField(TEXT("commands"), Commands);
		}

		return Schema;
	}

	void NotifyExport(const FText& Message, const bool bSucceeded)
	{
		FNotificationInfo Info(Message);
		Info.ExpireDuration = 6.0f;
		const TSharedPtr<SNotificationItem> Item = FSlateNotificationManager::Get().AddNotification(Info);
		if (Item.IsValid())
		{
			Item->SetCompletionState(bSucceeded ? SNotificationItem::CS_Success : SNotificationItem::CS_Fail);
		}
	}
}

bool FolioSchemaExport::HasBoundViewModels()
{
	return FFolioModule::IsAvailable() && FFolioModule::Get().GetBoundViewModels().Num() > 0;
}

void FolioSchemaExport::ExportViewModelSchemas()
{
	const FFolioModule& Module = FFolioModule::Get();
	const FString UiRoot = Module.GetUiRoot();
	const FString Directory = UiRoot / TEXT("schema");
	FMessageLog Log(FolioMessageLogName);

	int32 Written = 0;
	for (const auto& [ModelName, BoundClass] : Module.GetBoundViewModels())
	{
		const UClass* Class = BoundClass.Get();
		if (!Class)
		{
			continue;
		}

		const FString Path = Directory / (ModelName + TEXT(".json"));
		const TSharedRef<FJsonObject> Schema = DescribeClass(ModelName, *Class, UiRoot, LoadJson(Path), Module.IsViewModelControlled(ModelName));

		FString Text;
		const TSharedRef<TJsonWriter<TCHAR, TPrettyJsonPrintPolicy<TCHAR>>> Writer =
			TJsonWriterFactory<TCHAR, TPrettyJsonPrintPolicy<TCHAR>>::Create(&Text);
		FJsonSerializer::Serialize(Schema, Writer);
		Text += TEXT("\n");

		if (FFileHelper::SaveStringToFile(Text, *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
		{
			++Written;
			Log.Info(FText::Format(LOCTEXT("SchemaWritten", "Wrote the '{0}' schema from {1} to {2}."),
				FText::FromString(ModelName), FText::FromString(Class->GetPrefixCPP() + Class->GetName()),
				FText::FromString(Path)));
		}
		else
		{
			Log.Error(FText::Format(LOCTEXT("SchemaFailed", "Could not write '{0}'."), FText::FromString(Path)));
		}
	}

	NotifyExport(FText::Format(LOCTEXT("SchemasExported", "Wrote {0} view model {0}|plural(one=schema,other=schemas) to UI/schema."),
		FText::AsNumber(Written)), Written > 0);
}

// The same export as the toolbar entry, for a script or a commandlet that has no toolbar to click.
static FAutoConsoleCommand GFolioExportViewModelSchemas(
	TEXT("folio.ExportViewModelSchemas"),
	TEXT("Writes UI/schema/<model>.json for every class bound as a view model this session."),
	FConsoleCommandDelegate::CreateStatic(&FolioSchemaExport::ExportViewModelSchemas));

#undef LOCTEXT_NAMESPACE

#if WITH_DEV_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFolioSchemaObjectRows, "Folio.Schema.ObjectRowsPublishOnlyExactParameterlessCommands",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFolioSchemaObjectRows::RunTest(const FString&)
{
	UClass* RowClass = UFolioSchemaTestSource::StaticClass();
	UClass* Collection = UFolioSchemaTestCollection::StaticClass();
	const FString Root = FPaths::ProjectSavedDir() / TEXT("Automation") / FGuid::NewGuid().ToString();
	ON_SCOPE_EXIT
	{
		FFolioCommandPolicy::Unregister(Collection);
		FFolioCommandPolicy::Unregister(RowClass);
	};
	if (!TestTrue(TEXT("[Setup] Select a row method and one with an argument"), FFolioCommandPolicy::Register(RowClass,
		{{GET_FUNCTION_NAME_CHECKED(UFolioSchemaTestSource, Choose), {}}, {GET_FUNCTION_NAME_CHECKED(UFolioSchemaTestSource, SetPage), {}}})))
	{
		return false;
	}

	const auto Schema = DescribeClass(TEXT("menu"), *Collection, Root, nullptr, true);
	const auto Fields = Schema->GetObjectField(TEXT("fields"));
	TestEqual(TEXT("[Scalar] Type retained"), Fields->GetObjectField(TEXT("Counts"))->GetStringField(TEXT("of")), TEXT("int"));
	TestTrue(TEXT("[Struct] Existing description retained"),
		Schema->GetObjectField(TEXT("structs"))->HasField(Fields->GetObjectField(TEXT("Positions"))->GetStringField(TEXT("of"))));
	const FString RowName = Fields->GetObjectField(TEXT("Entries"))->GetStringField(TEXT("of"));
	TestEqual(TEXT("[Object] Declared row type"), RowName, TEXT("UFolioSchemaTestSource"));
	const TSharedPtr<FJsonObject>* Objects = nullptr;
	if (!TestTrue(TEXT("[Object] Object descriptions"), Schema->TryGetObjectField(TEXT("objects"), Objects)))
	{
		return false;
	}
	const auto Row = (*Objects)->GetObjectField(RowName);
	const auto Members = Row->GetObjectField(TEXT("fields"));
	TestTrue(TEXT("[Object] Own and inherited fields"), Members->HasField(TEXT("Label")) && Members->HasField(TEXT("Page")));
	TestFalse(TEXT("[Object] No internal fields or writes"), Members->HasField(TEXT("PrivateValue")) || Members->GetObjectField(TEXT("Page"))->HasField(TEXT("writable")));
	const auto Commands = Row->GetObjectField(TEXT("commands"));
	TestEqual(TEXT("[Row] No unregistered or parameterized methods"), Commands->Values.Num(), 1);
	TestFalse(TEXT("[Row] No automatic discovery of unregistered methods"),
		Commands->HasField(GET_FUNCTION_NAME_CHECKED(UFolioSchemaTestSource, ResetPage).ToString()));
	TestTrue(TEXT("[Row] No method arguments"), Commands->GetArrayField(TEXT("Choose")).IsEmpty());
	TestFalse(TEXT("[Root] No forwarding"), Schema->HasField(TEXT("commands")));
	TestFalse(TEXT("[Child] No inherited grant"), (*Objects)->GetObjectField(TEXT("UFolioSchemaTestChild"))->HasField(TEXT("commands")));

	const auto Ordinary = DescribeClass(TEXT("menu"), *Collection, Root, nullptr);
	TestFalse(TEXT("[Ordinary] No row commands on an uncontrolled root"), Ordinary->GetObjectField(TEXT("objects"))->GetObjectField(RowName)->HasField(TEXT("commands")));
	FFolioCommandPolicy::Register(Collection, {{GET_FUNCTION_NAME_CHECKED(UFolioSchemaTestCollection, Choose), {}}});
	const auto Collision = DescribeClass(TEXT("menu"), *Collection, Root, Schema);
	TestTrue(TEXT("[Collision] Parent command wins"), Collision->GetObjectField(TEXT("commands"))->HasField(TEXT("Choose")));
	TestFalse(TEXT("[Collision] No row overload"), Collision->GetObjectField(TEXT("objects"))->GetObjectField(RowName)->HasField(TEXT("commands")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFolioSchemaControlledCommands, "Folio.Schema.ControlledCommandsMatchRuntime",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFolioSchemaControlledCommands::RunTest(const FString&)
{
	UClass* Source = UFolioSchemaTestSource::StaticClass();
	const FString Root = FPaths::ProjectSavedDir() / TEXT("Automation") / FGuid::NewGuid().ToString();
	const auto Ordinary = DescribeClass(TEXT("menu"), *Source, Root, nullptr);
	TestFalse(TEXT("[Ordinary] No restrictions"), Ordinary->HasField(TEXT("restricted")));
	TestTrue(TEXT("[Ordinary] A mutable property allows writeback"),
		Ordinary->GetObjectField(TEXT("fields"))->GetObjectField(TEXT("Page"))->HasField(TEXT("writable")));
	TestTrue(TEXT("[Ordinary] Callable setters are discovered"), Ordinary->GetObjectField(TEXT("commands"))->HasField(TEXT("SetPage")));

	const auto Explicit = DescribeClass(TEXT("menu"), *Source, Root, Ordinary, true);
	TestTrue(TEXT("[Explicit] Controlled even without a registration"), Explicit->GetBoolField(TEXT("restricted")));
	TestFalse(TEXT("[Explicit] No callable fallback"), Explicit->HasField(TEXT("commands")));
	TestFalse(TEXT("[Explicit] No mutable fallback"), Explicit->GetObjectField(TEXT("fields"))->GetObjectField(TEXT("Page"))->HasField(TEXT("writable")));

	FFolioCommandDeclaration Action{GET_FUNCTION_NAME_CHECKED(UFolioSchemaTestSource, Sort), {}};
	Action.EnumSymbols.Add(TEXT("Order"), {{TEXT("Weight"), 5}, {TEXT("Name"), 2}});
	ON_SCOPE_EXIT { FFolioCommandPolicy::Unregister(Source); };
	if (!TestTrue(TEXT("[Setup] Register one typed command"), FFolioCommandPolicy::Register(Source, {Action})))
	{
		return false;
	}

	const auto Schema = DescribeClass(TEXT("menu"), *Source, Root, Ordinary);
	TestTrue(TEXT("[Restricted] Control flag"), Schema->HasField(TEXT("restricted")) && Schema->GetBoolField(TEXT("restricted")));
	TestFalse(TEXT("[Restricted] No writeback"), Schema->GetObjectField(TEXT("fields"))->GetObjectField(TEXT("Page"))->HasField(TEXT("writable")));
	const TSharedPtr<FJsonObject>* Commands = nullptr;
	const TSharedPtr<FJsonObject>* Tokens = nullptr;
	if (!TestTrue(TEXT("[Restricted] Commands"), Schema->TryGetObjectField(TEXT("commands"), Commands))
		|| !TestTrue(TEXT("[Restricted] Symbolic parameters"), Schema->TryGetObjectField(TEXT("enumTokens"), Tokens)))
	{
		return false;
	}
	TestEqual(TEXT("[Restricted] Only the registered method"), (*Commands)->Values.Num(), 1);
	TArray<FString> Parameters;
	TestTrue(TEXT("[Restricted] Typed declaration in call order"),
		(*Commands)->TryGetStringArrayField(TEXT("Sort"), Parameters) && Parameters == TArray<FString>{TEXT("enum Order"), TEXT("bool bAscending")});
	TArray<FString> Order;
	TestTrue(TEXT("[Restricted] Only declared tokens in stable order"),
		(*Tokens)->GetObjectField(TEXT("Sort"))->TryGetStringArrayField(TEXT("Order"), Order) && Order == TArray<FString>{TEXT("Name"), TEXT("Weight")});

	const auto Child = DescribeClass(TEXT("menu"), *UFolioSchemaTestChild::StaticClass(), Root, Schema);
	TestTrue(TEXT("[Child] Control is inherited"), Child->HasField(TEXT("restricted")) && Child->GetBoolField(TEXT("restricted")));
	TestFalse(TEXT("[Child] No inherited commands or stale tokens"), Child->HasField(TEXT("commands")) || Child->HasField(TEXT("enumTokens")));
	TestFalse(TEXT("[Child] Writeback remains blocked"), Child->GetObjectField(TEXT("fields"))->GetObjectField(TEXT("Page"))->HasField(TEXT("writable")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFolioSchemaInheritedDisplay, "Folio.Schema.InheritedDisplayPreservesCompatibleSamples",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFolioSchemaInheritedDisplay::RunTest(const FString&)
{
	const FString Root = FPaths::ProjectSavedDir() / TEXT("Automation") / FGuid::NewGuid().ToString();
	ON_SCOPE_EXIT { IFileManager::Get().DeleteDirectory(*Root, false, true); };
	const FString Mock = Root / TEXT("mock/meter.json");
	if (!TestTrue(TEXT("[Setup] Save the model mock"), FFileHelper::SaveStringToFile(
		TEXT(R"({"bShowBar":true,"Fraction":0.75,"Label":42})"), *Mock)))
	{
		return false;
	}

	const UClass& Source = *UFolioSchemaTestSource::StaticClass();
	const auto Previous = DescribeClass(TEXT("meter"), Source, Root, nullptr);
	const auto Fields = Previous->GetObjectField(TEXT("fields"));
	const auto ShowBar = Fields->GetObjectField(TEXT("bShowBar"));
	const auto Fraction = Fields->GetObjectField(TEXT("Fraction"));
	const auto Label = Fields->GetObjectField(TEXT("Label"));
	TestEqual(TEXT("[Types] The bool keeps its prefix"), ShowBar->GetStringField(TEXT("type")), TEXT("bool"));
	TestEqual(TEXT("[Types] Fraction"), Fraction->GetStringField(TEXT("type")), TEXT("float"));
	TestEqual(TEXT("[Types] Label"), Label->GetStringField(TEXT("type")), TEXT("text"));
	TestFalse(TEXT("[Display] Inherited fields are read-only"),
		ShowBar->HasField(TEXT("writable")) || Fraction->HasField(TEXT("writable")) || Label->HasField(TEXT("writable")));
	TestFalse(TEXT("[Display] A getter is not a field"), Fields->HasField(TEXT("GetFraction")));
	const TSharedPtr<FJsonObject>* Commands = nullptr;
	TestFalse(TEXT("[Display] A getter is not a command"),
		Previous->TryGetObjectField(TEXT("commands"), Commands) && (*Commands)->HasField(TEXT("GetFraction")));
	TestFalse(TEXT("[Mock] A number is not a text sample"), Label->HasField(TEXT("sample")));
	TestFalse(TEXT("[Mock] An old scalar cannot shadow a list"), IsCompatibleSample(
		MakeShared<FJsonValueString>(TEXT("old label")), TEXT("array")));
	TestTrue(TEXT("[Mock] An empty list is a valid sample"), IsCompatibleSample(
		MakeShared<FJsonValueArray>(TArray<TSharedPtr<FJsonValue>>{}), TEXT("array")));

	ShowBar->SetBoolField(TEXT("sample"), false);
	Fraction->SetStringField(TEXT("sample"), TEXT("invalid"));
	Label->SetStringField(TEXT("sample"), TEXT("Ready"));
	const auto Updated = DescribeClass(TEXT("meter"), Source, Root, Previous)->GetObjectField(TEXT("fields"));
	TestFalse(TEXT("[Re-export] Keep false over the mock"), Updated->GetObjectField(TEXT("bShowBar"))->GetBoolField(TEXT("sample")));
	TestEqual(TEXT("[Re-export] Use the mock for an incompatible sample"),
		Updated->GetObjectField(TEXT("Fraction"))->GetNumberField(TEXT("sample")), 0.75);
	TestEqual(TEXT("[Re-export] Keep authored text"), Updated->GetObjectField(TEXT("Label"))->GetStringField(TEXT("sample")), TEXT("Ready"));
	return true;
}
#endif
