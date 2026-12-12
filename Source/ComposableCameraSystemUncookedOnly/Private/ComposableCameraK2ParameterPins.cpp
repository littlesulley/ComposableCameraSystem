// Copyright 2026 Sulley. All Rights Reserved.
#include "ComposableCameraK2ParameterPins.h"
#include "Core/ComposableCameraParameterBlock.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphSchema_K2.h"
#include "Engine/Blueprint.h"
#include "GameFramework/Actor.h"
#include "Internationalization/Text.h"
#include "K2Node.h"
#include "K2Node_CallFunction.h"
#include "K2Node_MakeStruct.h"
#include "Kismet/KismetSystemLibrary.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "KismetCompiler.h"
#include "Misc/DefaultValueHelper.h"
#include "Misc/OutputDeviceNull.h"
#include "Misc/PackageName.h"
#include "UObject/ConstructorHelpers.h"
#include "UObject/CoreRedirects.h"
#include "UObject/GarbageCollection.h"
#include "UObject/PropertyOptional.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/StructOnScope.h"
#include "UObject/TextProperty.h"
#include "UObject/TopLevelAssetPath.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UObjectThreadContext.h"
#include "UObject/UnrealType.h"
#include "Utils/ComposableCameraBlueprintLibrary.h"

namespace ComposableCameraK2ParameterPins
{
	FName PinName(FName Name)
	{
		return FitsParameterPin(Name) ? FName(*(FString(ParameterPinPrefix) + Name.ToString())) : NAME_None;
	}
	FName ParameterName(FName Name)
	{
		const FString Text = Name.ToString();
		return Text.StartsWith(ParameterPinPrefix) ? FName(*Text.RightChop(UE_ARRAY_COUNT(ParameterPinPrefix) - 1)) : NAME_None;
	}
	static void RenameTree(UEdGraphPin& Pin)
	{
		const FName NewName = PinName(Pin.PinName);
		if (NewName.IsNone()) return;
		Pin.PinName = NewName;
		for (UEdGraphPin* Child : Pin.SubPins) if (Child) RenameTree(*Child);
	}
	void MigrateLegacyPins(TConstArrayView<UEdGraphPin*> OldPins,
		TConstArrayView<FName> Parameters, TConstArrayView<FName> FixedInputs)
	{
		TSet<FName> SeenFixedInputs;
		for (UEdGraphPin* Pin : OldPins)
		{
			if (!Pin || Pin->ParentPin || Pin->Direction != EGPD_Input) continue;
			// Legacy nodes created fixed controls first, then dynamic roots. Keep
			// that first control even when an asset parameter has the same name.
			if (FixedInputs.Contains(Pin->PinName) && !SeenFixedInputs.Contains(Pin->PinName))
			{
				SeenFixedInputs.Add(Pin->PinName);
				continue;
			}
			if (Parameters.Contains(Pin->PinName)) RenameTree(*Pin);
		}
	}

	bool FormatCameraDefaultForK2Pin(
		EComposableCameraPinType PinType,
		UScriptStruct* StructType,
		UEnum* EnumType,
		const FString& RawDefault,
		FString& OutFormatted)
	{
		if (PinType == EComposableCameraPinType::Enum)
		{
			if (!EnumType || EnumType->NumEnums() <= 0)
			{
				return false;
			}

			const FString Trimmed = RawDefault.TrimStartAndEnd();
			if (Trimmed.IsEmpty())
			{
				OutFormatted = EnumType->GetNameStringByIndex(0);
				return !OutFormatted.IsEmpty();
			}

			int64 EnumValue = EnumType->GetValueByNameString(Trimmed);
			if (EnumValue == INDEX_NONE)
			{
				int64 NumericValue = 0;
				if (LexTryParseString(NumericValue, *Trimmed) && EnumType->IsValidEnumValue(NumericValue))
				{
					EnumValue = NumericValue;
				}
			}

			if (EnumValue != INDEX_NONE)
			{
				OutFormatted = EnumType->GetNameStringByValue(EnumValue);
				return !OutFormatted.IsEmpty();
			}

			return false;
		}

		if (RawDefault.IsEmpty())
		{
			return false;
		}

		switch (PinType)
		{
		case EComposableCameraPinType::Vector3D:
		{
			FComposableCameraParameterBlock Scratch;
			FVector Val = FVector::ZeroVector;
			if (FComposableCameraParameterBlock::ApplyStringValue(Scratch, TEXT("Default"), PinType, StructType, EnumType, RawDefault)
				&& Scratch.Get<FVector>(TEXT("Default"), Val))
			{
				OutFormatted = FString::Printf(
					TEXT("%s, %s, %s"),
					*FString::SanitizeFloat(Val.X),
					*FString::SanitizeFloat(Val.Y),
					*FString::SanitizeFloat(Val.Z));
				return true;
			}
			break;
		}
		case EComposableCameraPinType::Rotator:
		{
			FComposableCameraParameterBlock Scratch;
			FRotator Val = FRotator::ZeroRotator;
			if (FComposableCameraParameterBlock::ApplyStringValue(Scratch, TEXT("Default"), PinType, StructType, EnumType, RawDefault)
				&& Scratch.Get<FRotator>(TEXT("Default"), Val))
			{
				OutFormatted = FString::Printf(
					TEXT("%s, %s, %s"),
					*FString::SanitizeFloat(Val.Pitch),
					*FString::SanitizeFloat(Val.Yaw),
					*FString::SanitizeFloat(Val.Roll));
				return true;
			}
			break;
		}
		case EComposableCameraPinType::Transform:
		{
			FComposableCameraParameterBlock Scratch;
			FTransform Val = FTransform::Identity;
			if (FComposableCameraParameterBlock::ApplyStringValue(Scratch, TEXT("Default"), PinType, StructType, EnumType, RawDefault)
				&& Scratch.Get<FTransform>(TEXT("Default"), Val))
			{
				OutFormatted = Val.ToString();
				return true;
			}
			break;
		}
		case EComposableCameraPinType::Vector2D:
		{
			FComposableCameraParameterBlock Scratch;
			FVector2D Val = FVector2D::ZeroVector;
			if (FComposableCameraParameterBlock::ApplyStringValue(Scratch, TEXT("Default"), PinType, StructType, EnumType, RawDefault)
				&& Scratch.Get<FVector2D>(TEXT("Default"), Val))
			{
				OutFormatted = FString::Printf(
					TEXT("(X=%s,Y=%s)"),
					*FString::SanitizeFloat(Val.X),
					*FString::SanitizeFloat(Val.Y));
				return true;
			}
			break;
		}
		case EComposableCameraPinType::Vector4:
		{
			FComposableCameraParameterBlock Scratch;
			FVector4 Val(0, 0, 0, 0);
			if (FComposableCameraParameterBlock::ApplyStringValue(Scratch, TEXT("Default"), PinType, StructType, EnumType, RawDefault)
				&& Scratch.Get<FVector4>(TEXT("Default"), Val))
			{
				OutFormatted = FString::Printf(
					TEXT("(X=%s,Y=%s,Z=%s,W=%s)"),
					*FString::SanitizeFloat(Val.X),
					*FString::SanitizeFloat(Val.Y),
					*FString::SanitizeFloat(Val.Z),
					*FString::SanitizeFloat(Val.W));
				return true;
			}
			break;
		}
		default:
			break;
		}

		OutFormatted = RawDefault;
		return true;
	}

	bool IsHardObjectPinCategory(FName PinCategory)
	{
		return PinCategory == UEdGraphSchema_K2::PC_Object
			|| PinCategory == UEdGraphSchema_K2::PC_Class
			|| PinCategory == UEdGraphSchema_K2::PC_Interface;
	}

	static bool IsKnownPureValueImportTextStruct(const UScriptStruct* ScriptStruct)
	{
		if (!ScriptStruct)
		{
			return false;
		}
		if (ScriptStruct == TBaseStructure<FVector>::Get()
			|| ScriptStruct == TBaseStructure<FVector2D>::Get()
			|| ScriptStruct == TBaseStructure<FVector4>::Get()
			|| ScriptStruct == TBaseStructure<FRotator>::Get()
			|| ScriptStruct == TBaseStructure<FTransform>::Get()
			|| ScriptStruct == TBaseStructure<FLinearColor>::Get()
			|| ScriptStruct == TBaseStructure<FColor>::Get()
			|| ScriptStruct == TBaseStructure<FDateTime>::Get()
			|| ScriptStruct == TBaseStructure<FGuid>::Get()
			|| ScriptStruct == TBaseStructure<FBox2D>::Get()
			|| ScriptStruct == TBaseStructure<FQuat>::Get()
			|| ScriptStruct == TBaseStructure<FPlane>::Get()
			|| ScriptStruct == TBaseStructure<FIntPoint>::Get()
			|| ScriptStruct == TBaseStructure<FIntVector>::Get()
			|| ScriptStruct == TBaseStructure<FFloatRange>::Get()
			|| ScriptStruct == TBaseStructure<FFloatInterval>::Get())
		{
			return true;
		}
		static const FTopLevelAssetPath TimespanPath(TEXT("/Script/CoreUObject"), TEXT("Timespan"));
		static const FTopLevelAssetPath BoxPath(TEXT("/Script/CoreUObject"), TEXT("Box"));
		const FTopLevelAssetPath StructPath = ScriptStruct->GetStructPathName();
		return StructPath == TimespanPath || StructPath == BoxPath;
	}

	static FString NormalizeCameraObjectPath(const FString& RawPath)
	{
		FString ObjectPath = RawPath.TrimStartAndEnd();
		ObjectPath.TrimQuotesInline();
		ObjectPath = FPackageName::ExportTextPathToObjectPath(ObjectPath);
		ObjectPath.TrimQuotesInline();
		if (ObjectPath.Len() >= 2 && ObjectPath[0] == TEXT('\'') && ObjectPath[ObjectPath.Len() - 1] == TEXT('\''))
		{
			ObjectPath.MidInline(1, ObjectPath.Len() - 2);
		}
		if (ObjectPath.IsEmpty() || ObjectPath.Equals(TEXT("None"), ESearchCase::IgnoreCase)
			|| !FPackageName::IsValidObjectPath(ObjectPath))
		{
			return FString();
		}
		return ObjectPath;
	}

	static bool StructContainsHardObjectPropertyInternal(const UStruct* Struct, TSet<const UStruct*>& Visited);

	static bool PropertyContainsHardObjectReference(const FProperty* Prop, TSet<const UStruct*>& Visited)
	{
		if (!Prop)
		{
			return false;
		}
		if (CastField<FInterfaceProperty>(Prop))
		{
			return true;
		}
		if (CastField<FObjectPropertyBase>(Prop) && !CastField<FSoftObjectProperty>(Prop))
		{
			return true;
		}
		if (const FStructProperty* StructProp = CastField<FStructProperty>(Prop))
		{
			return StructContainsHardObjectPropertyInternal(StructProp->Struct, Visited);
		}
		if (const FArrayProperty* ArrayProp = CastField<FArrayProperty>(Prop))
		{
			return PropertyContainsHardObjectReference(ArrayProp->Inner, Visited);
		}
		if (const FSetProperty* SetProp = CastField<FSetProperty>(Prop))
		{
			return PropertyContainsHardObjectReference(SetProp->ElementProp, Visited);
		}
		if (const FMapProperty* MapProp = CastField<FMapProperty>(Prop))
		{
			return PropertyContainsHardObjectReference(MapProp->KeyProp, Visited)
				|| PropertyContainsHardObjectReference(MapProp->ValueProp, Visited);
		}
		if (const FOptionalProperty* OptProp = CastField<FOptionalProperty>(Prop))
		{
			return PropertyContainsHardObjectReference(OptProp->GetValueProperty(), Visited);
		}
		return false;
	}

	static bool StructContainsHardObjectPropertyInternal(const UStruct* Struct, TSet<const UStruct*>& Visited)
	{
		if (!Struct || Visited.Contains(Struct))
		{
			return false;
		}
		Visited.Add(Struct);
		if (const UScriptStruct* ScriptStruct = Cast<UScriptStruct>(Struct))
		{
			const UScriptStruct::ICppStructOps* Ops = ScriptStruct->GetCppStructOps();
			if (Ops && Ops->HasImportTextItem() && !IsKnownPureValueImportTextStruct(ScriptStruct))
			{
				return true;
			}
		}
		for (TFieldIterator<FProperty> PropIt(Struct); PropIt; ++PropIt)
		{
			if (PropertyContainsHardObjectReference(*PropIt, Visited))
			{
				return true;
			}
		}
		return false;
	}

	bool StructContainsHardObjectProperty(const UStruct* Struct)
	{
		if (!Struct)
		{
			return false;
		}
		TSet<const UStruct*> Visited;
		return StructContainsHardObjectPropertyInternal(Struct, Visited);
	}

	bool CanSynchronouslyLoadAsset()
	{
		return IsInGameThread()
			&& !GCompilingBlueprint
			&& !IsGarbageCollecting()
			&& !UE::IsSavingPackage(nullptr)
			&& !FUObjectThreadContext::Get().IsRoutingPostLoad;
	}

	UObject* TryLoadObjectFromCameraString(const FString& RawPath, const UClass* ExpectedClass)
	{
		if (!IsInGameThread() || IsGarbageCollecting() || UE::IsSavingPackage(nullptr))
		{
			return nullptr;
		}
		const FString ObjectPath = NormalizeCameraObjectPath(RawPath);
		if (ObjectPath.IsEmpty())
		{
			return nullptr;
		}
		const FSoftObjectPath SoftPath(ObjectPath);
		if (!SoftPath.IsValid())
		{
			return nullptr;
		}
		UObject* LoadedObj = SoftPath.ResolveObject();
		if (!LoadedObj && CanSynchronouslyLoadAsset())
		{
			LoadedObj = SoftPath.TryLoad();
		}
		if (LoadedObj && ExpectedClass && !LoadedObj->IsA(ExpectedClass))
		{
			return nullptr;
		}
		return LoadedObj;
	}

	UObject* ResolveHardObjectForPin(const FEdGraphPinType& PinType, const FString& RawPath)
	{
		if (PinType.PinCategory == UEdGraphSchema_K2::PC_Class)
		{
			UClass* LoadedClass = Cast<UClass>(TryLoadObjectFromCameraString(RawPath, UClass::StaticClass()));
			const UClass* ExpectedBase = Cast<UClass>(PinType.PinSubCategoryObject.Get());
			if (LoadedClass && ExpectedBase && !LoadedClass->IsChildOf(ExpectedBase))
			{
				return nullptr;
			}
			return LoadedClass;
		}
		if (PinType.PinCategory == UEdGraphSchema_K2::PC_Interface)
		{
			UObject* LoadedObj = TryLoadObjectFromCameraString(RawPath, nullptr);
			const UClass* ExpectedInterface = Cast<UClass>(PinType.PinSubCategoryObject.Get());
			if (LoadedObj && ExpectedInterface && !LoadedObj->GetClass()->ImplementsInterface(ExpectedInterface))
			{
				return nullptr;
			}
			return LoadedObj;
		}
		const UClass* ExpectedClass = Cast<UClass>(PinType.PinSubCategoryObject.Get());
		return TryLoadObjectFromCameraString(RawPath, ExpectedClass);
	}

	void AssignK2PinDefaultFromCameraString(
		UEdGraphPin& NewPin,
		UEdGraphNode* /*OwningNode*/,
		EComposableCameraPinType PinType,
		UScriptStruct* StructType,
		UEnum* EnumType,
		const FString& RawDefault,
		bool bSeedAutogeneratedDefault,
		bool bAllowDefaultObject)
	{
		if (PinType == EComposableCameraPinType::Actor)
		{
			NewPin.DefaultValue.Empty();
			NewPin.DefaultTextValue = FText::GetEmpty();
			return;
		}

		if (PinType == EComposableCameraPinType::Enum)
		{
			FString Formatted;
			if (FormatCameraDefaultForK2Pin(PinType, StructType, EnumType, RawDefault, Formatted) && !Formatted.IsEmpty())
			{
				NewPin.DefaultValue = Formatted;
				if (bSeedAutogeneratedDefault)
				{
					NewPin.AutogeneratedDefaultValue = Formatted;
				}
			}
			else if (!RawDefault.IsEmpty())
			{
				// Preserve unparseable non-empty default so compilation surfaces an explicit error
				// rather than silently falling back to index 0 or 255.
				NewPin.DefaultValue = RawDefault;
				if (bSeedAutogeneratedDefault)
				{
					NewPin.AutogeneratedDefaultValue = RawDefault;
				}
			}
			return;
		}

		if (PinType == EComposableCameraPinType::Object || IsHardObjectPinCategory(NewPin.PinType.PinCategory))
		{
			// UE K2 schema (DefaultValueSimpleValidation) hard-errors on ANY non-empty DefaultValue
			// string on PC_Object / PC_Class / PC_Interface pins. Always clear DefaultValue & DefaultTextValue
			// on both resolved and unresolved paths, storing only the normalized path in AutogeneratedDefaultValue.
			if (bAllowDefaultObject)
			{
				const FString NormalizedPath = NormalizeCameraObjectPath(RawDefault);
				if (NormalizedPath.IsEmpty())
				{
					NewPin.DefaultObject = nullptr;
				}
				else
				{
					NewPin.DefaultObject = ResolveHardObjectForPin(NewPin.PinType, NormalizedPath);
				}
				NewPin.DefaultValue.Empty();
				NewPin.DefaultTextValue = FText::GetEmpty();
				if (bSeedAutogeneratedDefault)
				{
					if (NewPin.DefaultObject)
					{
						NewPin.AutogeneratedDefaultValue = NewPin.DefaultObject->GetPathName();
					}
					else if (NormalizedPath.IsEmpty() || CanSynchronouslyLoadAsset())
					{
						NewPin.AutogeneratedDefaultValue = NormalizedPath;
					}
					else
					{
						// Unresolved under !CanSynchronouslyLoadAsset (compile-on-load / IsRoutingPostLoad):
						// never leave (DefaultObject=null, DefaultValue="", Autogen=path). That state makes
						// RewireOldPinsToNewPins' ResetPinToAutogeneratedDefaultValue call TryLoad during
						// IsRoutingPostLoad, reports a false nullptr override to DataTable/Action setters,
						// and makes the next pass treat the pin as an explicit None override. A consistent
						// empty default is re-seeded with the real path once the asset is preloaded.
						NewPin.AutogeneratedDefaultValue.Empty();
					}
				}
			}
			else
			{
				NewPin.DefaultValue.Empty();
				NewPin.DefaultTextValue = FText::GetEmpty();
			}
			return;
		}

		if (RawDefault.IsEmpty())
		{
			return;
		}

		FString Formatted;
		if (FormatCameraDefaultForK2Pin(PinType, StructType, EnumType, RawDefault, Formatted) && !Formatted.IsEmpty())
		{
			NewPin.DefaultValue = Formatted;
			if (bSeedAutogeneratedDefault)
			{
				NewPin.AutogeneratedDefaultValue = Formatted;
			}
		}
	}

	static UK2Node_CallFunction* CreateMakeLiteralNode(
		FKismetCompilerContext& CompilerContext, UEdGraph* SourceGraph,
		UK2Node* SourceNode, UClass* FunctionLibraryClass,
		const TCHAR* FunctionName, UEdGraphPin* SourceValuePin)
	{
		UK2Node_CallFunction* MakeLiteralNode =
			CompilerContext.SpawnIntermediateNode<UK2Node_CallFunction>(SourceNode, SourceGraph);
		MakeLiteralNode->FunctionReference.SetExternalMember(FunctionName, FunctionLibraryClass);
		MakeLiteralNode->AllocateDefaultPins();
		CompilerContext.MessageLog.NotifyIntermediateObjectCreation(MakeLiteralNode, SourceGraph);

		UEdGraphPin* LiteralValuePin = MakeLiteralNode->FindPinChecked(TEXT("Value"));
		if (IsHardObjectPinCategory(LiteralValuePin->PinType.PinCategory)
			|| IsHardObjectPinCategory(SourceValuePin->PinType.PinCategory))
		{
			UObject* ResolvedObj = SourceValuePin->DefaultObject;
			if (!ResolvedObj && !SourceValuePin->DefaultValue.IsEmpty())
			{
				const FEdGraphPinType& ResolveType = IsHardObjectPinCategory(SourceValuePin->PinType.PinCategory)
					? SourceValuePin->PinType
					: LiteralValuePin->PinType;
				ResolvedObj = ResolveHardObjectForPin(ResolveType, SourceValuePin->DefaultValue);
			}
			LiteralValuePin->DefaultObject = ResolvedObj;
			LiteralValuePin->DefaultValue.Empty();
			LiteralValuePin->DefaultTextValue = FText::GetEmpty();
			LiteralValuePin->AutogeneratedDefaultValue = SourceValuePin->AutogeneratedDefaultValue;
		}
		else
		{
			LiteralValuePin->DefaultValue = SourceValuePin->DefaultValue;
			LiteralValuePin->DefaultTextValue = SourceValuePin->DefaultTextValue;
			LiteralValuePin->AutogeneratedDefaultValue = SourceValuePin->AutogeneratedDefaultValue;
			LiteralValuePin->DefaultObject = SourceValuePin->DefaultObject;
		}

		return MakeLiteralNode;
	}

	UK2Node_CallFunction* MakeLiteralValueForPin(
		FKismetCompilerContext& CompilerContext, UEdGraph* SourceGraph,
		UK2Node* SourceNode, UEdGraphPin* SourceValuePin)
	{
#define CCS_MAKE_LITERAL(FuncLib, FuncName) \
		CreateMakeLiteralNode(CompilerContext, SourceGraph, SourceNode, FuncLib::StaticClass(), TEXT(#FuncName), SourceValuePin)

#define CCS_LITERAL_BY_CATEGORY(CategoryName, FuncName) \
		if (SourceValuePin->PinType.PinCategory == UEdGraphSchema_K2::CategoryName) \
		{ return CCS_MAKE_LITERAL(UKismetSystemLibrary, FuncName); }

#define CCS_LITERAL_BY_STRUCT(StructObj, FuncName) \
		if (SourceValuePin->PinType.PinSubCategoryObject == StructObj) \
		{ return CCS_MAKE_LITERAL(UComposableCameraBlueprintLibrary, FuncName); }

		CCS_LITERAL_BY_CATEGORY(PC_Boolean, MakeLiteralBool)
		CCS_LITERAL_BY_CATEGORY(PC_Int, MakeLiteralInt)

		if (SourceValuePin->PinType.PinCategory == UEdGraphSchema_K2::PC_Real &&
			SourceValuePin->PinType.PinSubCategory == UEdGraphSchema_K2::PC_Float)
		{
			return CCS_MAKE_LITERAL(UKismetSystemLibrary, MakeLiteralFloat);
		}
		if (SourceValuePin->PinType.PinCategory == UEdGraphSchema_K2::PC_Real &&
			SourceValuePin->PinType.PinSubCategory == UEdGraphSchema_K2::PC_Double)
		{
			return CCS_MAKE_LITERAL(UKismetSystemLibrary, MakeLiteralDouble);
		}

		if (SourceValuePin->PinType.PinCategory == UEdGraphSchema_K2::PC_Struct)
		{
			CCS_LITERAL_BY_STRUCT(TBaseStructure<FVector>::Get(), MakeLiteralVector)
			CCS_LITERAL_BY_STRUCT(TBaseStructure<FVector4>::Get(), MakeLiteralVector4)
			CCS_LITERAL_BY_STRUCT(TBaseStructure<FVector2D>::Get(), MakeLiteralVector2D)
			CCS_LITERAL_BY_STRUCT(TBaseStructure<FRotator>::Get(), MakeLiteralRotator)
			CCS_LITERAL_BY_STRUCT(TBaseStructure<FTransform>::Get(), MakeLiteralTransform)
		}

		if (SourceValuePin->PinType.PinCategory == UEdGraphSchema_K2::PC_Object)
		{
			const UClass* ObjClass = Cast<UClass>(SourceValuePin->PinType.PinSubCategoryObject.Get());
			if (ObjClass && ObjClass->IsChildOf(AActor::StaticClass()))
			{
				// SetParameterBlockActor takes AActor* directly as a concrete non-wildcard pin;
				// routing through MakeLiteralObject (which returns UObject*) fails K2 pin validation.
				return nullptr;
			}
			return CCS_MAKE_LITERAL(UComposableCameraBlueprintLibrary, MakeLiteralObject);
		}

		if (SourceValuePin->PinType.PinCategory == UEdGraphSchema_K2::PC_Name)
		{
			return CCS_MAKE_LITERAL(UComposableCameraBlueprintLibrary, MakeLiteralName);
		}

		if (SourceValuePin->PinType.PinCategory == UEdGraphSchema_K2::PC_Byte
			&& SourceValuePin->PinType.PinSubCategoryObject.IsValid())
		{
			if (const UEnum* EnumPtr = Cast<UEnum>(SourceValuePin->PinType.PinSubCategoryObject.Get()))
			{
				FString ResolvedDefault = SourceValuePin->DefaultValue.TrimStartAndEnd();
				if (ResolvedDefault.IsEmpty())
				{
					if (EnumPtr->NumEnums() > 0)
					{
						ResolvedDefault = EnumPtr->GetNameStringByIndex(0);
					}
				}
				else
				{
					int64 EnumValue = EnumPtr->GetValueByName(FName(*ResolvedDefault));
					if (EnumValue == INDEX_NONE)
					{
						int64 NumericValue = 0;
						if (LexTryParseString(NumericValue, *ResolvedDefault) && EnumPtr->IsValidEnumValue(NumericValue))
						{
							EnumValue = NumericValue;
						}
					}
					if (EnumValue != INDEX_NONE)
					{
						ResolvedDefault = EnumPtr->GetNameStringByValue(EnumValue);
					}
				}

				if (ResolvedDefault.IsEmpty() || EnumPtr->GetValueByName(FName(*ResolvedDefault)) == INDEX_NONE)
				{
					CompilerContext.MessageLog.Error(
						*FString::Printf(
							TEXT("Parameter pin '%s' on @@ has invalid enum value '%s' for enum '%s'."),
							*SourceValuePin->GetDisplayName().ToString(),
							*SourceValuePin->DefaultValue,
							*EnumPtr->GetName()),
						SourceNode);
					return nullptr;
				}

				UK2Node_CallFunction* MakeLiteralNode = CreateMakeLiteralNode(CompilerContext, SourceGraph, SourceNode,
					UComposableCameraBlueprintLibrary::StaticClass(),
					TEXT("MakeLiteralByte"), SourceValuePin);
				UEdGraphPin* ValPin = MakeLiteralNode->FindPinChecked(TEXT("Value"));
				ValPin->PinType = SourceValuePin->PinType;
				ValPin->DefaultValue = ResolvedDefault;
				MakeLiteralNode->GetReturnValuePin()->PinType = SourceValuePin->PinType;
				return MakeLiteralNode;
			}
		}

		return nullptr;

#undef CCS_MAKE_LITERAL
#undef CCS_LITERAL_BY_CATEGORY
#undef CCS_LITERAL_BY_STRUCT
	}

	bool HasAnyPinLink(const UEdGraphPin* Pin)
	{
		if (!Pin)
		{
			return false;
		}
		if (Pin->LinkedTo.Num() > 0)
		{
			return true;
		}
		for (const UEdGraphPin* SubPin : Pin->SubPins)
		{
			if (HasAnyPinLink(SubPin))
			{
				return true;
			}
		}
		return false;
	}

	static FString NormalizeObjectDefaultString(const FString& InStr)
	{
		FString Trimmed = InStr.TrimStartAndEnd();
		Trimmed.TrimQuotesInline();
		if (Trimmed.IsEmpty() || Trimmed.Equals(TEXT("None"), ESearchCase::IgnoreCase))
		{
			return FString();
		}
		FString ObjectPath = FPackageName::ExportTextPathToObjectPath(Trimmed);
		ObjectPath.TrimQuotesInline();
		if (ObjectPath.Len() >= 2 && ObjectPath[0] == TEXT('\'') && ObjectPath[ObjectPath.Len() - 1] == TEXT('\''))
		{
			ObjectPath.MidInline(1, ObjectPath.Len() - 2);
		}
		if (ObjectPath.IsEmpty() || ObjectPath.Equals(TEXT("None"), ESearchCase::IgnoreCase))
		{
			return FString();
		}
		return ObjectPath;
	}

	static bool ParseVectorString(const FString& Str, FVector& OutVec)
	{
		if (Str.TrimStartAndEnd().IsEmpty())
		{
			OutVec = FVector::ZeroVector;
			return true;
		}
		return FDefaultValueHelper::ParseVector(Str, OutVec) || OutVec.InitFromString(Str);
	}

	static bool ParseRotatorString(const FString& Str, FRotator& OutRot)
	{
		if (Str.TrimStartAndEnd().IsEmpty())
		{
			OutRot = FRotator::ZeroRotator;
			return true;
		}
		return FDefaultValueHelper::ParseRotator(Str, OutRot) || OutRot.InitFromString(Str);
	}

	static bool ParseVector2DString(const FString& Str, FVector2D& OutVec)
	{
		if (Str.TrimStartAndEnd().IsEmpty())
		{
			OutVec = FVector2D::ZeroVector;
			return true;
		}
		return OutVec.InitFromString(Str) || FDefaultValueHelper::ParseVector2D(Str, OutVec);
	}

	static bool ParseLinearColorString(const FString& Str, FLinearColor& OutColor)
	{
		if (Str.TrimStartAndEnd().IsEmpty())
		{
			OutColor = FLinearColor(0.f, 0.f, 0.f, 0.f);
			return true;
		}
		return OutColor.InitFromString(Str);
	}

	static bool DeriveExpectedSubPinDefaults(
		const UEdGraphPin* ParentPin,
		const FString& ParentExpectedDefault,
		TArray<FString>& OutExpectedSubPinDefaults)
	{
		const UScriptStruct* StructType = Cast<UScriptStruct>(ParentPin->PinType.PinSubCategoryObject.Get());
		if (!StructType)
		{
			return false;
		}

		if (StructType == TBaseStructure<FVector>::Get())
		{
			if (ParentPin->SubPins.Num() != 3)
			{
				return false;
			}
			FVector Vec = FVector::ZeroVector;
			ParseVectorString(ParentExpectedDefault, Vec);
			OutExpectedSubPinDefaults = {
				FString::SanitizeFloat(Vec.X),
				FString::SanitizeFloat(Vec.Y),
				FString::SanitizeFloat(Vec.Z)
			};
			return true;
		}

		if (StructType == TBaseStructure<FRotator>::Get())
		{
			if (ParentPin->SubPins.Num() != 3)
			{
				return false;
			}
			FRotator Rot = FRotator::ZeroRotator;
			ParseRotatorString(ParentExpectedDefault, Rot);
			// UE5 UEdGraphSchema_K2::SplitPin orders FRotator sub-pins as X=Roll, Y=Pitch, Z=Yaw.
			OutExpectedSubPinDefaults = {
				FString::SanitizeFloat(Rot.Roll),
				FString::SanitizeFloat(Rot.Pitch),
				FString::SanitizeFloat(Rot.Yaw)
			};
			return true;
		}

		if (StructType == TBaseStructure<FVector2D>::Get())
		{
			if (ParentPin->SubPins.Num() != 2)
			{
				return false;
			}
			FVector2D Vec2 = FVector2D::ZeroVector;
			ParseVector2DString(ParentExpectedDefault, Vec2);
			OutExpectedSubPinDefaults = {
				FString::SanitizeFloat(Vec2.X),
				FString::SanitizeFloat(Vec2.Y)
			};
			return true;
		}

		if (StructType == TBaseStructure<FLinearColor>::Get())
		{
			if (ParentPin->SubPins.Num() != 4)
			{
				return false;
			}
			FLinearColor Color(0.f, 0.f, 0.f, 0.f);
			ParseLinearColorString(ParentExpectedDefault, Color);
			OutExpectedSubPinDefaults = {
				FString::SanitizeFloat(Color.R),
				FString::SanitizeFloat(Color.G),
				FString::SanitizeFloat(Color.B),
				FString::SanitizeFloat(Color.A)
			};
			return true;
		}

		if (!ParentExpectedDefault.IsEmpty() && UK2Node_MakeStruct::CanBeMade(StructType))
		{
			if (!IsInGameThread() || IsGarbageCollecting() || UE::IsSavingPackage(nullptr))
			{
				return false;
			}
			if (!CanSynchronouslyLoadAsset() && StructContainsHardObjectProperty(StructType))
			{
				// Avoid triggering StaticLoadObject inside StructType->ImportText while sync loads are
				// disallowed (e.g. GCompilingBlueprint / PostLoad). Caller falls back to comparing each
				// SubPin against its own AutogeneratedDefaultValue.
				return false;
			}
			FStructOnScope StructScope(StructType);
			FOutputDeviceNull NullOut;
			const TCHAR* ImportResult = StructType->ImportText(
				*ParentExpectedDefault,
				StructScope.GetStructMemory(),
				nullptr,
				PPF_None,
				&NullOut,
				StructType->GetName());
			if (ImportResult != nullptr)
			{
				const FString ParentPrefix = ParentPin->PinName.ToString() + TEXT("_");
				OutExpectedSubPinDefaults.Reserve(ParentPin->SubPins.Num());
				for (const UEdGraphPin* SubPin : ParentPin->SubPins)
				{
					if (!SubPin)
					{
						OutExpectedSubPinDefaults.Add(FString());
						continue;
					}
					const FString SubName = SubPin->PinName.ToString();
					const FString MemberName = SubName.StartsWith(ParentPrefix)
						? SubName.RightChop(ParentPrefix.Len())
						: SubName;
					if (const FProperty* Prop = StructType->FindPropertyByName(FName(*MemberName)))
					{
						FString ExpectedMemberStr;
						FBlueprintEditorUtils::PropertyValueToString(Prop, StructScope.GetStructMemory(), ExpectedMemberStr);
						OutExpectedSubPinDefaults.Add(MoveTemp(ExpectedMemberStr));
					}
					else
					{
						OutExpectedSubPinDefaults.Add(SubPin->AutogeneratedDefaultValue);
					}
				}
				return true;
			}
		}

		return false;
	}

	static bool HasAnyModifiedPinDefaultInternal(const UEdGraphPin* Pin, const FString* ExpectedDefaultOverride)
	{
		if (!Pin)
		{
			return false;
		}

		const FString& Expected = ExpectedDefaultOverride ? *ExpectedDefaultOverride : Pin->AutogeneratedDefaultValue;

		if (Pin->SubPins.Num() == 0)
		{
			if (IsHardObjectPinCategory(Pin->PinType.PinCategory)
				|| Pin->PinType.PinCategory == UEdGraphSchema_K2::PC_SoftObject
				|| Pin->PinType.PinCategory == UEdGraphSchema_K2::PC_SoftClass)
			{
				const FString CurrentRaw = Pin->DefaultObject ? Pin->DefaultObject->GetPathName() : Pin->DefaultValue;
				return NormalizeObjectDefaultString(CurrentRaw) != NormalizeObjectDefaultString(Expected);
			}

			if (Pin->PinType.PinCategory == UEdGraphSchema_K2::PC_Text)
			{
				FText ExpectedText;
				if (!Expected.IsEmpty())
				{
					FTextStringHelper::ReadFromBuffer(*Expected, ExpectedText);
				}
				// Freshly split FText sub-pins carry the exported text in DefaultValue only.
				FText CurrentText = Pin->DefaultTextValue;
				if (CurrentText.IsEmpty() && !Pin->DefaultValue.IsEmpty())
				{
					FTextStringHelper::ReadFromBuffer(*Pin->DefaultValue, CurrentText);
				}
				return !FTextProperty::Identical_Implementation(ExpectedText, CurrentText, 0);
			}

			if (Pin->PinType.PinCategory == UEdGraphSchema_K2::PC_Real)
			{
				const FString CurrentTrimmed = Pin->DefaultValue.TrimStartAndEnd();
				const FString ExpectedTrimmed = Expected.TrimStartAndEnd();
				if (CurrentTrimmed == ExpectedTrimmed)
				{
					return false;
				}
				double CurrentVal = 0.0;
				double ExpectedVal = 0.0;
				const bool bCurrentParsed = CurrentTrimmed.IsEmpty() || FDefaultValueHelper::ParseDouble(CurrentTrimmed, CurrentVal);
				const bool bExpectedParsed = ExpectedTrimmed.IsEmpty() || FDefaultValueHelper::ParseDouble(ExpectedTrimmed, ExpectedVal);
				if (bCurrentParsed && bExpectedParsed)
				{
					return !FMath::IsNearlyEqual(CurrentVal, ExpectedVal, 1e-6);
				}
				return true;
			}

			if (Pin->PinType.PinCategory == UEdGraphSchema_K2::PC_Struct)
			{
				if (Pin->DefaultValue == Expected)
				{
					return false;
				}
				const UScriptStruct* StructType = Cast<UScriptStruct>(Pin->PinType.PinSubCategoryObject.Get());
				if (StructType == TBaseStructure<FVector>::Get())
				{
					FVector CurVec, ExpVec;
					if (ParseVectorString(Pin->DefaultValue, CurVec) && ParseVectorString(Expected, ExpVec))
					{
						return !CurVec.Equals(ExpVec, 1e-6);
					}
				}
				else if (StructType == TBaseStructure<FRotator>::Get())
				{
					FRotator CurRot, ExpRot;
					if (ParseRotatorString(Pin->DefaultValue, CurRot) && ParseRotatorString(Expected, ExpRot))
					{
						return !FMath::IsNearlyEqual(CurRot.Pitch, ExpRot.Pitch, 1e-6)
							|| !FMath::IsNearlyEqual(CurRot.Yaw, ExpRot.Yaw, 1e-6)
							|| !FMath::IsNearlyEqual(CurRot.Roll, ExpRot.Roll, 1e-6);
					}
				}
				else if (StructType == TBaseStructure<FVector2D>::Get())
				{
					FVector2D CurVec2, ExpVec2;
					if (ParseVector2DString(Pin->DefaultValue, CurVec2) && ParseVector2DString(Expected, ExpVec2))
					{
						return !CurVec2.Equals(ExpVec2, 1e-6);
					}
				}
				else if (StructType == TBaseStructure<FLinearColor>::Get())
				{
					FLinearColor CurCol, ExpCol;
					if (ParseLinearColorString(Pin->DefaultValue, CurCol) && ParseLinearColorString(Expected, ExpCol))
					{
						return !CurCol.Equals(ExpCol, 1e-5f);
					}
				}
			}

			return Pin->DefaultValue != Expected || Pin->DefaultObject != nullptr;
		}

		TArray<FString> ExpectedSubPinDefaults;
		const bool bHasDerivedSubDefaults = DeriveExpectedSubPinDefaults(Pin, Expected, ExpectedSubPinDefaults);
		for (int32 Idx = 0; Idx < Pin->SubPins.Num(); ++Idx)
		{
			const UEdGraphPin* SubPin = Pin->SubPins[Idx];
			const FString* SubExpected = (bHasDerivedSubDefaults && ExpectedSubPinDefaults.IsValidIndex(Idx))
				? &ExpectedSubPinDefaults[Idx]
				: nullptr;
			if (HasAnyModifiedPinDefaultInternal(SubPin, SubExpected))
			{
				return true;
			}
		}
		return false;
	}

	bool HasAnyModifiedPinDefault(const UEdGraphPin* Pin)
	{
		return HasAnyModifiedPinDefaultInternal(Pin, nullptr);
	}

	static void MirrorPinSplitsAndTransfer(
		FKismetCompilerContext& CompilerContext,
		UEdGraphPin* SourcePin,
		UEdGraphPin* DestPin)
	{
		if (!SourcePin || !DestPin)
		{
			return;
		}
		if (SourcePin->SubPins.Num() > 0)
		{
			if (DestPin->SubPins.Num() == 0)
			{
				// Every DestPin sub-pin is populated below, so the parent default is never needed.
				// Clear it permanently: restoring it (TGuardValue) lets ExpansionStep's later
				// ExpandSplitPin -> CreateSplitPinNode run StructType->ImportText on the intermediate
				// node during GCompilingBlueprint and sync-load hard references.
				DestPin->DefaultValue.Empty();
				CompilerContext.GetSchema()->SplitPin(DestPin, /*bNotify=*/false);
			}
			const FString SrcPrefix = SourcePin->PinName.ToString() + TEXT("_");
			const FString DstPrefix = DestPin->PinName.ToString() + TEXT("_");
			for (int32 Idx = 0; Idx < SourcePin->SubPins.Num(); ++Idx)
			{
				UEdGraphPin* SrcChild = SourcePin->SubPins[Idx];
				if (!SrcChild)
				{
					continue;
				}
				UEdGraphPin* MatchedDstChild = nullptr;
				const FString SrcChildName = SrcChild->PinName.ToString();
				if (SrcChildName.StartsWith(SrcPrefix))
				{
					const FString Suffix = SrcChildName.RightChop(SrcPrefix.Len());
					for (UEdGraphPin* Candidate : DestPin->SubPins)
					{
						if (Candidate && Candidate->PinName.ToString() == DstPrefix + Suffix)
						{
							MatchedDstChild = Candidate;
							break;
						}
					}
				}
				if (!MatchedDstChild && DestPin->SubPins.IsValidIndex(Idx))
				{
					MatchedDstChild = DestPin->SubPins[Idx];
				}
				if (MatchedDstChild)
				{
					MirrorPinSplitsAndTransfer(CompilerContext, SrcChild, MatchedDstChild);
				}
			}
			return;
		}

		if (SourcePin->LinkedTo.Num() > 0)
		{
			CompilerContext.MovePinLinksToIntermediate(*SourcePin, *DestPin);
		}
		else
		{
			if (IsHardObjectPinCategory(DestPin->PinType.PinCategory)
				|| IsHardObjectPinCategory(SourcePin->PinType.PinCategory))
			{
				UObject* ResolvedObj = SourcePin->DefaultObject;
				if (!ResolvedObj && !SourcePin->DefaultValue.IsEmpty())
				{
					const FEdGraphPinType& ResolveType = IsHardObjectPinCategory(SourcePin->PinType.PinCategory)
						? SourcePin->PinType
						: DestPin->PinType;
					ResolvedObj = ResolveHardObjectForPin(ResolveType, SourcePin->DefaultValue);
				}
				DestPin->DefaultObject = ResolvedObj;
				DestPin->DefaultValue.Empty();
				DestPin->DefaultTextValue = FText::GetEmpty();
			}
			else if (SourcePin->PinType.PinCategory == UEdGraphSchema_K2::PC_Text)
			{
				// SplitPin only copies DefaultValue (exported NSLOCTEXT) to sub-pins; the VM backend
				// emits EX_TextConst purely from DefaultTextValue. Parse it so authored text survives.
				if (SourcePin->DefaultTextValue.IsEmpty() && !SourcePin->DefaultValue.IsEmpty())
				{
					FText Parsed;
					if (FTextStringHelper::ReadFromBuffer(*SourcePin->DefaultValue, Parsed))
					{
						DestPin->DefaultTextValue = Parsed;
					}
					else
					{
						DestPin->DefaultTextValue = FText::FromString(SourcePin->DefaultValue);
					}
				}
				else
				{
					DestPin->DefaultTextValue = SourcePin->DefaultTextValue;
				}
				DestPin->DefaultValue.Empty();
				DestPin->DefaultObject = nullptr;
			}
			else if (SourcePin->PinType.PinCategory == UEdGraphSchema_K2::PC_SoftObject
				|| SourcePin->PinType.PinCategory == UEdGraphSchema_K2::PC_SoftClass)
			{
				// Null soft refs export as "None", which DefaultValueSimpleValidation rejects
				// (FPackageName::IsValidObjectPath("None") == false). Normalize to the K2 form.
				FString SoftPath = SourcePin->DefaultValue;
				SoftPath.TrimStartAndEndInline();
				if (SoftPath.Equals(TEXT("None"), ESearchCase::IgnoreCase))
				{
					SoftPath.Reset();
				}
				else if (!SoftPath.IsEmpty())
				{
					ConstructorHelpers::StripObjectClass(SoftPath);
				}
				DestPin->DefaultValue = SoftPath;
				DestPin->DefaultTextValue = FText::GetEmpty();
				DestPin->DefaultObject = nullptr;
			}
			else
			{
				DestPin->DefaultValue = SourcePin->DefaultValue;
				DestPin->DefaultTextValue = SourcePin->DefaultTextValue;
				DestPin->DefaultObject = SourcePin->DefaultObject;
			}
		}
	}

	bool TransferSplitPinToSetterValue(
		FKismetCompilerContext& CompilerContext,
		UEdGraph* SourceGraph,
		UK2Node* SourceNode,
		UEdGraphPin* SourceSplitPin,
		UEdGraphPin* SetterValuePin,
		bool bIsWildcardSetter)
	{
		if (!SourceSplitPin || !SetterValuePin || SourceSplitPin->SubPins.Num() == 0)
		{
			return false;
		}

		if (!bIsWildcardSetter)
		{
			MirrorPinSplitsAndTransfer(CompilerContext, SourceSplitPin, SetterValuePin);
			return true;
		}

		UScriptStruct* CustomStruct = Cast<UScriptStruct>(SourceSplitPin->PinType.PinSubCategoryObject.Get());
		const UEdGraphSchema_K2* Schema = CompilerContext.GetSchema();
		if (!CustomStruct || !Schema || !SourceNode || !SourceSplitPin->GetOwningNode() || SourceSplitPin->Direction != EGPD_Input)
		{
			return false;
		}

		// Handle both regular UK2Node_MakeStruct structs and HasNativeMake structs (e.g. FDateTime,
		// FTimespan, FBox2D, FSoftObjectPath, FPlane, FQuat, custom meta=(HasNativeMake=...) structs)
		// matching UEdGraphSchema_K2::CreateSplitPinNode. Validate before spawning so we never leave
		// a broken intermediate node behind.
		const bool bCanBeMade = UK2Node_MakeStruct::CanBeMade(CustomStruct);
		if (!bCanBeMade)
		{
			const FString& NativeMakePath = CustomStruct->GetMetaData(FBlueprintMetadata::MD_NativeMakeFunction);
			const UFunction* NativeMakeFn = !NativeMakePath.IsEmpty()
				? FindObject<UFunction>(nullptr, *NativeMakePath, /*ExactClass=*/true)
				: nullptr;
			if (!NativeMakeFn)
			{
				return false;
			}
		}

		UK2Node* MakeNode = nullptr;
		if (!CanSynchronouslyLoadAsset() && bCanBeMade && StructContainsHardObjectProperty(CustomStruct))
		{
			// EdGraphSchema_K2::CreateSplitPinNode runs StructType->ImportText on SourceSplitPin->DefaultValue
			// when non-empty, which calls StaticLoadObject on hard object members during Blueprint compile.
			// Every MakeStruct input pin is immediately populated from SourceSplitPin->SubPins below.
			TGuardValue<FString> SuppressParentImportText(SourceSplitPin->DefaultValue, FString());
			MakeNode = Schema->CreateSplitPinNode(
				SourceSplitPin,
				UEdGraphSchema_K2::FCreateSplitPinNodeParams(&CompilerContext, SourceGraph));
		}
		else
		{
			MakeNode = Schema->CreateSplitPinNode(
				SourceSplitPin,
				UEdGraphSchema_K2::FCreateSplitPinNodeParams(&CompilerContext, SourceGraph));
		}
		if (!MakeNode)
		{
			return false;
		}

		UEdGraphPin* StructOutputPin = nullptr;
		TArray<UEdGraphPin*> VisibleMakeInputs;
		for (UEdGraphPin* Pin : MakeNode->Pins)
		{
			if (!Pin || Pin->bHidden || Pin->bOrphanedPin)
			{
				continue;
			}
			if (Pin->Direction == EGPD_Output && Pin->PinType.PinCategory == UEdGraphSchema_K2::PC_Struct)
			{
				if (!StructOutputPin || Pin->PinType.PinSubCategoryObject.Get() == CustomStruct)
				{
					StructOutputPin = Pin;
				}
			}
			else if (Pin->Direction == EGPD_Input)
			{
				VisibleMakeInputs.Add(Pin);
			}
		}
		if (!StructOutputPin || VisibleMakeInputs.Num() == 0)
		{
			MakeNode->DestroyNode();
			return false;
		}

		const FString SrcPrefix = SourceSplitPin->PinName.ToString() + TEXT("_");
		TSet<UEdGraphPin*> UsedMakeInputs;
		for (int32 Idx = 0; Idx < SourceSplitPin->SubPins.Num(); ++Idx)
		{
			UEdGraphPin* SrcSub = SourceSplitPin->SubPins[Idx];
			if (!SrcSub)
			{
				continue;
			}
			const FString SrcSubName = SrcSub->PinName.ToString();
			const FString MemberName = SrcSubName.StartsWith(SrcPrefix)
				? SrcSubName.RightChop(SrcPrefix.Len())
				: SrcSubName;

			UEdGraphPin* MakeInput = nullptr;
			for (UEdGraphPin* Candidate : VisibleMakeInputs)
			{
				if (!UsedMakeInputs.Contains(Candidate) && Candidate->PinName == FName(*MemberName))
				{
					MakeInput = Candidate;
					break;
				}
			}
			if (!MakeInput)
			{
				for (UEdGraphPin* Candidate : VisibleMakeInputs)
				{
					if (!UsedMakeInputs.Contains(Candidate)
						&& Candidate->PinName.ToString().Equals(MemberName, ESearchCase::IgnoreCase))
					{
						MakeInput = Candidate;
						break;
					}
				}
			}
			if (!MakeInput && VisibleMakeInputs.IsValidIndex(Idx) && !UsedMakeInputs.Contains(VisibleMakeInputs[Idx]))
			{
				MakeInput = VisibleMakeInputs[Idx];
			}
			if (MakeInput)
			{
				UsedMakeInputs.Add(MakeInput);
				MirrorPinSplitsAndTransfer(CompilerContext, SrcSub, MakeInput);
			}
		}

		StructOutputPin->MakeLinkTo(SetterValuePin);
		return true;
	}

	void CollapseConsumedSplitPin(UK2Node* SourceNode, UEdGraphPin* RootPin)
	{
		if (!SourceNode || !RootPin || RootPin->SubPins.Num() == 0)
		{
			return;
		}
		const TArray<UEdGraphPin*> SubPinsCopy = RootPin->SubPins;
		RootPin->SubPins.Reset();
		RootPin->bHidden = false;
		for (UEdGraphPin* SubPin : SubPinsCopy)
		{
			if (SubPin)
			{
				CollapseConsumedSplitPin(SourceNode, SubPin);
				SubPin->ParentPin = nullptr;
				SubPin->BreakAllPinLinks();
				SourceNode->RemovePin(SubPin);
			}
		}
	}

	static void SeedSubPinDefaultFromAutogeneratedNoSyncLoad(UEdGraphPin& SubPin)
	{
		if (SubPin.Direction != EGPD_Input)
		{
			return;
		}

		if (IsHardObjectPinCategory(SubPin.PinType.PinCategory))
		{
			SubPin.DefaultValue.Empty();
			SubPin.DefaultTextValue = FText::GetEmpty();
			if (!SubPin.AutogeneratedDefaultValue.IsEmpty()
				&& !SubPin.AutogeneratedDefaultValue.Equals(TEXT("None"), ESearchCase::IgnoreCase))
			{
				// Called when CanSynchronouslyLoadAsset() is false, so ResolveHardObjectForPin resolves in-memory only.
				SubPin.DefaultObject = ResolveHardObjectForPin(SubPin.PinType, SubPin.AutogeneratedDefaultValue);
				if (SubPin.DefaultObject)
				{
					SubPin.AutogeneratedDefaultValue = SubPin.DefaultObject->GetPathName();
				}
				else
				{
					// Keep the sub-pin internally consistent (null / "" / "") while unresolved; see
					// AssignK2PinDefaultFromCameraString. The path is re-seeded after preload.
					SubPin.AutogeneratedDefaultValue.Empty();
				}
			}
			else
			{
				SubPin.DefaultObject = nullptr;
			}
			return;
		}

		if (SubPin.PinType.PinCategory == UEdGraphSchema_K2::PC_Text)
		{
			SubPin.DefaultObject = nullptr;
			SubPin.DefaultValue.Empty();
			if (!SubPin.AutogeneratedDefaultValue.IsEmpty())
			{
				FText ParsedText;
				FTextStringHelper::ReadFromBuffer(*SubPin.AutogeneratedDefaultValue, ParsedText);
				SubPin.DefaultTextValue = MoveTemp(ParsedText);
			}
			else
			{
				SubPin.DefaultTextValue = FText::GetEmpty();
			}
			return;
		}

		SubPin.DefaultObject = nullptr;
		SubPin.DefaultTextValue = FText::GetEmpty();

		if (SubPin.PinType.PinCategory == UEdGraphSchema_K2::PC_SoftObject
			|| SubPin.PinType.PinCategory == UEdGraphSchema_K2::PC_SoftClass)
		{
			if (SubPin.AutogeneratedDefaultValue.Equals(TEXT("None"), ESearchCase::IgnoreCase))
			{
				SubPin.DefaultValue.Reset();
			}
			else
			{
				FString SoftPathStr = SubPin.AutogeneratedDefaultValue;
				ConstructorHelpers::StripObjectClass(SoftPathStr);
				SubPin.DefaultValue = MoveTemp(SoftPathStr);
			}
			return;
		}

		SubPin.DefaultValue = SubPin.AutogeneratedDefaultValue;
		if (SubPin.PinType.PinCategory == UEdGraphSchema_K2::PC_Byte && SubPin.DefaultValue.IsEmpty())
		{
			if (const UEnum* EnumPtr = Cast<UEnum>(SubPin.PinType.PinSubCategoryObject.Get()))
			{
				if (EnumPtr->NumEnums() > 0)
				{
					SubPin.DefaultValue = EnumPtr->GetNameStringByIndex(0);
				}
			}
		}
	}

	static void RestoreSplitPin(
		const UEdGraphSchema* Schema,
		UEdGraphPin* NewPin,
		UEdGraphPin* OldParentPin,
		bool bAllowSyncLoad)
	{
		// Schema->SplitPin bypasses the normal menu eligibility check.
		if (!Schema || !NewPin || !NewPin->GetOwningNode()->CanSplitPin(NewPin))
		{
			return;
		}

		const UScriptStruct* StructType = (NewPin->PinType.PinCategory == UEdGraphSchema_K2::PC_Struct)
			? Cast<UScriptStruct>(NewPin->PinType.PinSubCategoryObject.Get())
			: nullptr;
		const bool bShouldSuppress = !bAllowSyncLoad && (StructType != nullptr)
			&& !NewPin->DefaultValue.IsEmpty()
			&& StructContainsHardObjectProperty(StructType);

		if (!bShouldSuppress)
		{
			Schema->SplitPin(NewPin, /*bNotify=*/false);
			return;
		}

		FString SavedParentDefault = MoveTemp(NewPin->DefaultValue);
		NewPin->DefaultValue.Empty();

		Schema->SplitPin(NewPin, /*bNotify=*/false);

		NewPin->DefaultValue = MoveTemp(SavedParentDefault);

		if (!OldParentPin || OldParentPin->SubPins.IsEmpty() || NewPin->SubPins.IsEmpty())
		{
			return;
		}

		const FString OldPrefix = OldParentPin->PinName.ToString() + TEXT("_");
		const FString NewPrefix = NewPin->PinName.ToString() + TEXT("_");
		for (UEdGraphPin* NewSubPin : NewPin->SubPins)
		{
			if (!NewSubPin || NewSubPin->Direction != EGPD_Input)
			{
				continue;
			}

			UEdGraphPin* MatchedOldSubPin = nullptr;
			for (UEdGraphPin* OldSubPin : OldParentPin->SubPins)
			{
				if (OldSubPin && OldSubPin->Direction == NewSubPin->Direction && OldSubPin->PinName == NewSubPin->PinName)
				{
					MatchedOldSubPin = OldSubPin;
					break;
				}
			}
			if (!MatchedOldSubPin)
			{
				const FString NewSubName = NewSubPin->PinName.ToString();
				if (NewSubName.StartsWith(NewPrefix))
				{
					const FString NewSuffix = NewSubName.RightChop(NewPrefix.Len());
					for (UEdGraphPin* OldSubPin : OldParentPin->SubPins)
					{
						if (OldSubPin && OldSubPin->Direction == NewSubPin->Direction)
						{
							const FString OldSubName = OldSubPin->PinName.ToString();
							if (OldSubName.StartsWith(OldPrefix) && OldSubName.RightChop(OldPrefix.Len()) == NewSuffix)
							{
								MatchedOldSubPin = OldSubPin;
								break;
							}
						}
					}
				}
			}

			if (MatchedOldSubPin)
			{
				NewSubPin->AutogeneratedDefaultValue = MatchedOldSubPin->AutogeneratedDefaultValue;
				SeedSubPinDefaultFromAutogeneratedNoSyncLoad(*NewSubPin);
				// NOTE: never clear MatchedOldSubPin->DefaultValue here. MovePersistentDataFromOldPin
				// compares it against the old AutogeneratedDefaultValue; clearing it turns an untouched
				// default into a false explicit-None override and wipes NewSubPin->DefaultObject.
			}
		}
	}

	void RestoreSplitPinsWithoutSyncLoad(UK2Node* Node, const TArray<UEdGraphPin*>& OldPins)
	{
		RestoreSplitPins(Node, OldPins, /*bAllowSyncLoad=*/false);
	}

	void RestoreSplitPins(UK2Node* Node, const TArray<UEdGraphPin*>& OldPins, bool bAllowSyncLoad)
	{
		if (!Node)
		{
			return;
		}
		UEdGraph* OuterGraph = Node->GetGraph();
		if (!OuterGraph || !OuterGraph->Schema)
		{
			return;
		}
		const UEdGraphSchema* Schema = Node->GetSchema();
		if (!Schema)
		{
			return;
		}

		// Mirrors UK2Node::RestoreSplitPins(OldPins) ordering and matching while suppressing
		// unsafe StructType->ImportText sync loads on hard-object structs at EVERY nesting depth.
		TArray<UEdGraphPin*> UnmatchedSplitPins;
		for (UEdGraphPin* OldPin : OldPins)
		{
			if (!OldPin || !OldPin->ParentPin)
			{
				continue;
			}

			bool bMatched = false;
			for (UEdGraphPin* NewPin : Node->Pins)
			{
				if (NewPin
					&& (NewPin->Direction == OldPin->Direction)
					&& !NewPin->PinType.IsContainer()
					&& (NewPin->PinName == OldPin->ParentPin->PinName)
					&& (NewPin->PinType.PinCategory == UEdGraphSchema_K2::PC_Wildcard
						|| NewPin->PinType.PinCategory == UEdGraphSchema_K2::PC_Struct))
				{
					bMatched = true;

					if (NewPin->SubPins.Num() == 0)
					{
						if (NewPin->PinType.PinCategory == UEdGraphSchema_K2::PC_Wildcard)
						{
							NewPin->PinType = OldPin->ParentPin->PinType;
						}

						RestoreSplitPin(Schema, NewPin, OldPin->ParentPin, bAllowSyncLoad);
						break;
					}
				}
			}

			if (!bMatched)
			{
				UnmatchedSplitPins.Add(OldPin);
			}
		}

		// Mirror UK2Node::RestoreSplitPins property-redirector fallback pass.
		for (UEdGraphPin* UnmatchedOldPin : UnmatchedSplitPins)
		{
			if (!UnmatchedOldPin || !UnmatchedOldPin->ParentPin)
			{
				continue;
			}

			const FCoreRedirect* ValueRedirect = nullptr;
			FCoreRedirectObjectName NewRedirectName;
			if (!FCoreRedirects::RedirectNameAndValues(
				ECoreRedirectFlags::Type_Property,
				UnmatchedOldPin->ParentPin->PinName.ToString(),
				NewRedirectName,
				&ValueRedirect)
				|| ValueRedirect != nullptr)
			{
				continue;
			}

			const FName RedirectedPinName = NewRedirectName.ObjectName;
			for (UEdGraphPin* NewPin : Node->Pins)
			{
				if (NewPin
					&& NewPin->Direction == UnmatchedOldPin->Direction
					&& NewPin->PinName == RedirectedPinName)
				{
					if (NewPin->SubPins.Num() == 0)
					{
						if (NewPin->PinType.PinCategory == UEdGraphSchema_K2::PC_Wildcard)
						{
							NewPin->PinType = UnmatchedOldPin->ParentPin->PinType;
						}

						RestoreSplitPin(Schema, NewPin, UnmatchedOldPin->ParentPin, bAllowSyncLoad);
						break;
					}
				}
			}
		}
	}

	const FName PN_WorldContextObject(TEXT("WorldContextObject"));

	bool NeedsWorldContextPin(const UEdGraph* Graph)
	{
		if (!Graph)
		{
			return false;
		}
		if (GetDefault<UEdGraphSchema_K2>()->IsStaticFunctionGraph(Graph))
		{
			return true;
		}
		if (const UBlueprint* BP = FBlueprintEditorUtils::FindBlueprintForGraph(Graph))
		{
			return !FBlueprintEditorUtils::ImplementsGetWorld(BP);
		}
		return false;
	}

	UEdGraphPin* CreateWorldContextPinIfNeeded(UK2Node* Node)
	{
		if (!Node || !NeedsWorldContextPin(Node->GetGraph()))
		{
			return nullptr;
		}
		FEdGraphPinType WorldContextPinType;
		WorldContextPinType.PinCategory = UEdGraphSchema_K2::PC_Object;
		WorldContextPinType.PinSubCategoryObject = UObject::StaticClass();
		return Node->CreatePin(EGPD_Input, WorldContextPinType, PN_WorldContextObject);
	}

	void ForwardWorldContextPin(
		FKismetCompilerContext& CompilerContext, UK2Node* SourceNode, UK2Node_CallFunction* CallNode)
	{
		if (!SourceNode || !CallNode)
		{
			return;
		}
		if (UEdGraphPin* WorldContextPin = SourceNode->FindPin(PN_WorldContextObject, EGPD_Input))
		{
			CompilerContext.MovePinLinksToIntermediate(
				*WorldContextPin,
				*CallNode->FindPinChecked(PN_WorldContextObject));
		}
	}

	void SyncWorldContextPinAfterPaste(UK2Node* Node)
	{
		if (!Node || !FBlueprintEditorUtils::FindBlueprintForNode(Node))
		{
			return;
		}
		UEdGraphPin* ExistingPin = Node->FindPin(PN_WorldContextObject, EGPD_Input);
		const bool bShouldHavePin = NeedsWorldContextPin(Node->GetGraph());
		if ((ExistingPin != nullptr) != bShouldHavePin)
		{
			if (ExistingPin && !bShouldHavePin)
			{
				ExistingPin->BreakAllPinLinks(/*bNotifyNodes=*/true);
				ExistingPin->SetSavePinIfOrphaned(false);
			}
			Node->ReconstructNode();
		}
	}
}
